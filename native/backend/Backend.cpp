#include "Backend.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QPointer>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QUrlQuery>
#include <QUuid>
#include <QtConcurrent>
#include <atomic>
#include <cstring>
#include <vector>
#include <fileref.h>
#include <flac/flacfile.h>
#include <flac/flacpicture.h>
#include <mp4/mp4coverart.h>
#include <mp4/mp4file.h>
#include <mp4/mp4tag.h>
#include <mpeg/id3v2/frames/attachedpictureframe.h>
#include <mpeg/id3v2/id3v2tag.h>
#include <mpeg/mpegfile.h>
#include <riff/wav/wavfile.h>
#include <tag.h>
#include <miniaudio.h>
#ifdef Q_OS_WIN
#include <objbase.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <endpointvolume.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

namespace PiTunes {
namespace {
constexpr int libraryLimit = 50000;
#ifdef Q_OS_WIN
const QStringList audioExtensions{"wav", "flac", "mp3", "m4a"};
#else
const QStringList audioExtensions{"wav", "flac", "mp3"};
#endif
const QStringList artworkNames{"cover.jpg", "folder.jpg", "front.jpg", "cover.png", "folder.png"};

class Database {
public:
    explicit Database(const QString &file)
        : name(QUuid::createUuid().toString()), connection(QSqlDatabase::addDatabase("QSQLITE", name)) {
        connection.setDatabaseName(file);
        connection.setConnectOptions("QSQLITE_BUSY_TIMEOUT=1000");
        connection.open();
    }
    ~Database() {
        connection = {};
        QSqlDatabase::removeDatabase(name);
    }
    QString name;
    QSqlDatabase connection;
};

bool schema(QSqlDatabase &db) {
    QSqlQuery q(db);
    return q.exec("PRAGMA journal_mode=WAL") &&
        q.exec("CREATE TABLE IF NOT EXISTS albums (id INTEGER PRIMARY KEY, folder TEXT UNIQUE, title TEXT, artist TEXT, year INTEGER, art TEXT)") &&
        q.exec("CREATE TABLE IF NOT EXISTS tracks (file TEXT PRIMARY KEY, album_id INTEGER, title TEXT, artist TEXT, track INTEGER, seconds INTEGER, codec TEXT)") &&
        q.exec("CREATE INDEX IF NOT EXISTS tracks_album ON tracks(album_id,track,title)");
}

QString tagValue(const TagLib::String &str) {
    return QString::fromUtf8(str.toCString(true)).trimmed();
}

QString scanLibrary(const QString &index, const QString &root) {
    if (!QDir(root).exists()) return "The music folder is unavailable.";
    Database db(index);
    if (!db.connection.isOpen() || !schema(db.connection) || !db.connection.transaction()) return "Could not open the local music index.";
    QSqlQuery remove(db.connection);
    if (!remove.exec("DELETE FROM tracks")) return remove.lastError().text();
    QSqlQuery album(db.connection), albumId(db.connection), track(db.connection);
    album.prepare("INSERT INTO albums(folder,title,artist,year,art) VALUES(?,?,?,?,?) "
                  "ON CONFLICT(folder) DO UPDATE SET title=excluded.title,artist=excluded.artist,year=excluded.year,art=excluded.art");
    albumId.prepare("SELECT id FROM albums WHERE folder=?");
    track.prepare("INSERT OR IGNORE INTO tracks VALUES(?,?,?,?,?,?,?)");
    QHash<QString, int> indexedFolders;
    QDirIterator entries(root, QDir::Files | QDir::NoSymLinks | QDir::Readable, QDirIterator::Subdirectories);
    int scanned = 0;
    while (entries.hasNext() && scanned < libraryLimit) {
        const auto file = entries.next();
        const auto info = entries.fileInfo();
        const auto suffix = info.suffix().toLower();
        if (!audioExtensions.contains(suffix)) continue;
        ++scanned;
#ifdef Q_OS_WIN
        TagLib::FileRef media(reinterpret_cast<const wchar_t *>(file.utf16()));
#else
        TagLib::FileRef media(QFile::encodeName(file).constData());
#endif
        const auto *tags = media.tag();
        const auto *details = media.audioProperties();
        const auto artist = tags ? tagValue(tags->artist()) : QString();
        const auto title = tags ? tagValue(tags->title()) : QString();
        const auto folder = info.absolutePath();
        int id = indexedFolders.value(folder);
        if (!id) {
            QString art;
            for (const auto &candidate : artworkNames) {
                const auto path = QDir(folder).filePath(candidate);
                if (QFileInfo(path).isFile()) { art = path; break; }
            }
            const auto albumName = tags ? tagValue(tags->album()) : QString();
            album.bindValue(0, folder);
            album.bindValue(1, albumName.isEmpty() ? QDir(folder).dirName() : albumName);
            album.bindValue(2, artist.isEmpty() ? QString("Unknown artist") : artist);
            album.bindValue(3, tags ? int(tags->year()) : 0);
            album.bindValue(4, art.isEmpty() ? QString("") : art);
            if (!album.exec()) return album.lastError().text();
            albumId.bindValue(0, folder);
            if (!albumId.exec() || !albumId.next()) return "Could not identify the indexed album.";
            id = albumId.value(0).toInt();
            albumId.finish();
            indexedFolders.insert(folder, id);
        }
        track.bindValue(0, file);
        track.bindValue(1, id);
        track.bindValue(2, title.isEmpty() ? info.completeBaseName() : title);
        track.bindValue(3, artist.isEmpty() ? QString("Unknown artist") : artist);
        track.bindValue(4, tags ? int(tags->track()) : 0);
        track.bindValue(5, details ? details->length() : 0);
        track.bindValue(6, suffix);
        if (!track.exec()) return track.lastError().text();
    }
    if (!QDir(root).exists()) return "The music folder was disconnected while scanning.";
    if (!db.connection.commit()) return db.connection.lastError().text();
    return {};
}

QJsonObject error(const QString &message) { return {{"error", message}}; }
QJsonObject okay(const QString &message = {}) { return {{"ok", true}, {"message", message}}; }
QString artPath(int album) { return QString("/api/art?album_id=%1").arg(album); }

QByteArray embeddedArt(const QString &file) {
    if (file.isEmpty()) return {};
    const auto suffix = QFileInfo(file).suffix().toLower();
    const auto toBytes = [](const TagLib::ByteVector &data) {
        if (data.isEmpty() || data.size() > 4 * 1024 * 1024) return QByteArray();
        return QByteArray(data.data(), int(data.size()));
    };
    const auto id3v2Picture = [&toBytes](const TagLib::ID3v2::Tag *tag) {
        if (!tag) return QByteArray();
        const auto &frames = tag->frameListMap()["APIC"];
        const TagLib::ID3v2::AttachedPictureFrame *fallback = nullptr;
        for (const auto *frame : frames) {
            const auto *pic = dynamic_cast<const TagLib::ID3v2::AttachedPictureFrame *>(frame);
            if (!pic || pic->picture().isEmpty()) continue;
            if (pic->type() == TagLib::ID3v2::AttachedPictureFrame::FrontCover) return toBytes(pic->picture());
            if (!fallback) fallback = pic;
        }
        return fallback ? toBytes(fallback->picture()) : QByteArray();
    };
    if (suffix == "mp3") {
#ifdef Q_OS_WIN
        TagLib::MPEG::File mpeg(reinterpret_cast<const wchar_t *>(file.utf16()), false);
#else
        TagLib::MPEG::File mpeg(QFile::encodeName(file).constData(), false);
#endif
        return mpeg.isValid() ? id3v2Picture(mpeg.ID3v2Tag()) : QByteArray();
    }
    if (suffix == "wav") {
#ifdef Q_OS_WIN
        TagLib::RIFF::WAV::File wav(reinterpret_cast<const wchar_t *>(file.utf16()), false);
#else
        TagLib::RIFF::WAV::File wav(QFile::encodeName(file).constData(), false);
#endif
        return wav.isValid() && wav.hasID3v2Tag() ? id3v2Picture(wav.ID3v2Tag()) : QByteArray();
    }
    if (suffix == "flac") {
#ifdef Q_OS_WIN
        TagLib::FLAC::File flac(reinterpret_cast<const wchar_t *>(file.utf16()), false);
#else
        TagLib::FLAC::File flac(QFile::encodeName(file).constData(), false);
#endif
        if (!flac.isValid()) return {};
        const auto &pictures = flac.pictureList();
        const TagLib::FLAC::Picture *fallback = nullptr;
        for (const auto *pic : pictures) {
            if (!pic || pic->data().isEmpty()) continue;
            if (pic->type() == TagLib::FLAC::Picture::FrontCover) return toBytes(pic->data());
            if (!fallback) fallback = pic;
        }
        return fallback ? toBytes(fallback->data()) : QByteArray();
    }
    if (suffix == "m4a") {
#ifdef Q_OS_WIN
        TagLib::MP4::File mp4(reinterpret_cast<const wchar_t *>(file.utf16()), false);
#else
        TagLib::MP4::File mp4(QFile::encodeName(file).constData(), false);
#endif
        if (!mp4.isValid() || !mp4.tag()) return {};
        const auto item = mp4.tag()->item("covr");
        if (!item.isValid()) return {};
        for (const auto &cover : item.toCoverArtList()) {
            if (!cover.data().isEmpty()) return toBytes(cover.data());
        }
    }
    return {};
}

QJsonObject song(const QSqlQuery &q) {
    return {{"file", q.value(0).toString()}, {"albumId", q.value(1).toInt()}, {"title", q.value(2).toString()},
            {"artist", q.value(3).toString()}, {"trackNumber", q.value(4).toInt()}, {"duration", q.value(5).toInt()},
            {"codec", q.value(6).toString()}, {"album", q.value(7).toString()}, {"year", q.value(8).toInt()},
            {"artUrl", artPath(q.value(1).toInt())}};
}

const char joinedTracks[] = "SELECT t.*,a.title,a.year FROM tracks t JOIN albums a ON a.id=t.album_id";

#ifdef Q_OS_WIN
const GUID kMfNullGuid{};
const GUID kMfMtMajorType{0x48eba18e, 0xf8c9, 0x4687, {0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f}};
const GUID kMfMtSubtype{0xf7e34c9a, 0x42e8, 0x4714, {0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5}};
const GUID kMfMediaTypeAudio{0x73647561, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kMfAudioFormatFloat{0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kMfMtAudioNumChannels{0x37e48bf5, 0x645e, 0x4c5b, {0x89, 0xde, 0xad, 0xa9, 0xe2, 0x9b, 0x69, 0x6a}};
const GUID kMfMtAudioSampleRate{0x5faeeae7, 0x0290, 0x4c31, {0x9e, 0x8a, 0xc5, 0x34, 0xf6, 0x8d, 0x9d, 0xba}};
const GUID kMfPdDuration{0x6c990d33, 0xbb8e, 0x477a, {0x85, 0x98, 0x0d, 0x5d, 0x96, 0xcd, 0xd8, 0x8a}};
constexpr DWORD kMfFirstAudioStream = 0xFFFFFFFDu;
constexpr DWORD kMfMediaSource = 0xFFFFFFFFu;
constexpr DWORD kMfEndOfStream = 0x00000002u;
constexpr ULONG kMfVersion = 0x00020070u;
constexpr DWORD kMfStartupLite = 0x0001u;

struct MfApi {
    using StartupFn = HRESULT(WINAPI *)(ULONG, DWORD);
    using ShutdownFn = HRESULT(WINAPI *)();
    using CreateMediaTypeFn = HRESULT(WINAPI *)(IMFMediaType **);
    using CreateReaderFn = HRESULT(WINAPI *)(LPCWSTR, IMFAttributes *, IMFSourceReader **);
    StartupFn startup = nullptr;
    ShutdownFn shutdown = nullptr;
    CreateMediaTypeFn createMediaType = nullptr;
    CreateReaderFn createReader = nullptr;
    bool loaded = false;

    MfApi() {
        HMODULE plat = LoadLibraryW(L"mfplat.dll");
        HMODULE rw = LoadLibraryW(L"mfreadwrite.dll");
        if (!plat || !rw) return;
        startup = reinterpret_cast<StartupFn>(GetProcAddress(plat, "MFStartup"));
        shutdown = reinterpret_cast<ShutdownFn>(GetProcAddress(plat, "MFShutdown"));
        createMediaType = reinterpret_cast<CreateMediaTypeFn>(GetProcAddress(plat, "MFCreateMediaType"));
        createReader = reinterpret_cast<CreateReaderFn>(GetProcAddress(rw, "MFCreateSourceReaderFromURL"));
        loaded = startup && shutdown && createMediaType && createReader;
    }
};

const MfApi &mf() {
    static const MfApi api;
    return api;
}

constexpr CLSID endpointEnumeratorClass{0xbcde0395, 0xe52f, 0x467c, {0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e}};
constexpr IID endpointEnumeratorInterface{0xa95664d2, 0x9614, 0x4f35, {0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6}};
constexpr IID endpointVolumeInterface{0x5cdf2c82, 0x841e, 0x4546, {0x97, 0x22, 0x0c, 0xf7, 0x40, 0x78, 0x22, 0x9a}};
constexpr PROPERTYKEY endpointName{{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

template<class T>
struct AudioCom {
    T *value = nullptr;
    ~AudioCom() { if (value) value->Release(); }
    T *operator->() const { return value; }
};

struct EndpointEnumerator {
    HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    AudioCom<IMMDeviceEnumerator> enumerator;
    EndpointEnumerator() {
        if (SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE)
            CoCreateInstance(endpointEnumeratorClass, nullptr, CLSCTX_INPROC_SERVER,
                             endpointEnumeratorInterface, reinterpret_cast<void **>(&enumerator.value));
    }
    ~EndpointEnumerator() {
        if (enumerator.value) enumerator.value->Release();
        enumerator.value = nullptr;
        if (SUCCEEDED(apartment)) CoUninitialize();
    }
    bool endpoint(const QString &id, IMMDevice **device) const {
        if (!enumerator.value) return false;
        return SUCCEEDED(id.isEmpty() ? enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device)
                                     : enumerator->GetDevice(reinterpret_cast<LPCWSTR>(id.utf16()), device));
    }
};

bool hardwareVolume(IMMDevice *device, AudioCom<IAudioEndpointVolume> &volume) {
    DWORD capability = 0;
    return SUCCEEDED(device->Activate(endpointVolumeInterface, CLSCTX_INPROC_SERVER, nullptr,
                                      reinterpret_cast<void **>(&volume.value))) &&
           SUCCEEDED(volume->QueryHardwareSupport(&capability)) && (capability & ENDPOINT_HARDWARE_SUPPORT_VOLUME);
}

bool controlHardwareVolume(const QString &id, int *readVolume = nullptr, int setVolume = -1) {
    EndpointEnumerator enumerator;
    AudioCom<IMMDevice> device;
    AudioCom<IAudioEndpointVolume> volume;
    if (!enumerator.endpoint(id, &device.value) || !hardwareVolume(device.value, volume)) return false;
    if (setVolume >= 0) return SUCCEEDED(volume->SetMasterVolumeLevelScalar(setVolume / 100.f, nullptr));
    if (!readVolume) return true;
    float scalar = 0;
    if (FAILED(volume->GetMasterVolumeLevelScalar(&scalar))) return false;
    *readVolume = qRound(scalar * 100.f);
    return true;
}

QJsonArray windowsEndpoints(QString &message) {
    EndpointEnumerator windows;
    AudioCom<IMMDeviceCollection> devices;
    UINT count = 0;
    if (!windows.enumerator.value ||
        FAILED(windows.enumerator->EnumAudioEndpoints(eRender, DEVICE_STATEMASK_ALL, &devices.value)) ||
        FAILED(devices->GetCount(&count))) {
        message = "Could not list Windows playback devices. Check Sound in Control Panel.";
        return {};
    }
    QJsonArray result;
    bool anyActive = false;
    for (UINT i = 0; i < count; ++i) {
        AudioCom<IMMDevice> device;
        LPWSTR identifier = nullptr;
        DWORD state = 0;
        if (FAILED(devices->Item(i, &device.value)) || FAILED(device->GetState(&state)) ||
            FAILED(device->GetId(&identifier))) continue;
        const auto id = QString::fromWCharArray(identifier);
        CoTaskMemFree(identifier);
        QString label = "Audio output";
        AudioCom<IPropertyStore> properties;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties.value))) {
            PROPVARIANT name{};
            if (SUCCEEDED(properties->GetValue(endpointName, &name)) && name.vt == VT_LPWSTR && name.pwszVal)
                label = QString::fromWCharArray(name.pwszVal);
            PropVariantClear(&name);
        }
        const bool active = state == DEVICE_STATE_ACTIVE;
        const QString availability = active ? QString() : state == DEVICE_STATE_DISABLED ? QString("Disabled")
            : state == DEVICE_STATE_UNPLUGGED ? QString("Unplugged") : QString("Not connected");
        AudioCom<IAudioEndpointVolume> volume;
        result.append(QJsonObject{{"alsa", id}, {"label", label}, {"available", active},
                                  {"availability", availability},
                                  {"hardware_volume", active && hardwareVolume(device.value, volume)}});
        anyActive |= active;
    }
    if (!anyActive) message = "Windows reports no active audio outputs. Check the DAC driver and Sound in Control Panel.";
    return result;
}
#endif
}

struct Backend::Data {
    ma_context context{};
    ma_decoder decoder{};
    ma_device device{};
    bool haveContext = false, haveDecoder = false, haveDevice = false;
    ma_uint32 sampleRate = 0, channels = 0;
#ifdef Q_OS_WIN
    bool mfStarted = false;
    IMFSourceReader *mfReader = nullptr;
    std::vector<float> mfBuffer;
    size_t mfOffset = 0;
#endif
    bool playing = false, paused = false, silent = false;
    int position = -1, volume = 60;
    bool shuffle = false;
    double seconds = 0;
    QString repeatMode = "off";
    QString output, mixer = "software", outputMode = "shared";
    QString problem;
    QString scanError;
    QStringList queue;
    QJsonObject track;
    std::atomic<ma_uint64> frames{0};
    std::atomic_bool eof{false};

    bool openContext() {
        if (!haveContext && silent) {
            const ma_backend backend = ma_backend_null;
            haveContext = ma_context_init(&backend, 1, nullptr, &context) == MA_SUCCESS;
        } else if (!haveContext) {
#ifdef Q_OS_WIN
            const ma_backend backends[]{ma_backend_wasapi};
            haveContext = ma_context_init(backends, 1, nullptr, &context) == MA_SUCCESS;
#else
            haveContext = ma_context_init(nullptr, 0, nullptr, &context) == MA_SUCCESS;
#endif
        }
        return haveContext;
    }

    static void render(ma_device *device, void *output, const void *, ma_uint32 count) {
        auto *data = static_cast<Data *>(device->pUserData);
#ifdef Q_OS_WIN
        if (data->mfReader) {
            auto *out = static_cast<float *>(output);
            const ma_uint32 ch = data->channels ? data->channels : 2;
            ma_uint32 written = 0;
            while (written < count) {
                if (data->mfOffset < data->mfBuffer.size()) {
                    const size_t availFrames = (data->mfBuffer.size() - data->mfOffset) / ch;
                    const ma_uint32 take = qMin(count - written, ma_uint32(availFrames));
                    std::memcpy(out + written * ch, data->mfBuffer.data() + data->mfOffset, take * ch * sizeof(float));
                    data->mfOffset += take * ch;
                    written += take;
                    continue;
                }
                data->mfBuffer.clear();
                data->mfOffset = 0;
                DWORD flags = 0;
                IMFSample *sample = nullptr;
                const HRESULT hr = data->mfReader->ReadSample(kMfFirstAudioStream, 0, nullptr, &flags, nullptr, &sample);
                if (FAILED(hr) || (flags & kMfEndOfStream) || !sample) {
                    if (sample) sample->Release();
                    std::memset(out + written * ch, 0, (count - written) * ch * sizeof(float));
                    data->eof.store(true, std::memory_order_release);
                    break;
                }
                IMFMediaBuffer *buffer = nullptr;
                if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)) && buffer) {
                    BYTE *bytes = nullptr;
                    DWORD byteLen = 0;
                    if (SUCCEEDED(buffer->Lock(&bytes, nullptr, &byteLen)) && byteLen >= sizeof(float) * ch) {
                        const size_t floats = byteLen / sizeof(float);
                        data->mfBuffer.resize(floats);
                        std::memcpy(data->mfBuffer.data(), bytes, floats * sizeof(float));
                        buffer->Unlock();
                    }
                    buffer->Release();
                }
                sample->Release();
                if (data->mfBuffer.empty()) {
                    std::memset(out + written * ch, 0, (count - written) * ch * sizeof(float));
                    data->eof.store(true, std::memory_order_release);
                    break;
                }
            }
            data->frames.fetch_add(written, std::memory_order_relaxed);
            return;
        }
#endif
        ma_uint64 read = 0;
        const auto result = ma_decoder_read_pcm_frames(&data->decoder, output, count, &read);
        data->frames.fetch_add(read, std::memory_order_relaxed);
        if (result != MA_SUCCESS || read < count) data->eof.store(true, std::memory_order_release);
    }
};

Backend::Backend(QString initialFolder, QObject *parent, QString indexPath, bool silentOutput)
    : QObject(parent), m_data(std::make_unique<Data>()) {
    m_data->silent = silentOutput;
    QSettings preferences;
    if (!silentOutput) {
        m_data->output = preferences.value("windows/audioOutput").toString();
#ifdef Q_OS_WIN
        const auto mixer = preferences.value("windows/mixer", "software").toString();
        if (mixer == "hardware" || mixer == "none") m_data->mixer = mixer;
        if (preferences.value("windows/outputMode").toString() == "exclusive") m_data->outputMode = "exclusive";
#endif
    }
    m_folder = initialFolder.isEmpty()
        ? preferences.value("windows/musicDirectory", QStandardPaths::writableLocation(QStandardPaths::MusicLocation)).toString()
        : QDir(initialFolder).absolutePath();
    if (indexPath.isEmpty()) {
        const auto storage = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        QDir().mkpath(storage);
        m_index = QDir(storage).filePath("library.sqlite3");
    } else m_index = std::move(indexPath);
    {
        Database db(m_index);
        if (db.connection.isOpen()) schema(db.connection);
    }
    m_finishPlayback.setInterval(100);
    connect(&m_finishPlayback, &QTimer::timeout, this, [this] {
        if (!m_data->playing || !m_data->eof.load(std::memory_order_acquire)) return;
        int following = m_data->repeatMode == "song" ? m_data->position : m_data->position + 1;
        if (following >= m_data->queue.size() && m_data->repeatMode == "all") following = 0;
        if (following < m_data->queue.size()) play(following);
        else stop();
    });
    QTimer::singleShot(0, this, &Backend::scan);
}

Backend::~Backend() {
    stop();
#ifdef Q_OS_WIN
    if (m_data->mfStarted && mf().shutdown) mf().shutdown();
#endif
    if (m_data->haveContext) ma_context_uninit(&m_data->context);
}

ApiClient::LocalDispatch Backend::transport() {
    return [this](const QUrl &url, bool mutation, QByteArray body, ApiClient::BytesCallback callback) {
        dispatch(url, mutation, body, std::move(callback));
    };
}

void Backend::scan() {
    if (m_scanning || m_folder.isEmpty()) return;
    m_scanning = true;
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher] {
        m_scanning = false;
        m_data->scanError = watcher->result();
        watcher->deleteLater();
        emit libraryChanged();
    });
    const QString index = m_index, folder = m_folder;
    watcher->setFuture(QtConcurrent::run([index, folder] { return scanLibrary(index, folder); }));
}

void Backend::dispatch(const QUrl &url, bool mutation, const QByteArray &body, ApiClient::BytesCallback callback) {
    if (!mutation && url.path() == "/api/art") {
        QString path;
        QString trackPath;
        {
            Database db(m_index);
            const int albumId = QUrlQuery(url).queryItemValue("album_id").toInt();
            QSqlQuery tq(db.connection);
            tq.prepare("SELECT file FROM tracks WHERE album_id=? ORDER BY track,title LIMIT 1");
            tq.addBindValue(albumId);
            if (tq.exec() && tq.next()) trackPath = tq.value(0).toString();
            QSqlQuery q(db.connection);
            q.prepare("SELECT art FROM albums WHERE id=?");
            q.addBindValue(albumId);
            if (q.exec() && q.next()) path = q.value(0).toString();
        }
        auto *watcher = new QFutureWatcher<QByteArray>(this);
        connect(watcher, &QFutureWatcher<QByteArray>::finished, this, [watcher, callback = std::move(callback)] {
            const auto bytes = watcher->result();
            watcher->deleteLater();
            callback(bytes, bytes.isEmpty() ? QString("No album artwork.") : QString());
        });
        watcher->setFuture(QtConcurrent::run([path, trackPath] {
            if (!trackPath.isEmpty()) {
                const auto embedded = embeddedArt(trackPath);
                if (!embedded.isEmpty()) return embedded;
            }
            if (!path.isEmpty()) {
                QFile file(path);
                return file.size() > 0 && file.size() <= 4 * 1024 * 1024 && file.open(QIODevice::ReadOnly)
                    ? file.read(4 * 1024 * 1024 + 1) : QByteArray();
            }
            return QByteArray();
        }));
        return;
    }
    const auto result = mutation ? mutate(url.path(), QJsonDocument::fromJson(body).object()) : query(url);
    callback(QJsonDocument(result).toJson(QJsonDocument::Compact), {});
}

QJsonObject Backend::query(const QUrl &url) {
    const auto path = url.path();
    if (path == "/api/player/state") return status();
    if (path == "/api/settings")
        return {{"settings", QJsonObject{{"music_directory", m_folder}, {"storage_source", "local"}}}};
    if (path == "/api/library/favourites") return {{"tracks", QJsonArray{}}, {"albums", QJsonArray{}}};
    if (path == "/api/library/playlists") return {{"playlists", QJsonArray{}}};
    if (path == "/api/audio/devices") {
        QJsonArray devices;
        QString message;
        bool defaultHardware = false;
#ifdef Q_OS_WIN
        if (!m_data->silent) {
            devices = windowsEndpoints(message);
            defaultHardware = controlHardwareVolume({});
        }
#endif
        return {{"platform", "windows"}, {"devices", devices}, {"message", message},
                {"default_hardware_volume", defaultHardware},
                {"current", QJsonObject{{"device", m_data->output.isEmpty() ? QString("default") : m_data->output},
                                        {"mixer", m_data->mixer}, {"wasapi_mode", m_data->outputMode}}},
                {"routes", QJsonArray{QJsonObject{{"id", "wasapi"}, {"label", "WASAPI"}}}}};
    }
    const bool albums = path == "/api/library/albums" || path == "/api/search";
    const bool search = path == "/api/search";
    const bool filterTracks = path.startsWith("/api/library/album/") && path.endsWith("/tracks");
    if (!albums && !filterTracks && path != "/api/library/tracks") return error("This feature is unavailable in the standalone prototype.");

    Database db(m_index);
    const QUrlQuery args(url);
    const int offset = qBound(0, args.queryItemValue("offset").toInt(), libraryLimit);
    const int limit = qBound(1, args.queryItemValue("limit").toInt() ? args.queryItemValue("limit").toInt() : 200, 400);
    const auto sort = args.queryItemValue("sort");
    const auto text = "%" + args.queryItemValue("q", QUrl::FullyDecoded).left(140) + "%";
    QJsonArray albumResults, trackResults;
    int total = 0;
    if (albums) {
        const auto filter = args.queryItemValue("filter", QUrl::FullyDecoded);
        const bool artistFilter = filter.startsWith("artist:");
        QString where = " WHERE EXISTS(SELECT 1 FROM tracks t WHERE t.album_id=a.id) AND (a.title LIKE ? OR a.artist LIKE ?)";
        if (artistFilter) where += " AND a.artist=?";
        else if (!filter.isEmpty() && filter != "all") return {{"albums", QJsonArray{}}, {"total", 0}};
        QSqlQuery count(db.connection), page(db.connection);
        count.prepare("SELECT COUNT(*) FROM albums a" + where);
        const QString order = sort == "year-desc" ? "a.year DESC," : sort == "year-asc" ? "a.year ASC," : "";
        page.prepare("SELECT id,title,artist,year FROM albums a" + where + " ORDER BY " + order + "a.title COLLATE NOCASE,id LIMIT ? OFFSET ?");
        for (auto *q : {&count, &page}) {
            q->addBindValue(text); q->addBindValue(text);
            if (artistFilter) q->addBindValue(filter.mid(7));
        }
        page.addBindValue(limit); page.addBindValue(offset);
        if (!count.exec() || !count.next() || !page.exec()) return error("Could not read the standalone music index.");
        total = count.value(0).toInt();
        while (page.next())
            albumResults.append(QJsonObject{{"id", page.value(0).toInt()}, {"title", page.value(1).toString()},
                                            {"artist", page.value(2).toString()}, {"year", page.value(3).toInt()},
                                            {"artUrl", artPath(page.value(0).toInt())}});
    }
    if (!albums || search) {
        const QString where = filterTracks ? " WHERE t.album_id=?" : " WHERE (t.title LIKE ? OR t.artist LIKE ?)";
        QSqlQuery count(db.connection), page(db.connection);
        count.prepare(QString("SELECT COUNT(*) FROM tracks t") + where);
        page.prepare(QString(joinedTracks) + where + " ORDER BY " +
                     (filterTracks ? QString("t.track,t.title") : QString("t.title COLLATE NOCASE,t.file")) + " LIMIT ? OFFSET ?");
        for (auto *q : {&count, &page}) {
            if (filterTracks) q->addBindValue(path.section('/', 4, 4).toInt());
            else { q->addBindValue(text); q->addBindValue(text); }
        }
        page.addBindValue(filterTracks ? 2000 : limit); page.addBindValue(offset);
        if (!count.exec() || !count.next() || !page.exec()) return error("Could not read the standalone tracks.");
        total += count.value(0).toInt();
        while (page.next()) trackResults.append(song(page));
    }
    return {{"albums", albumResults}, {"tracks", trackResults}, {"total", total}, {"offset", offset}, {"limit", limit},
            {"scanning", m_scanning}, {"scanError", m_data->scanError}};
}

QJsonObject Backend::mutate(const QString &path, const QJsonObject &body) {
    if (path == "/api/settings" || path == "/api/library/rescan" || path == "/api/library/rebuild-cache") {
        if (m_scanning) return error("A scan is already in progress.");
        if (path == "/api/settings") {
            const auto folder = body["music_directory"].toString().trimmed();
            if (folder.isEmpty() || !QFileInfo(folder).isDir()) return error("Choose an available music folder.");
            m_folder = folder;
            QSettings().setValue("windows/musicDirectory", folder);
        }
        scan();
        return okay("Indexing the music folder.");
    }
    if (path == "/api/audio/output") {
        if (m_data->playing || m_data->paused) return error("Stop playback before switching output.");
        auto output = body["alsa"].toString();
        if (output == "default") output.clear();
        const auto mixer = body["mixer"].toString(m_data->mixer);
        const auto mode = body["wasapi_mode"].toString(m_data->outputMode);
        if ((mixer != "software" && mixer != "hardware" && mixer != "none") ||
            (mode != "shared" && mode != "exclusive")) return error("Invalid Windows audio settings.");
#ifdef Q_OS_WIN
        if (!m_data->silent && !output.isEmpty()) {
            EndpointEnumerator enumerator;
            AudioCom<IMMDevice> device;
            DWORD state = 0;
            if (!enumerator.endpoint(output, &device.value) || FAILED(device->GetState(&state)) ||
                state != DEVICE_STATE_ACTIVE) return error("The selected Windows audio device is unavailable.");
        }
        if (mixer == "hardware" && (m_data->silent || !controlHardwareVolume(output)))
            return error("The selected device does not report hardware volume control.");
#else
        if (mixer == "hardware") return error("Hardware volume is unavailable.");
#endif
        m_data->output = output;
        m_data->mixer = mixer;
        m_data->outputMode = mode;
        if (!m_data->silent) {
            QSettings settings;
            settings.setValue("windows/audioOutput", output);
            settings.setValue("windows/mixer", mixer);
            settings.setValue("windows/outputMode", mode);
        }
        return okay("Audio output saved.");
    }
    m_data->problem.clear();
    if (path == "/api/player/play") {
        const auto file = body["file"].toString();
        if (!file.isEmpty()) {
            QStringList queue;
            for (const auto &value : body["queue"].toArray()) {
                if (queue.size() >= 2000) break;
                if (!value.toString().isEmpty()) queue.append(value.toString());
            }
            int first = queue.indexOf(file);
            if (first < 0) { queue.prepend(file); first = 0; }
            m_data->queue = std::move(queue);
            play(first);
        } else if (m_data->paused && m_data->haveDevice) {
            if (ma_device_start(&m_data->device) != MA_SUCCESS) return error("Could not resume playback.");
            m_data->playing = true;
            m_data->paused = false;
            m_finishPlayback.start();
        } else if (m_data->position >= 0) play(m_data->position);
        else return error("Choose an album or a song first.");
    } else if (path == "/api/player/pause") {
        if (m_data->playing) {
            ma_device_stop(&m_data->device);
            m_data->playing = false;
            m_data->paused = true;
            m_finishPlayback.stop();
        }
    } else if (path == "/api/player/stop") {
        stop();
    } else if (path == "/api/player/previous" || path == "/api/player/next") {
        if (m_data->queue.isEmpty()) return error("The playback queue is empty.");
        int next = m_data->position + (path.endsWith("next") ? 1 : -1);
        if (path.endsWith("next") && m_data->shuffle && m_data->queue.size() > 1) {
            next = (m_data->position + 1 + int(QUuid::createUuid().data4[0] % (m_data->queue.size() - 1))) % m_data->queue.size();
        }
        if (next >= m_data->queue.size() && m_data->repeatMode == "all") next = 0;
        if (next >= m_data->queue.size()) stop();
        else play(qMax(0, next));
    } else if (path == "/api/player/volume") {
        const int volume = qBound(0, body["volume"].toInt(), 100);
        if (m_data->mixer == "none") return error("Use the Windows or DAC volume control.");
#ifdef Q_OS_WIN
        if (m_data->mixer == "hardware" && !controlHardwareVolume(m_data->output, nullptr, volume))
            return error("Could not change the selected device's hardware volume.");
#endif
        m_data->volume = volume;
        if (m_data->mixer == "software" && m_data->haveDevice)
            ma_device_set_master_volume(&m_data->device, volume / 100.f);
    } else if (path == "/api/player/seek" && m_data->haveDevice) {
        const double targetSec = qBound(0., body["seconds"].toDouble(), m_data->seconds);
        const auto frame = ma_uint64(targetSec * m_data->sampleRate);
        if (m_data->playing) ma_device_stop(&m_data->device);
        bool seekOk = false;
#ifdef Q_OS_WIN
        if (m_data->mfReader) {
            m_data->mfBuffer.clear();
            m_data->mfOffset = 0;
            PROPVARIANT pos{};
            pos.vt = VT_I8;
            pos.hVal.QuadPart = LONGLONG(targetSec * 10000000.0);
            seekOk = SUCCEEDED(m_data->mfReader->SetCurrentPosition(kMfNullGuid, pos));
        } else
#endif
        {
            seekOk = ma_decoder_seek_to_pcm_frame(&m_data->decoder, frame) == MA_SUCCESS;
        }
        if (seekOk) m_data->frames.store(frame);
        m_data->eof.store(false);
        if (m_data->playing && ma_device_start(&m_data->device) != MA_SUCCESS) {
            stop();
            return error("Could not resume playback after seeking.");
        }
        if (!seekOk) return error("Could not seek in this file.");
    } else if (path == "/api/player/options") {
        if (body.contains("repeatMode")) m_data->repeatMode = body["repeatMode"].toString();
        if (body.contains("shuffle")) m_data->shuffle = body["shuffle"].toBool();
    } else return error("This feature is unavailable in the standalone prototype.");
    return m_data->problem.isEmpty() ? status() : error(m_data->problem);
}

QJsonObject Backend::status() const {
    const auto &d = *m_data;
    const double elapsed = d.sampleRate ? double(d.frames.load()) / d.sampleRate : 0;
    return {{"inputSource", "local"},
            {"status", QJsonObject{{"state", d.playing ? "play" : d.paused ? "pause" : "stop"},
                                  {"elapsed", elapsed}, {"duration", d.seconds}, {"playlistlength", d.queue.size()},
                                  {"volume", d.mixer == "none" ? -1 : d.volume}, {"repeat", d.repeatMode != "off"}, {"single", d.repeatMode == "song"},
                                  {"random", d.shuffle}}},
            {"song", d.track}};
}

void Backend::stop() {
    auto &d = *m_data;
    m_finishPlayback.stop();
    if (d.haveDevice) { ma_device_uninit(&d.device); d.haveDevice = false; }
    if (d.haveDecoder) { ma_decoder_uninit(&d.decoder); d.haveDecoder = false; }
#ifdef Q_OS_WIN
    if (d.mfReader) { d.mfReader->Release(); d.mfReader = nullptr; }
    d.mfBuffer.clear();
    d.mfOffset = 0;
#endif
    d.sampleRate = 0;
    d.channels = 0;
    d.playing = d.paused = false;
    d.frames.store(0);
    d.eof.store(false);
    d.seconds = 0;
}

void Backend::play(int position) {
    auto &d = *m_data;
    stop();
    d.position = position;
    d.track = {};
    const auto file = d.queue.value(position);
    {
        Database db(m_index);
        QSqlQuery tracks(db.connection);
        tracks.prepare(QString(joinedTracks) + " WHERE t.file=?");
        tracks.addBindValue(file);
        if (tracks.exec() && tracks.next()) d.track = song(tracks);
    }
    if (d.track.isEmpty() || !QFileInfo(file).isFile()) {
        d.problem = "This song is unavailable in the selected music folder.";
        return;
    }
    if (!d.openContext()) { d.problem = "Could not initialise the local sound system."; return; }
    double decodedSeconds = d.track["duration"].toDouble();
#ifdef Q_OS_WIN
    if (QFileInfo(file).suffix().toLower() == "m4a") {
        if (!d.mfStarted && mf().loaded) d.mfStarted = SUCCEEDED(mf().startup(kMfVersion, kMfStartupLite));
        IMFSourceReader *reader = nullptr;
        IMFMediaType *reqType = nullptr, *outType = nullptr;
        bool ok = d.mfStarted &&
            SUCCEEDED(mf().createReader(reinterpret_cast<const wchar_t *>(file.utf16()), nullptr, &reader)) &&
            SUCCEEDED(mf().createMediaType(&reqType)) &&
            SUCCEEDED(reqType->SetGUID(kMfMtMajorType, kMfMediaTypeAudio)) &&
            SUCCEEDED(reqType->SetGUID(kMfMtSubtype, kMfAudioFormatFloat)) &&
            SUCCEEDED(reader->SetCurrentMediaType(kMfFirstAudioStream, nullptr, reqType)) &&
            SUCCEEDED(reader->GetCurrentMediaType(kMfFirstAudioStream, &outType));
        if (reqType) reqType->Release();
        UINT32 ch = 0, sr = 0;
        if (ok && SUCCEEDED(outType->GetUINT32(kMfMtAudioNumChannels, &ch)) &&
            SUCCEEDED(outType->GetUINT32(kMfMtAudioSampleRate, &sr)) && ch > 0 && sr > 0) {
            d.channels = ch;
            d.sampleRate = sr;
            PROPVARIANT dur{};
            if (SUCCEEDED(reader->GetPresentationAttribute(kMfMediaSource, kMfPdDuration, &dur)) &&
                dur.vt == VT_UI8) {
                decodedSeconds = dur.uhVal.QuadPart / 10000000.0;
            }
            d.mfReader = reader;
            reader = nullptr;
        } else {
            ok = false;
        }
        if (outType) outType->Release();
        if (reader) reader->Release();
        if (!ok) { d.problem = "The selected file could not be decoded."; return; }
    } else
#endif
    {
        auto decoder = ma_decoder_config_init(ma_format_f32, 0, 0);
#ifdef Q_OS_WIN
        const auto opened = ma_decoder_init_file_w(reinterpret_cast<const wchar_t *>(file.utf16()), &decoder, &d.decoder);
#else
        const auto opened = ma_decoder_init_file(QFile::encodeName(file).constData(), &decoder, &d.decoder);
#endif
        if (opened != MA_SUCCESS) { d.problem = "The selected file could not be decoded."; return; }
        d.haveDecoder = true;
        d.channels = d.decoder.outputChannels;
        d.sampleRate = d.decoder.outputSampleRate;
        ma_uint64 frames = 0;
        if (ma_decoder_get_length_in_pcm_frames(&d.decoder, &frames) == MA_SUCCESS)
            decodedSeconds = double(frames) / d.sampleRate;
    }
    auto config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = d.channels;
    config.sampleRate = d.sampleRate;
    config.dataCallback = Data::render;
    config.pUserData = &d;
#ifdef Q_OS_WIN
    ma_device_id id{};
    if (!d.silent && d.outputMode == "exclusive")
        config.playback.shareMode = ma_share_mode_exclusive;
    if (d.mixer == "hardware" && !controlHardwareVolume(d.output, &d.volume)) {
        stop();
        d.problem = "Hardware volume control is unavailable. Choose Software mixing in Settings.";
        return;
    }
    if (!d.output.isEmpty()) {
        if (d.output.size() >= int(sizeof(id.wasapi) / sizeof(id.wasapi[0]))) {
            stop();
            d.problem = "The saved output device ID is invalid.";
            return;
        }
        d.output.toWCharArray(id.wasapi);
        config.playback.pDeviceID = &id;
    }
#endif
    if (ma_device_init(&d.context, &config, &d.device) != MA_SUCCESS) {
        stop();
        d.problem = d.outputMode == "exclusive"
            ? "Could not open exclusive WASAPI. Close other audio apps or choose Shared in Settings."
            : "Could not open the selected output device.";
        return;
    }
    d.haveDevice = true;
    if (d.mixer == "software") ma_device_set_master_volume(&d.device, d.volume / 100.f);
    d.seconds = decodedSeconds;
    if (ma_device_start(&d.device) != MA_SUCCESS) {
        stop();
        d.problem = "Could not start the selected output device.";
        return;
    }
    d.playing = true;
    m_finishPlayback.start();
}
}
