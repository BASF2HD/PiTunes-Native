#include "Backend.h"
#include "models/Domain.h"
#include "rendering/HardwareCapabilities.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImage>
#include <QImageReader>
#include <QJsonDocument>
#include <QPointer>
#include <QQueue>
#include <QSaveFile>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <QUuid>
#include <QtConcurrent>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>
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
#ifdef Q_OS_WIN
#include <windows.h>
#include <winhttp.h>
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <endpointvolume.h>
#endif
#include <miniaudio.h>
#ifdef Q_OS_MACOS
#include "MacTrackPlayer.h"
#include <AudioToolbox/AudioToolbox.h>
#endif

namespace PiTunes {
struct NavidromeSyncState {
    std::atomic_bool cancelled{false};
    std::atomic<int> albumsToFetch{-1};
    std::atomic<int> albumsFetched{0};
};

namespace {
constexpr int libraryLimit = 50000;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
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
        q.exec("CREATE INDEX IF NOT EXISTS tracks_album ON tracks(album_id,track,title)") &&
        q.exec("CREATE TABLE IF NOT EXISTS favourites (kind TEXT, id TEXT, PRIMARY KEY(kind,id))") &&
        q.exec("CREATE TABLE IF NOT EXISTS playlists (id TEXT PRIMARY KEY, name TEXT NOT NULL)") &&
        q.exec("CREATE TABLE IF NOT EXISTS playlist_items (playlist TEXT, file TEXT, PRIMARY KEY(playlist,file))") &&
        q.exec("CREATE TABLE IF NOT EXISTS radio_stations (id TEXT PRIMARY KEY, url TEXT UNIQUE, info BLOB NOT NULL)") &&
        q.exec("CREATE TABLE IF NOT EXISTS navidrome_config (key TEXT PRIMARY KEY, value TEXT NOT NULL)") &&
        q.exec("CREATE TABLE IF NOT EXISTS navidrome_album_map (db_album_id INTEGER, nav_album_id TEXT, PRIMARY KEY(db_album_id, nav_album_id))");
}

QString tagValue(const TagLib::String &str) {
    return QString::fromUtf8(str.toCString(true)).trimmed();
}

QString scanLibrary(const QString &index, const QString &root) {
    if (!QDir(root).exists()) return "The music folder is unavailable.";
    Database db(index);
    if (!db.connection.isOpen() || !schema(db.connection) || !db.connection.transaction()) return "Could not open the local music index.";
    QSqlQuery remove(db.connection);
    if (!remove.exec("DELETE FROM tracks WHERE file NOT LIKE 'navidrome:%' AND file NOT LIKE 'cloud:%'")) return remove.lastError().text();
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

QByteArray saveJpegTier(const QImage &source, int edge, int quality, const QString &destPath) {
    QImage scaled = source.width() > edge || source.height() > edge
        ? source.scaled(edge, edge, Qt::KeepAspectRatio, Qt::SmoothTransformation)
        : source;
    QByteArray encoded;
    QBuffer buffer(&encoded);
    buffer.open(QIODevice::WriteOnly);
    if (!scaled.save(&buffer, "JPEG", quality) || encoded.isEmpty()) return {};
    QDir().mkpath(QFileInfo(destPath).absolutePath());
    QSaveFile file(destPath);
    if (file.open(QIODevice::WriteOnly) && file.write(encoded) == encoded.size()) {
        file.commit();
    }
    return encoded;
}

QString localArtCacheKey(const QString &trackPath, const QString &folderArt) {
    QByteArray identity;
    for (const auto &path : {trackPath, folderArt}) {
        const QFileInfo file(path);
        identity += path.toUtf8() + '\0' + QByteArray::number(file.lastModified().toMSecsSinceEpoch())
            + '\0' + QByteArray::number(file.size()) + '\0';
    }
    return "local-" + QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex());
}

QString coverCachePath(const QString &dir, int size, const QString &key) {
    return QDir(dir).filePath(QString("%1/%2.jpg").arg(size).arg(key));
}

QByteArray ensureArtCached(const QString &cacheDir, int albumId, const QString &trackPath,
                           const QString &folderArt, int requestedSize, int displayEdge, int microEdge, bool cacheOnly = false) {
    const int tierEdge = qBound(320, displayEdge, 600);
    const int tierMicro = qBound(64, microEdge, 256);
    const int tierQuality = tierEdge >= 600 ? 92 : 88;
    const bool wantMicro = requestedSize > 0 && requestedSize <= tierMicro;
    const auto key = localArtCacheKey(trackPath, folderArt);
    const auto microPath = coverCachePath(cacheDir, tierMicro, key);
    const auto displayPath = coverCachePath(cacheDir, tierEdge, key);
    const QString &preferredPath = wantMicro ? microPath : displayPath;
    if (!cacheDir.isEmpty() && albumId > 0) {
        QFile cached(preferredPath);
        if (cached.size() > 0 && cached.size() <= 4 * 1024 * 1024 && cached.open(QIODevice::ReadOnly)) {
            return cached.readAll();
        }
    }
    if (cacheOnly) return {};
    QByteArray raw;
    if (!trackPath.isEmpty()) raw = embeddedArt(trackPath);
    if (raw.isEmpty() && !folderArt.isEmpty()) {
        QFile file(folderArt);
        if (file.size() > 0 && file.size() <= 4 * 1024 * 1024 && file.open(QIODevice::ReadOnly)) {
            raw = file.read(4 * 1024 * 1024 + 1);
        }
    }
    if (raw.isEmpty() || cacheDir.isEmpty() || albumId <= 0) return raw;
    QImage decoded;
    if (!decoded.loadFromData(raw) || decoded.isNull()) return raw;
    const QByteArray microBytes = saveJpegTier(decoded, tierMicro, tierMicro >= 128 ? 85 : 82, microPath);
    const QByteArray displayBytes = saveJpegTier(decoded, tierEdge, tierQuality, displayPath);
    return wantMicro ? (microBytes.isEmpty() ? raw : microBytes)
                     : (displayBytes.isEmpty() ? raw : displayBytes);
}

QJsonObject song(const QSqlQuery &q) {
    return {{"file", q.value(0).toString()}, {"albumId", q.value(1).toInt()}, {"title", q.value(2).toString()},
            {"artist", q.value(3).toString()}, {"trackNumber", q.value(4).toInt()}, {"duration", q.value(5).toInt()},
            {"codec", q.value(6).toString()}, {"album", q.value(7).toString()}, {"year", q.value(8).toInt()},
            {"artUrl", artPath(q.value(1).toInt())}};
}

const char joinedTracks[] = "SELECT t.*,a.title,a.year FROM tracks t JOIN albums a ON a.id=t.album_id";

QString normalizeSearchText(const QString &value) {
    const QString decomposed = value.normalized(QString::NormalizationForm_KD);
    QString out;
    out.reserve(decomposed.size());
    bool lastSpace = true;
    for (const QChar ch : decomposed) {
        if (ch.category() == QChar::Mark_NonSpacing || ch.category() == QChar::Mark_SpacingCombining) continue;
        if (ch.isLetterOrNumber()) {
            out.append(ch.toLower());
            lastSpace = false;
        } else if (!lastSpace) {
            out.append(QLatin1Char(' '));
            lastSpace = true;
        }
    }
    if (!out.isEmpty() && out.back() == QLatin1Char(' ')) out.chop(1);
    return out;
}

QString collapseSearchSpaces(const QString &normalized) {
    QString out;
    out.reserve(normalized.size());
    for (const QChar ch : normalized) {
        if (ch != QLatin1Char(' ')) out.append(ch);
    }
    return out;
}

int rankSearchMatch(const QString &normTitle, const QString &normMeta,
                    const QString &normQuery, const QStringList &tokens,
                    const QString &collapsedQuery) {
    if (normQuery.isEmpty() || tokens.isEmpty()) return -1;
    const QString combined = normMeta.isEmpty() ? normTitle : (normTitle + QLatin1Char(' ') + normMeta);
    const bool phraseInCombined = combined.contains(normQuery);
    const auto matchesToken = [](const QString &haystack, const QString &token, bool wordStartOnly) {
        if (!wordStartOnly) return haystack.contains(token);
        return haystack.startsWith(token) || haystack.contains(QLatin1Char(' ') + token);
    };
    bool allTokens = phraseInCombined;
    if (!allTokens) {
        allTokens = true;
        const bool requireWordStart = tokens.size() > 1;
        for (const auto &token : tokens) {
            if (!matchesToken(combined, token, requireWordStart)) {
                allTokens = false;
                break;
            }
        }
    }
    bool collapsedMatch = false;
    if (!allTokens) {
        if (collapsedQuery.size() >= 3 && collapseSearchSpaces(combined).contains(collapsedQuery)) {
            collapsedMatch = true;
        } else {
            return -1;
        }
    }
    if (normTitle == normQuery) return 0;
    if (normTitle.startsWith(normQuery)) return 1;
    if (normTitle.contains(QLatin1Char(' ') + normQuery)) return 2;
    if (normTitle.contains(normQuery)) return 3;
    if (!collapsedMatch) {
        bool allInTitle = true;
        const bool requireWordStart = tokens.size() > 1;
        for (const auto &token : tokens) {
            if (!matchesToken(normTitle, token, requireWordStart)) { allInTitle = false; break; }
        }
        if (allInTitle) return 4;
    } else if (collapseSearchSpaces(normTitle).contains(collapsedQuery)) {
        return 4;
    }
    return 5;
}

QString sourceClause(const QString &mode) {
    if (mode == "local") return " AND a.folder NOT LIKE 'navidrome:%'";
    if (mode == "navidrome") return " AND a.folder LIKE 'navidrome:%'";
    return {};
}

QString albumOrder(const QString &sort) {
    if (sort == "year-desc") return "a.year DESC,a.title COLLATE NOCASE,a.id";
    if (sort == "year-asc") return "a.year ASC,a.title COLLATE NOCASE,a.id";
    if (sort == "artist") return "a.artist COLLATE NOCASE,a.title COLLATE NOCASE,a.id";
    return "a.title COLLATE NOCASE,a.id";
}

QString songOrder(const QString &sort) {
    const QString title = "t.title COLLATE NOCASE,t.file";
    if (sort == "year-desc") return "a.year DESC," + title;
    if (sort == "year-asc") return "a.year ASC," + title;
    return title;
}

bool applyAlbumFilter(const QString &filter, QString &where, QVariantList &bindings) {
    if (filter.isEmpty() || filter == "all") return true;
    if (filter.startsWith("artist:")) {
        where += " AND a.artist=?";
        bindings.append(filter.mid(7));
    } else if (filter.startsWith("year:")) {
        where += " AND a.year=?";
        bindings.append(filter.mid(5).toInt());
    } else if (filter.startsWith("favourite")) {
        where += " AND EXISTS(SELECT 1 FROM favourites f WHERE f.kind='album' AND f.id=CAST(a.id AS TEXT))";
    } else {
        return false;
    }
    return true;
}

QStringList orderedFiles(QSqlDatabase &db, const QString &sql, const QVariantList &bindings = {}) {
    QSqlQuery query(db);
    query.prepare(sql);
    for (const auto &value : bindings) query.addBindValue(value);
    QStringList files;
    if (query.exec()) {
        while (query.next()) files.append(query.value(0).toString());
    }
    return files;
}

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

struct WinHttpHandle {
    HINTERNET handle = nullptr;
    explicit WinHttpHandle(HINTERNET h = nullptr) : handle(h) {}
    WinHttpHandle(const WinHttpHandle &) = delete;
    WinHttpHandle &operator=(const WinHttpHandle &) = delete;
    ~WinHttpHandle() { if (handle) WinHttpCloseHandle(handle); }
    operator HINTERNET() const { return handle; }
};

QByteArray winHttpGet(QUrl current, int maxBytes, bool sameOriginRedirect, QString &outError) {
    WinHttpHandle session(WinHttpOpen(L"PiTunes-Native standalone", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        outError = "Could not initialise Windows HTTP client.";
        return {};
    }
    WinHttpSetTimeouts(session, 5000, 6000, 8000, 10000);
    DWORD protocols = 0x00000800u | 0x00002000u; // TLS 1.2 | TLS 1.3
    if (!WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols))) {
        protocols = 0x00000800u; // TLS 1.2 fallback
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
    }
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    const QString initialHost = current.host().toLower();
    const bool initialSecure = current.scheme() == "https";
    for (int hop = 0; hop <= 3; ++hop) {
        const bool secure = current.scheme() == "https";
        if ((!secure && current.scheme() != "http") || current.host().isEmpty() || !current.userInfo().isEmpty()) {
            outError = "Invalid redirect URL.";
            return {};
        }
        const QString host = current.host();
        const INTERNET_PORT port = INTERNET_PORT(current.port(secure ? 443 : 80));
        QString resource = current.path(QUrl::FullyEncoded);
        if (resource.isEmpty()) resource = "/";
        if (current.hasQuery()) resource += "?" + current.query(QUrl::FullyEncoded);

        WinHttpHandle connection(WinHttpConnect(session, reinterpret_cast<LPCWSTR>(host.utf16()), port, 0));
        if (!connection) {
            outError = "Could not connect to server.";
            return {};
        }
        WinHttpHandle request(WinHttpOpenRequest(
            connection, L"GET", reinterpret_cast<LPCWSTR>(resource.utf16()),
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
            secure ? WINHTTP_FLAG_SECURE : 0));
        if (!request) {
            outError = "Could not create HTTP request.";
            return {};
        }
        const wchar_t *headers = L"Accept: application/json, image/*, */*\r\n";
        if (!WinHttpSendRequest(request, headers, DWORD(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            outError = "Network request failed.";
            return {};
        }
        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
            outError = "Missing HTTP status.";
            return {};
        }
        if (statusCode == 301 || statusCode == 302 || statusCode == 303 || statusCode == 307 || statusCode == 308) {
            DWORD locBytes = 0;
            WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                                nullptr, &locBytes, WINHTTP_NO_HEADER_INDEX);
            if (locBytes == 0 || locBytes > 4096) {
                outError = "Redirect missing location.";
                return {};
            }
            std::vector<wchar_t> locBuf(locBytes / sizeof(wchar_t) + 1, L'\0');
            if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                                     locBuf.data(), &locBytes, WINHTTP_NO_HEADER_INDEX)) {
                outError = "Could not read redirect location.";
                return {};
            }
            const QUrl next = current.resolved(QUrl(QString::fromWCharArray(locBuf.data())));
            if (sameOriginRedirect && next.host().toLower() != initialHost) {
                outError = "Cross-origin redirect rejected.";
                return {};
            }
            if (!sameOriginRedirect && initialSecure && next.scheme() != "https") {
                outError = "Insecure redirect rejected.";
                return {};
            }
            current = next;
            continue;
        }
        if (statusCode < 200 || statusCode >= 300) {
            outError = QString("HTTP error %1.").arg(statusCode);
            return {};
        }
        QByteArray data;
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(request, &avail)) {
                outError = "Failed while reading response.";
                return {};
            }
            if (avail == 0) break;
            if (data.size() + int(avail) > maxBytes) {
                outError = "Response exceeded maximum size.";
                return {};
            }
            const int offset = data.size();
            data.resize(offset + int(avail));
            DWORD readBytes = 0;
            if (!WinHttpReadData(request, data.data() + offset, avail, &readBytes)) {
                outError = "Failed to read response payload.";
                return {};
            }
            data.resize(offset + int(readBytes));
        }
        outError.clear();
        return data;
    }
    outError = "Too many HTTP redirects.";
    return {};
}
#endif

std::atomic<bool> g_backendShuttingDown{false};

#ifndef Q_OS_WIN
QByteArray qtHttpGetBytes(QNetworkAccessManager &mgr, const QUrl &url, int maxBytes, QString &outError) {
    if (g_backendShuttingDown.load(std::memory_order_acquire)) {
        outError = "Cancelled.";
        return {};
    }
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "PiTunes-Native/1.0");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setMaximumRedirectsAllowed(3);
    auto *reply = mgr.get(req);
    reply->setReadBufferSize(maxBytes + 1);
    QByteArray data;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    timeout.setInterval(15000);
    QTimer cancelPoll;
    cancelPoll.setInterval(50);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [reply, &loop] {
        reply->abort();
        loop.quit();
    });
    QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [reply, &loop] {
        if (g_backendShuttingDown.load(std::memory_order_acquire)) {
            reply->abort();
            loop.quit();
        }
    });
    QObject::connect(reply, &QNetworkReply::readyRead, reply, [&] {
        data.append(reply->read(maxBytes + 1 - data.size()));
        if (data.size() > maxBytes) reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timeout.start();
    cancelPoll.start();
    if (!reply->isFinished()) loop.exec();
    cancelPoll.stop();
    timeout.stop();
    if (g_backendShuttingDown.load(std::memory_order_acquire) || !reply->isFinished()) {
        reply->disconnect(&loop);
        reply->abort();
        delete reply;
        outError = "Cancelled.";
        return {};
    }
    if (data.size() <= maxBytes) data.append(reply->read(maxBytes + 1 - data.size()));
    if (reply->error() != QNetworkReply::NoError) {
        outError = reply->errorString().isEmpty() ? QString("Network request failed.") : reply->errorString();
        reply->deleteLater();
        return {};
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    reply->deleteLater();
    if (status < 200 || status >= 300) {
        outError = QString("HTTP error %1.").arg(status);
        return {};
    }
    if (data.size() > maxBytes) {
        outError = "Response exceeded maximum size.";
        return {};
    }
    outError.clear();
    return data;
}
#endif

QByteArray httpGetBytes(const QUrl &url, int maxBytes, QString &outError, QNetworkAccessManager *session = nullptr) {
#ifdef Q_OS_WIN
    Q_UNUSED(session);
    return winHttpGet(url, maxBytes, false, outError);
#else
    if (session) return qtHttpGetBytes(*session, url, maxBytes, outError);
    QNetworkAccessManager manager;
    return qtHttpGetBytes(manager, url, maxBytes, outError);
#endif
}

QString normalizeNavidromeUrl(const QString &raw) {
    QString trimmed = raw.trimmed();
    while (trimmed.endsWith('/')) trimmed.chop(1);
    if (trimmed.isEmpty()) return {};
    const QUrl parsed(trimmed);
    if ((parsed.scheme() != "http" && parsed.scheme() != "https") || parsed.host().isEmpty()) return {};
    return trimmed;
}

QString normalizeSourceMode(const QString &raw) {
    const auto mode = raw.trimmed().toLower();
    if (mode == "local" || mode == "navidrome") return mode;
    return "all";
}

QUrl subsonicUrl(const QString &baseUrl, const QString &user, const QString &pass,
                 const QString &endpoint, const QVector<QPair<QString, QString>> &extra = {}) {
    const QString salt = QUuid::createUuid().toString(QUuid::Id128).left(12);
    const QString token = QString::fromLatin1(
        QCryptographicHash::hash((pass + salt).toUtf8(), QCryptographicHash::Md5).toHex());
    QUrl url(baseUrl + "/rest/" + endpoint);
    QUrlQuery q;
    q.addQueryItem("u", user);
    q.addQueryItem("t", token);
    q.addQueryItem("s", salt);
    q.addQueryItem("v", "1.16.1");
    q.addQueryItem("c", "PiTunes");
    q.addQueryItem("f", "json");
    for (const auto &pair : extra) {
        if (!pair.second.isEmpty()) q.addQueryItem(pair.first, pair.second);
    }
    url.setQuery(q);
    return url;
}

QJsonObject subsonicJson(const QString &baseUrl, const QString &user, const QString &pass,
                         const QString &endpoint, const QVector<QPair<QString, QString>> &extra,
                         QString &outError, QNetworkAccessManager *session = nullptr) {
    const auto bytes = httpGetBytes(subsonicUrl(baseUrl, user, pass, endpoint, extra), 16 * 1024 * 1024, outError, session);
    if (!outError.isEmpty()) return {};
    const auto doc = QJsonDocument::fromJson(bytes);
    const auto sub = doc.object().value("subsonic-response").toObject();
    if (sub.isEmpty()) {
        outError = "Server did not return a valid Subsonic response.";
        return {};
    }
    if (sub.value("status").toString() != "ok") {
        const auto msg = sub.value("error").toObject().value("message").toString();
        outError = msg.isEmpty() ? QString("Navidrome authentication or API error.") : msg;
        return {};
    }
    return sub;
}

QString navidromeArtCacheKey(const QString &url, const QString &user, const QString &coverId) {
    const auto identity = url.toUtf8() + '\0' + user.toUtf8() + '\0' + coverId.toUtf8();
    return "navidrome-" + QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex());
}

QByteArray ensureNavidromeArtCached(const QString &cacheDir, const QString &coverId,
                                    const QString &navUrl, const QString &navUser, const QString &navPass,
                                    int requestedSize, int displayEdge, int microEdge, bool cacheOnly = false,
                                    QNetworkAccessManager *session = nullptr) {
    if (coverId.isEmpty() || navUrl.isEmpty() || navUser.isEmpty() || navPass.isEmpty()) return {};
    const int tierEdge = qBound(320, displayEdge, 600);
    const int tierMicro = qBound(64, microEdge, 256);
    const int tierQuality = tierEdge >= 600 ? 92 : 88;
    const bool wantMicro = requestedSize > 0 && requestedSize <= tierMicro;
    const auto key = navidromeArtCacheKey(navUrl, navUser, coverId);
    const auto microPath = coverCachePath(cacheDir, tierMicro, key);
    const auto displayPath = coverCachePath(cacheDir, tierEdge, key);
    const QString &preferredPath = wantMicro ? microPath : displayPath;
    if (!cacheDir.isEmpty()) {
        QFile cached(preferredPath);
        if (cached.size() > 0 && cached.size() <= 4 * 1024 * 1024 && cached.open(QIODevice::ReadOnly)) {
            return cached.readAll();
        }
    }
    if (cacheOnly) return {};
    QString err;
    const auto raw = httpGetBytes(
        subsonicUrl(navUrl, navUser, navPass, "getCoverArt", {{"id", coverId}, {"size", QString::number(wantMicro ? tierMicro : tierEdge)}}),
        4 * 1024 * 1024, err, session);
    if (raw.isEmpty() || cacheDir.isEmpty()) return raw;
    QBuffer buffer;
    buffer.setData(raw);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    const auto original = reader.size();
    if (!original.isValid() || qint64(original.width()) * original.height() > 4096 * 1024) return {};
    const int edge = wantMicro ? tierMicro : tierEdge;
    if (qMax(original.width(), original.height()) > edge)
        reader.setScaledSize(original.scaled(edge, edge, Qt::KeepAspectRatio));
    const auto decoded = reader.read();
    if (decoded.isNull()) return {};
    const QByteArray microBytes = saveJpegTier(decoded, tierMicro, tierMicro >= 128 ? 85 : 82, microPath);
    if (wantMicro) return microBytes.isEmpty() ? raw : microBytes;
    const QByteArray displayBytes = saveJpegTier(decoded, tierEdge, tierQuality, displayPath);
    return displayBytes.isEmpty() ? raw : displayBytes;
}

QString cloudArtCacheKey(const QString &artRef) {
    return "cloud-" + QString::fromLatin1(QCryptographicHash::hash(artRef.toUtf8(), QCryptographicHash::Sha256).toHex());
}

QByteArray ensureCloudArtCached(const QString &cacheDir, const QString &artRef, CloudSources *cloudSources,
                                int requestedSize, int displayEdge, int microEdge, bool cacheOnly = false,
                                QNetworkAccessManager *session = nullptr) {
    if (artRef.isEmpty() || !artRef.startsWith("cloud:")) return {};
    const int tierEdge = qBound(320, displayEdge, 600);
    const int tierMicro = qBound(64, microEdge, 256);
    const int tierQuality = tierEdge >= 600 ? 92 : 88;
    const bool wantMicro = requestedSize > 0 && requestedSize <= tierMicro;
    const auto key = cloudArtCacheKey(artRef);
    const auto microPath = coverCachePath(cacheDir, tierMicro, key);
    const auto displayPath = coverCachePath(cacheDir, tierEdge, key);
    const QString &preferredPath = wantMicro ? microPath : displayPath;
    if (!cacheDir.isEmpty()) {
        QFile cached(preferredPath);
        if (cached.size() > 0 && cached.size() <= 4 * 1024 * 1024 && cached.open(QIODevice::ReadOnly)) {
            return cached.readAll();
        }
    }
    if (cacheOnly || !cloudSources) return {};
    QString err;
    const QUrl url = cloudSources->streamUrlForRef(artRef, err);
    if (!url.isValid()) return {};
    const auto raw = httpGetBytes(url, 4 * 1024 * 1024, err, session);
    if (raw.isEmpty() || cacheDir.isEmpty()) return raw;
    QBuffer buffer;
    buffer.setData(raw);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    const auto original = reader.size();
    if (!original.isValid() || qint64(original.width()) * original.height() > 4096 * 1024) return {};
    const int edge = wantMicro ? tierMicro : tierEdge;
    if (qMax(original.width(), original.height()) > edge)
        reader.setScaledSize(original.scaled(edge, edge, Qt::KeepAspectRatio));
    const auto decoded = reader.read();
    if (decoded.isNull()) return {};
    const QByteArray microBytes = saveJpegTier(decoded, tierMicro, tierMicro >= 128 ? 85 : 82, microPath);
    if (wantMicro) return microBytes.isEmpty() ? raw : microBytes;
    const QByteArray displayBytes = saveJpegTier(decoded, tierEdge, tierQuality, displayPath);
    return displayBytes.isEmpty() ? raw : displayBytes;
}

int artworkPriorityScore(const QString &fileName) {
    const QString lower = fileName.toLower();
    if (lower.startsWith("cover.") || lower.startsWith("folder.") || lower.startsWith("front.")) return 3;
    if (lower.contains("albumart") || lower.contains("cover") || lower.contains("front")) return 2;
    return 1;
}

QString removeCloudSourceFromDb(const QString &indexPath, const QString &sourceId) {
    if (sourceId.isEmpty()) return {};
    Database db(indexPath);
    if (!db.connection.isOpen() || !schema(db.connection) || !db.connection.transaction())
        return "Could not open the music index.";
    const QString likePrefix = "cloud:" + sourceId + "/%";
    QSqlQuery q(db.connection);
    q.prepare("DELETE FROM tracks WHERE file LIKE ?");
    q.addBindValue(likePrefix);
    q.exec();
    q.prepare("DELETE FROM albums WHERE folder LIKE ?");
    q.addBindValue(likePrefix);
    q.exec();
    q.prepare("DELETE FROM albums WHERE folder = ?");
    q.addBindValue("cloud:" + sourceId);
    q.exec();
    if (!db.connection.commit()) return db.connection.lastError().text();
    return {};
}

QString indexCloudSourceInDb(const QString &indexPath, const CloudSources::ActivatedFolder &activated) {
    Database db(indexPath);
    if (!db.connection.isOpen() || !schema(db.connection) || !db.connection.transaction())
        return "Could not open the music index.";
    const QString sid = activated.sourceId;
    const QString likePrefix = "cloud:" + sid + "/%";
    {
        QSqlQuery del(db.connection);
        del.prepare("DELETE FROM tracks WHERE file LIKE ?");
        del.addBindValue(likePrefix);
        del.exec();
        del.prepare("DELETE FROM albums WHERE folder LIKE ? OR folder = ?");
        del.addBindValue(likePrefix);
        del.addBindValue("cloud:" + sid);
        del.exec();
    }

    QHash<QString, QPair<int, QString>> dirArtwork;
    struct CloudAudioFile { QString relPath; QString relDir; QString name; };
    QVector<CloudAudioFile> audioFiles;
    audioFiles.reserve(activated.files.size());
    for (const auto &v : activated.files) {
        const auto obj = v.toObject();
        const QString relPath = obj["path"].toString();
        const QString name = obj["name"].toString();
        const QString kind = obj["kind"].toString();
        const int lastSlash = relPath.lastIndexOf('/');
        const QString relDir = lastSlash >= 0 ? relPath.left(lastSlash) : QString();
        if (kind == "art") {
            const int score = artworkPriorityScore(name);
            if (!dirArtwork.contains(relDir) || score > dirArtwork[relDir].first) {
                dirArtwork[relDir] = {score, "cloud:" + sid + "/" + relPath};
            }
        } else if (kind == "audio") {
            audioFiles.append({relPath, relDir, name});
        }
    }

    QSqlQuery albumQ(db.connection), albumIdQ(db.connection), trackQ(db.connection);
    albumQ.prepare("INSERT INTO albums(folder,title,artist,year,art) VALUES(?,?,?,?,?) "
                   "ON CONFLICT(folder) DO UPDATE SET title=excluded.title,artist=excluded.artist,year=excluded.year,art=excluded.art");
    albumIdQ.prepare("SELECT id FROM albums WHERE folder=?");
    trackQ.prepare("INSERT OR IGNORE INTO tracks VALUES(?,?,?,?,?,?,?)");

    static const QRegularExpression yearRe("(?:^|[\\s(\\[_-])((?:19|20)\\d{2})(?:$|[\\s)\\]_-])");
    static const QRegularExpression trackNumRe("^(\\d{1,3})\\s*(?:[-._)]\\s*|\\s+)(.+)$");

    const QString rootLeaf = activated.folder.isEmpty()
        ? activated.sourceName
        : activated.folder.section('/', -1);

    QHash<QString, int> albumIds;
    int indexed = 0;
    for (const auto &f : audioFiles) {
        if (indexed >= libraryLimit) break;
        ++indexed;
        const QString folderKey = f.relDir.isEmpty() ? ("cloud:" + sid) : ("cloud:" + sid + "/" + f.relDir);
        int aid = albumIds.value(folderKey);
        if (!aid) {
            const auto dirParts = f.relDir.split('/', Qt::SkipEmptyParts);
            QString albumTitle = dirParts.isEmpty() ? rootLeaf : dirParts.last();
            QString artistName = dirParts.size() >= 2 ? dirParts.at(dirParts.size() - 2) : activated.sourceName;
            int year = 0;
            const auto ym = yearRe.match(albumTitle);
            if (ym.hasMatch()) year = ym.captured(1).toInt();
            const QString artRef = dirArtwork.value(f.relDir).second;
            albumQ.bindValue(0, folderKey);
            albumQ.bindValue(1, albumTitle.isEmpty() ? activated.sourceName : albumTitle);
            albumQ.bindValue(2, artistName.isEmpty() ? QString("Unknown artist") : artistName);
            albumQ.bindValue(3, year);
            albumQ.bindValue(4, artRef);
            if (!albumQ.exec()) return albumQ.lastError().text();
            albumIdQ.bindValue(0, folderKey);
            if (!albumIdQ.exec() || !albumIdQ.next()) return "Could not identify indexed cloud album.";
            aid = albumIdQ.value(0).toInt();
            albumIdQ.finish();
            albumIds.insert(folderKey, aid);
        }
        const QFileInfo fi(f.name);
        const QString suffix = fi.suffix().toLower();
        QString title = fi.completeBaseName().trimmed();
        int trackNum = 0;
        const auto tm = trackNumRe.match(title);
        if (tm.hasMatch()) {
            trackNum = tm.captured(1).toInt();
            title = tm.captured(2).trimmed();
        }
        const auto dirParts = f.relDir.split('/', Qt::SkipEmptyParts);
        const QString artistName = dirParts.size() >= 2 ? dirParts.at(dirParts.size() - 2) : activated.sourceName;
        trackQ.bindValue(0, "cloud:" + sid + "/" + f.relPath);
        trackQ.bindValue(1, aid);
        trackQ.bindValue(2, title.isEmpty() ? fi.completeBaseName() : title);
        trackQ.bindValue(3, artistName.isEmpty() ? QString("Unknown artist") : artistName);
        trackQ.bindValue(4, trackNum);
        trackQ.bindValue(5, 0);
        trackQ.bindValue(6, suffix);
        if (!trackQ.exec()) return trackQ.lastError().text();
    }
    if (!db.connection.commit()) return db.connection.lastError().text();
    return {};
}

QString syncNavidromeLibrary(const QString &indexPath, const QString &baseUrl, const QString &user,
                             const QString &pass, NavidromeSyncState &sync) {
    QVector<QJsonObject> remoteAlbums;
    QNetworkAccessManager session;
    int offset = 0;
    constexpr int pageSize = 500;
    for (;;) {
        if (sync.cancelled.load() || g_backendShuttingDown.load(std::memory_order_acquire)) return {};
        QString err;
        const auto sub = subsonicJson(baseUrl, user, pass, "getAlbumList2",
            {{"type", "alphabeticalByName"}, {"size", QString::number(pageSize)}, {"offset", QString::number(offset)}}, err, &session);
        if (!err.isEmpty()) return err;
        const auto listVal = sub.value("albumList2").toObject().value("album");
        QJsonArray batch;
        if (listVal.isArray()) batch = listVal.toArray();
        else if (listVal.isObject()) batch.append(listVal.toObject());
        if (batch.isEmpty()) break;
        for (const auto &v : batch) remoteAlbums.append(v.toObject());
        if (batch.size() < pageSize) break;
        offset += batch.size();
    }

    const int albumCount = int(remoteAlbums.size());
    sync.albumsToFetch.store(albumCount);
    struct AlbumDetail {
        QJsonObject album;
        QString error;
    };
    std::vector<AlbumDetail> details(albumCount);
    if (albumCount > 0) {
        constexpr int maxConcurrentAlbums = 6;
        const int workers = qMin(maxConcurrentAlbums, albumCount);
        std::atomic<int> nextAlbum{0};
        std::atomic_bool fetchFailed{false};
        QThreadPool pool;
        pool.setMaxThreadCount(workers);
        for (int worker = 0; worker < workers; ++worker) {
            (void)QtConcurrent::run(&pool, [&] {
                QNetworkAccessManager workerSession;
                while (!sync.cancelled.load() && !g_backendShuttingDown.load(std::memory_order_acquire) && !fetchFailed.load()) {
                    const int index = nextAlbum.fetch_add(1);
                    if (index >= albumCount) break;
                    const auto id = textValue(remoteAlbums.at(index)["id"]);
                    auto &detail = details[index];
                    const auto sub = subsonicJson(baseUrl, user, pass, "getAlbum", {{"id", id}}, detail.error, &workerSession);
                    detail.album = sub.value("album").toObject();
                    if (detail.album.isEmpty() && detail.error.isEmpty()) detail.error = "Missing album details.";
                    if (!detail.error.isEmpty()) {
                        fetchFailed.store(true);
                        break;
                    }
                    ++sync.albumsFetched;
                }
            });
        }
        pool.waitForDone();
        if (sync.cancelled.load()) return {};
        for (const auto &detail : details) {
            if (!detail.error.isEmpty()) return "Could not fetch Navidrome album details: " + detail.error;
        }
    }

    // Group split soundtrack/compilation albums by (normalizedTitle, year) so multi-singer
    // albums do not appear as duplicate per-song covers in CoverFlow.
    struct GroupedAlbum {
        QString folderKey;
        QString title;
        QString artist;
        QSet<QString> artists;
        QStringList navAlbumIds;
        int year = 0;
        QString coverId;
        QVector<QJsonObject> songs;
    };
    QVector<GroupedAlbum> groups;
    QHash<QString, int> groupIdxByKey;

    for (int index = 0; index < albumCount; ++index) {
        if (sync.cancelled.load()) return {};
        const auto navAlbumId = textValue(remoteAlbums.at(index)["id"]);
        if (navAlbumId.isEmpty()) continue;
        const auto albumObj = std::move(details[index].album);
        const auto songsVal = albumObj.value("song");
        QJsonArray songs;
        if (songsVal.isArray()) songs = songsVal.toArray();
        else if (songsVal.isObject()) songs.append(songsVal.toObject());
        if (songs.isEmpty()) continue;

        const QString title = textValue(albumObj["name"]).isEmpty()
            ? (textValue(albumObj["title"]).isEmpty() ? QString("Unknown album") : textValue(albumObj["title"]))
            : textValue(albumObj["name"]);
        const QString artist = textValue(albumObj["artist"]).isEmpty() ? QString("Unknown artist") : textValue(albumObj["artist"]);
        const int year = int(numberValue(albumObj["year"]));
        const QString coverId = textValue(albumObj["coverArt"]).isEmpty() ? navAlbumId : textValue(albumObj["coverArt"]);
        const QString normTitle = title.toLower().trimmed();
        const QString groupKey = (!normTitle.isEmpty() && normTitle != "unknown album")
            ? QString("navidrome:grp:%1|%2").arg(normTitle).arg(year)
            : QString("navidrome:%1").arg(navAlbumId);

        auto it = groupIdxByKey.find(groupKey);
        if (it == groupIdxByKey.end()) {
            GroupedAlbum g;
            g.folderKey = groupKey;
            g.title = title;
            g.artist = artist;
            g.artists.insert(artist.toLower());
            g.navAlbumIds.append(navAlbumId);
            g.year = year;
            g.coverId = coverId;
            for (const auto &sv : songs) g.songs.append(sv.toObject());
            groupIdxByKey.insert(groupKey, groups.size());
            groups.append(std::move(g));
        } else {
            auto &g = groups[it.value()];
            g.artists.insert(artist.toLower());
            if (!g.navAlbumIds.contains(navAlbumId)) g.navAlbumIds.append(navAlbumId);
            if (g.artists.size() > 1) g.artist = "Various Artists";
            if (g.coverId.isEmpty() && !coverId.isEmpty()) g.coverId = coverId;
            for (const auto &sv : songs) g.songs.append(sv.toObject());
        }
    }

    Database db(indexPath);
    if (!db.connection.isOpen() || !schema(db.connection)) return "Could not open the local music index.";

    QSet<QString> seenFolders;
    QSet<QString> seenFiles;
    QHash<QString, int> navAlbumToDbId;
    QSqlQuery upsertAlbum(db.connection), findAlbum(db.connection), upsertTrack(db.connection), mapAlbum(db.connection);
    upsertAlbum.prepare("INSERT INTO albums(folder,title,artist,year,art) VALUES(?,?,?,?,?) "
                        "ON CONFLICT(folder) DO UPDATE SET title=excluded.title,artist=excluded.artist,year=excluded.year,art=excluded.art");
    findAlbum.prepare("SELECT id FROM albums WHERE folder=?");
    upsertTrack.prepare("INSERT INTO tracks(file,album_id,title,artist,track,seconds,codec) VALUES(?,?,?,?,?,?,?) "
                        "ON CONFLICT(file) DO UPDATE SET album_id=excluded.album_id,title=excluded.title,"
                        "artist=excluded.artist,track=excluded.track,seconds=excluded.seconds,codec=excluded.codec");
    mapAlbum.prepare("INSERT OR IGNORE INTO navidrome_album_map(db_album_id, nav_album_id) VALUES(?,?)");
    {
        QSqlQuery clearMap(db.connection);
        clearMap.exec("DELETE FROM navidrome_album_map");
    }

    for (const auto &g : groups) {
        if (sync.cancelled.load()) return {};
        seenFolders.insert(g.folderKey);
        const QString artRef = "navidrome:" + g.coverId;
        if (!db.connection.transaction()) continue;
        upsertAlbum.bindValue(0, g.folderKey);
        upsertAlbum.bindValue(1, g.title);
        upsertAlbum.bindValue(2, g.artist);
        upsertAlbum.bindValue(3, g.year);
        upsertAlbum.bindValue(4, artRef);
        if (!upsertAlbum.exec()) { db.connection.rollback(); continue; }
        findAlbum.bindValue(0, g.folderKey);
        if (!findAlbum.exec() || !findAlbum.next()) { db.connection.rollback(); continue; }
        const int dbAlbumId = findAlbum.value(0).toInt();
        findAlbum.finish();
        for (const auto &nid : g.navAlbumIds) {
            navAlbumToDbId.insert(nid, dbAlbumId);
            mapAlbum.bindValue(0, dbAlbumId);
            mapAlbum.bindValue(1, nid);
            mapAlbum.exec();
        }

        int idx = 0;
        for (const auto &songObj : g.songs) {
            ++idx;
            const auto navSongId = textValue(songObj["id"]);
            if (navSongId.isEmpty()) continue;
            const QString fileKey = "navidrome:" + navSongId;
            seenFiles.insert(fileKey);
            const QString songTitle = textValue(songObj["title"]).isEmpty() ? QString("Unknown track") : textValue(songObj["title"]);
            const QString songArtist = textValue(songObj["artist"]).isEmpty() ? g.artist : textValue(songObj["artist"]);
            const int trackNo = int(numberValue(songObj["track"], idx));
            const int secs = int(numberValue(songObj["duration"], 0));
            const QString codec = textValue(songObj["suffix"]).toLower();
            upsertTrack.bindValue(0, fileKey);
            upsertTrack.bindValue(1, dbAlbumId);
            upsertTrack.bindValue(2, songTitle);
            upsertTrack.bindValue(3, songArtist);
            upsertTrack.bindValue(4, trackNo);
            upsertTrack.bindValue(5, secs);
            upsertTrack.bindValue(6, codec.isEmpty() ? QString("mp3") : codec);
            upsertTrack.exec();
        }
        db.connection.commit();
    }

    if (db.connection.transaction()) {
        QSqlQuery existingTracks(db.connection), delTrack(db.connection);
        delTrack.prepare("DELETE FROM tracks WHERE file=?");
        if (existingTracks.exec("SELECT file FROM tracks WHERE file LIKE 'navidrome:%'")) {
            while (existingTracks.next()) {
                const auto f = existingTracks.value(0).toString();
                if (!seenFiles.contains(f)) {
                    delTrack.bindValue(0, f);
                    delTrack.exec();
                }
            }
        }
        QSqlQuery existingAlbums(db.connection), delAlbum(db.connection);
        delAlbum.prepare("DELETE FROM albums WHERE folder=?");
        if (existingAlbums.exec("SELECT folder FROM albums WHERE folder LIKE 'navidrome:%'")) {
            while (existingAlbums.next()) {
                const auto fld = existingAlbums.value(0).toString();
                if (!seenFolders.contains(fld)) {
                    delAlbum.bindValue(0, fld);
                    delAlbum.exec();
                }
            }
        }
        db.connection.commit();
    }

    // 1. Sync starred albums & songs from Navidrome (rest/getStarred2)
    if (!sync.cancelled.load()) {
        QString starErr;
        const auto starSub = subsonicJson(baseUrl, user, pass, "getStarred2", {}, starErr);
        if (starErr.isEmpty() && db.connection.transaction()) {
            const auto starred = starSub.value("starred2").toObject();
            QSet<QString> remoteFavAlbums, remoteFavTracks;
            const auto collectArray = [](const QJsonValue &v) {
                QJsonArray out;
                if (v.isArray()) out = v.toArray();
                else if (v.isObject()) out.append(v.toObject());
                return out;
            };
            for (const auto &av : collectArray(starred.value("album"))) {
                const auto nid = textValue(av.toObject()["id"]);
                const int dbId = navAlbumToDbId.value(nid, 0);
                if (dbId > 0) remoteFavAlbums.insert(QString::number(dbId));
            }
            for (const auto &sv : collectArray(starred.value("song"))) {
                const auto sid = textValue(sv.toObject()["id"]);
                if (!sid.isEmpty()) remoteFavTracks.insert("navidrome:" + sid);
            }
            QSqlQuery delFav(db.connection), insFav(db.connection);
            delFav.exec("DELETE FROM favourites WHERE kind='track' AND id LIKE 'navidrome:%'");
            delFav.exec("DELETE FROM favourites WHERE kind='album' AND id IN (SELECT CAST(id AS TEXT) FROM albums WHERE folder LIKE 'navidrome:%')");
            insFav.prepare("INSERT OR IGNORE INTO favourites(kind, id) VALUES(?, ?)");
            for (const auto &aid : remoteFavAlbums) {
                insFav.bindValue(0, "album"); insFav.bindValue(1, aid); insFav.exec();
            }
            for (const auto &tid : remoteFavTracks) {
                insFav.bindValue(0, "track"); insFav.bindValue(1, tid); insFav.exec();
            }
            db.connection.commit();
        }
    }

    // 2. Sync playlists from Navidrome (rest/getPlaylists + rest/getPlaylist)
    if (!sync.cancelled.load()) {
        QString plErr;
        const auto plSub = subsonicJson(baseUrl, user, pass, "getPlaylists", {}, plErr);
        if (plErr.isEmpty()) {
            const auto plVal = plSub.value("playlists").toObject().value("playlist");
            QJsonArray playlists;
            if (plVal.isArray()) playlists = plVal.toArray();
            else if (plVal.isObject()) playlists.append(plVal.toObject());
            QSet<QString> seenPlaylists;
            for (const auto &pv : playlists) {
                if (sync.cancelled.load()) break;
                const auto pObj = pv.toObject();
                const auto pid = textValue(pObj["id"]);
                const auto pname = textValue(pObj["name"]);
                if (pid.isEmpty() || pname.isEmpty()) continue;
                const QString localPlId = "navidrome:" + pid;
                seenPlaylists.insert(localPlId);
                QString detailErr;
                const auto detailSub = subsonicJson(baseUrl, user, pass, "getPlaylist", {{"id", pid}}, detailErr);
                if (!detailErr.isEmpty()) continue;
                const auto entryVal = detailSub.value("playlist").toObject().value("entry");
                QJsonArray entries;
                if (entryVal.isArray()) entries = entryVal.toArray();
                else if (entryVal.isObject()) entries.append(entryVal.toObject());
                if (db.connection.transaction()) {
                    QSqlQuery q(db.connection);
                    q.prepare("INSERT OR REPLACE INTO playlists(id, name) VALUES(?, ?)");
                    q.bindValue(0, localPlId); q.bindValue(1, pname); q.exec();
                    q.prepare("DELETE FROM playlist_items WHERE playlist=?");
                    q.bindValue(0, localPlId); q.exec();
                    q.prepare("INSERT OR IGNORE INTO playlist_items(playlist, file) VALUES(?, ?)");
                    for (const auto &ev : entries) {
                        const auto sid = textValue(ev.toObject()["id"]);
                        if (sid.isEmpty()) continue;
                        q.bindValue(0, localPlId); q.bindValue(1, "navidrome:" + sid); q.exec();
                    }
                    db.connection.commit();
                }
            }
            if (db.connection.transaction()) {
                QSqlQuery existing(db.connection), delPl(db.connection), delItems(db.connection);
                delPl.prepare("DELETE FROM playlists WHERE id=?");
                delItems.prepare("DELETE FROM playlist_items WHERE playlist=?");
                if (existing.exec("SELECT id FROM playlists WHERE id LIKE 'navidrome:%'")) {
                    while (existing.next()) {
                        const auto lid = existing.value(0).toString();
                        if (!seenPlaylists.contains(lid)) {
                            delItems.bindValue(0, lid); delItems.exec();
                            delPl.bindValue(0, lid); delPl.exec();
                        }
                    }
                }
                db.connection.commit();
            }
        }
    }

    // 3. Sync saved internet radio stations from Navidrome (rest/getInternetRadioStations)
    if (!sync.cancelled.load()) {
        QString rErr;
        const auto rSub = subsonicJson(baseUrl, user, pass, "getInternetRadioStations", {}, rErr);
        if (rErr.isEmpty()) {
            const auto rVal = rSub.value("internetRadioStations").toObject().value("internetRadioStation");
            QJsonArray stations;
            if (rVal.isArray()) stations = rVal.toArray();
            else if (rVal.isObject()) stations.append(rVal.toObject());
            QSet<QString> seenStations;
            QMap<QString, QString> existingFavicons;
            {
                QSqlQuery prev(db.connection);
                if (prev.exec("SELECT id, info FROM radio_stations WHERE id LIKE 'navidrome:%'")) {
                    while (prev.next()) {
                        const auto oldObj = QJsonDocument::fromJson(prev.value(1).toByteArray()).object();
                        const auto fav = textValue(oldObj["favicon"]).isEmpty()
                            ? textValue(oldObj["artUrl"]) : textValue(oldObj["favicon"]);
                        if (fav.startsWith("http://") || fav.startsWith("https://"))
                            existingFavicons.insert(prev.value(0).toString(), fav);
                    }
                }
            }
            if (db.connection.transaction()) {
                QSqlQuery upsert(db.connection);
                upsert.prepare("INSERT OR REPLACE INTO radio_stations(id, url, info) VALUES(?, ?, ?)");
                for (const auto &sv : stations) {
                    const auto sObj = sv.toObject();
                    const auto sid = textValue(sObj["id"]);
                    const auto sname = textValue(sObj["name"]);
                    const QUrl surl(textValue(sObj["streamUrl"]));
                    if (sid.isEmpty() || sname.isEmpty() ||
                        (surl.scheme() != "http" && surl.scheme() != "https") || surl.host().isEmpty()) continue;
                    const QString localId = "navidrome:" + sid;
                    seenStations.insert(localId);
                    QJsonObject info{
                        {"id", localId},
                        {"name", sname},
                        {"url", surl.toString()},
                        {"streamUrl", surl.toString()},
                        {"homepage", textValue(sObj["homePageUrl"])},
                        {"source", "navidrome"}
                    };
                    const auto savedFav = existingFavicons.value(localId);
                    if (!savedFav.isEmpty()) {
                        info["favicon"] = savedFav;
                        info["artUrl"] = savedFav;
                    }
                    upsert.bindValue(0, localId);
                    upsert.bindValue(1, surl.toString());
                    upsert.bindValue(2, QJsonDocument(info).toJson(QJsonDocument::Compact));
                    upsert.exec();
                }
                QSqlQuery existing(db.connection), delSt(db.connection);
                delSt.prepare("DELETE FROM radio_stations WHERE id=?");
                if (existing.exec("SELECT id FROM radio_stations WHERE id LIKE 'navidrome:%'")) {
                    while (existing.next()) {
                        const auto lid = existing.value(0).toString();
                        if (!seenStations.contains(lid)) { delSt.bindValue(0, lid); delSt.exec(); }
                    }
                }
                db.connection.commit();
            }
        }
    }
    return {};
}

QString radioIconCachePath(const QString &artCache, const QString &remoteUrl) {
    if (artCache.isEmpty() || remoteUrl.isEmpty()) return {};
    const QString digest = QString::fromLatin1(
        QCryptographicHash::hash(remoteUrl.toUtf8(), QCryptographicHash::Sha256).toHex()).left(32);
    return artCache + "/radio-icons/" + digest;
}

QByteArray readRadioIconCache(const QString &artCache, const QString &remoteUrl) {
    const auto path = radioIconCachePath(artCache, remoteUrl);
    if (path.isEmpty()) return {};
    const QFileInfo info(path);
    if (!info.exists() || info.size() <= 0) return {};
    if (info.lastModified().secsTo(QDateTime::currentDateTime()) > 7 * 86400) return {};
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray{};
}

void writeRadioIconCache(const QString &artCache, const QString &remoteUrl, const QByteArray &bytes) {
    if (bytes.isEmpty()) return;
    const auto path = radioIconCachePath(artCache, remoteUrl);
    if (path.isEmpty()) return;
    QDir().mkpath(QFileInfo(path).path());
    QSaveFile f(path);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(bytes);
        f.commit();
    }
}

QString sanitizeRadioFavicon(const QString &raw) {
    const auto trimmed = raw.trimmed();
    if (!trimmed.startsWith("http://") && !trimmed.startsWith("https://")) return {};
    const QUrl u(trimmed);
    if (u.host().isEmpty() || !u.userInfo().isEmpty()) return {};
    return trimmed;
}

QString lookupRadioFavicon(const QJsonObject &station, const QString &artCache,
                           QNetworkAccessManager *session, const std::atomic<bool> &cancelled) {
    static const QStringList mirrors{
        "https://de1.api.radio-browser.info",
        "https://fi1.api.radio-browser.info",
        "https://at1.api.radio-browser.info",
        "http://de1.api.radio-browser.info",
        "http://fi1.api.radio-browser.info"
    };
    const auto fetchArray = [&](const QString &pathAndQuery) -> QJsonArray {
        for (const auto &mirror : mirrors) {
            if (cancelled.load(std::memory_order_acquire)) return {};
            QString err;
            const auto raw = httpGetBytes(QUrl(mirror + pathAndQuery), 256 * 1024, err, session);
            if (!err.isEmpty()) continue;
            const auto doc = QJsonDocument::fromJson(raw);
            if (doc.isArray()) return doc.array();
        }
        return {};
    };
    QStringList candidates;
    const auto addCandidate = [&](const QString &raw) {
        const auto fav = sanitizeRadioFavicon(raw);
        if (!fav.isEmpty() && !candidates.contains(fav)) candidates.append(fav);
    };
    const auto uuid = textValue(station["externalUuid"]).trimmed();
    if (!uuid.isEmpty()) {
        for (const auto &v : fetchArray("/json/stations/byuuid/" + QString::fromUtf8(QUrl::toPercentEncoding(uuid))))
            addCandidate(textValue(v.toObject()["favicon"]));
    }
    const auto streamUrl = radioStreamUrl(station).trimmed();
    if (!streamUrl.isEmpty()) {
        for (const auto &v : fetchArray("/json/stations/byurl/" + QString::fromUtf8(QUrl::toPercentEncoding(streamUrl))))
            addCandidate(textValue(v.toObject()["favicon"]));
    }
    const auto name = textValue(station["name"]).trimmed();
    if (!name.isEmpty()) {
        const auto hits = fetchArray(
            "/json/stations/search?name=" + QString::fromUtf8(QUrl::toPercentEncoding(name.left(140))) +
            "&limit=10&hidebroken=true&order=clickcount&reverse=true");
        const auto lowerName = name.toLower();
        for (const auto &v : hits) {
            const auto hit = v.toObject();
            const auto resolved = textValue(hit["url_resolved"]);
            const auto hitUrl = resolved.isEmpty() ? textValue(hit["url"]) : resolved;
            if (!streamUrl.isEmpty() && hitUrl == streamUrl) addCandidate(textValue(hit["favicon"]));
        }
        for (const auto &v : hits) {
            const auto hit = v.toObject();
            if (textValue(hit["name"]).toLower().contains(lowerName)) addCandidate(textValue(hit["favicon"]));
        }
        for (const auto &v : hits) addCandidate(textValue(v.toObject()["favicon"]));
    }
    const QUrl homepage(textValue(station["homepage"]).trimmed());
    if ((homepage.scheme() == "http" || homepage.scheme() == "https") && !homepage.host().isEmpty()) {
        QUrl root = homepage;
        root.setPath("/favicon.ico");
        root.setQuery(QString());
        root.setFragment({});
        addCandidate(root.toString());
    }
    for (const auto &fav : candidates) {
        if (cancelled.load(std::memory_order_acquire)) return {};
        if (!readRadioIconCache(artCache, fav).isEmpty()) return fav;
        QString iconErr;
        auto bytes = httpGetBytes(QUrl(fav), 512 * 1024, iconErr, session);
        if ((!iconErr.isEmpty() || bytes.isEmpty()) && fav.startsWith("https://")) {
            QUrl httpUrl(fav);
            httpUrl.setScheme("http");
            iconErr.clear();
            bytes = httpGetBytes(httpUrl, 512 * 1024, iconErr, session);
        }
        if (iconErr.isEmpty() && !bytes.isEmpty()) {
            const auto head = bytes.left(32).trimmed().toLower();
            if (head.startsWith("<!doctype") || head.startsWith("<html")) continue;
            writeRadioIconCache(artCache, fav, bytes);
            return fav;
        }
    }
    return {};
}

QByteArray formatRadioSearchPayload(const QByteArray &raw, int limit, QString &errorOut) {
    const auto result = QJsonDocument::fromJson(raw);
    if (!result.isArray()) {
        errorOut = "The radio directory returned an invalid response.";
        return {};
    }
    const auto rows = result.array();
    QJsonArray stations;
    for (int i = 0; i < qMin(limit, rows.size()); ++i) {
        const auto row = rows[i].toObject();
        const auto name = row["name"].toString().trimmed();
        const auto resolved = row["url_resolved"].toString();
        const QUrl stream(resolved.isEmpty() ? row["url"].toString() : resolved);
        if (name.isEmpty() || stream.host().isEmpty() || !stream.userInfo().isEmpty() ||
            (stream.scheme() != "http" && stream.scheme() != "https")) continue;
        stations.append(QJsonObject{{"externalUuid", row["stationuuid"]}, {"name", name},
            {"streamUrl", stream.toString()}, {"favicon", row["favicon"]},
            {"genre", row["tags"]}, {"country", row["countrycode"]}, {"codec", row["codec"]},
            {"bitrate", row["bitrate"]}});
    }
    errorOut.clear();
    return QJsonDocument(QJsonObject{{"stations", stations}, {"hasMore", rows.size() > limit}})
        .toJson(QJsonDocument::Compact);
}

struct StreamBytePipe {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<char> bytes;
    bool closed = false;
    static constexpr size_t maxBuffered = 256 * 1024;

    bool push(const char *data, size_t len, const std::atomic_bool &cancelled) {
        size_t offset = 0;
        while (offset < len && !cancelled.load(std::memory_order_acquire)) {
            std::unique_lock<std::mutex> lock(mutex);
            cv.wait_for(lock, std::chrono::milliseconds(40), [&] {
                return closed || cancelled.load(std::memory_order_acquire) || bytes.size() < maxBuffered;
            });
            if (closed || cancelled.load(std::memory_order_acquire)) return false;
            const size_t space = maxBuffered - bytes.size();
            const size_t take = qMin(space, len - offset);
            bytes.insert(bytes.end(), data + offset, data + offset + take);
            offset += take;
            cv.notify_all();
        }
        return !cancelled.load(std::memory_order_acquire);
    }

    void close() {
        std::lock_guard<std::mutex> lock(mutex);
        closed = true;
        cv.notify_all();
    }

    size_t pop(char *out, size_t wanted, const std::atomic_bool &cancelled) {
        size_t total = 0;
        while (total < wanted && !cancelled.load(std::memory_order_acquire)) {
            std::unique_lock<std::mutex> lock(mutex);
            cv.wait_for(lock, std::chrono::milliseconds(40), [&] {
                return closed || cancelled.load(std::memory_order_acquire) || !bytes.empty();
            });
            if (cancelled.load(std::memory_order_acquire)) break;
            if (bytes.empty()) {
                if (closed) break;
                continue;
            }
            const size_t take = qMin(wanted - total, bytes.size());
            std::copy_n(bytes.begin(), take, out + total);
            bytes.erase(bytes.begin(), bytes.begin() + ptrdiff_t(take));
            total += take;
            cv.notify_all();
            if (total > 0 && bytes.empty()) break;
        }
        return total;
    }
};

struct RadioStream {
    std::atomic_bool cancelled{false}, ready{false}, finished{false};
    QString url;
    bool started = false;
    ma_pcm_rb pcm{};
    ma_uint32 channels = 0, rate = 0;

    ~RadioStream() { if (ready.load()) ma_pcm_rb_uninit(&pcm); }

    bool initRingBuffer(ma_uint32 ch, ma_uint32 sr) {
        if (ready.load()) return true;
        if (ch < 1 || ch > 8 || sr < 8000 || sr > 192000) return false;
        channels = ch;
        rate = sr;
        if (ma_pcm_rb_init(ma_format_f32, channels, rate * 2, nullptr, nullptr, &pcm) != MA_SUCCESS) return false;
        ready.store(true, std::memory_order_release);
        return true;
    }

    void pushPcmFrames(const float *samples, ma_uint32 frameCount) {
        const auto *cursor = reinterpret_cast<const char *>(samples);
        ma_uint32 remaining = frameCount;
        while (remaining && !cancelled.load(std::memory_order_acquire)) {
            void *destination = nullptr;
            ma_uint32 frames = remaining;
            if (ma_pcm_rb_acquire_write(&pcm, &frames, &destination) != MA_SUCCESS) break;
            if (!frames) {
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
                continue;
            }
            const size_t byteCount = size_t(frames) * channels * sizeof(float);
            std::memcpy(destination, cursor, byteCount);
            ma_pcm_rb_commit_write(&pcm, frames);
            remaining -= frames;
            cursor += byteCount;
        }
    }

    void decodeFromPipe(StreamBytePipe &pipe) {
        struct ReaderCtx {
            StreamBytePipe *pipe;
            std::atomic_bool *cancelled;
        } ctx{&pipe, &cancelled};

        const auto readCb = [](ma_decoder *pDecoder, void *pBufferOut, size_t bytesToRead, size_t *pBytesRead) -> ma_result {
            auto *c = static_cast<ReaderCtx *>(pDecoder->pUserData);
            const size_t got = c->pipe->pop(static_cast<char *>(pBufferOut), bytesToRead, *c->cancelled);
            if (pBytesRead) *pBytesRead = got;
            return got > 0 ? MA_SUCCESS : MA_AT_END;
        };

        const auto seekCb = [](ma_decoder *, ma_int64, ma_seek_origin) -> ma_result {
            return MA_NOT_IMPLEMENTED;
        };

        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, 0);
        ma_decoder dec{};
        if (ma_decoder_init(readCb, seekCb, &ctx, &cfg, &dec) != MA_SUCCESS) return;
        if (initRingBuffer(dec.outputChannels, dec.outputSampleRate)) {
            std::vector<float> buf(2048 * dec.outputChannels);
            while (!cancelled.load(std::memory_order_acquire)) {
                ma_uint64 framesRead = 0;
                const ma_result res = ma_decoder_read_pcm_frames(&dec, buf.data(), 2048, &framesRead);
                if (framesRead > 0) pushPcmFrames(buf.data(), ma_uint32(framesRead));
                if (res != MA_SUCCESS || framesRead == 0) break;
            }
        }
        ma_decoder_uninit(&dec);
    }

#ifdef Q_OS_WIN
    void readMediaFoundation(const QString &streamUrl) {
        AudioCom<IMFSourceReader> reader;
        AudioCom<IMFMediaType> requested, actual;
        if (cancelled.load() ||
            FAILED(mf().createReader(reinterpret_cast<LPCWSTR>(streamUrl.utf16()), nullptr, &reader.value)) ||
            FAILED(mf().createMediaType(&requested.value)) ||
            FAILED(requested->SetGUID(kMfMtMajorType, kMfMediaTypeAudio)) ||
            FAILED(requested->SetGUID(kMfMtSubtype, kMfAudioFormatFloat)) ||
            FAILED(reader->SetCurrentMediaType(kMfFirstAudioStream, nullptr, requested.value)) ||
            FAILED(reader->GetCurrentMediaType(kMfFirstAudioStream, &actual.value))) return;
        UINT32 channelCount = 0, sampleRate = 0;
        if (FAILED(actual->GetUINT32(kMfMtAudioNumChannels, &channelCount)) ||
            FAILED(actual->GetUINT32(kMfMtAudioSampleRate, &sampleRate)) ||
            !initRingBuffer(channelCount, sampleRate)) return;
        while (!cancelled.load(std::memory_order_acquire)) {
            AudioCom<IMFSample> sample;
            DWORD flags = 0;
            if (FAILED(reader->ReadSample(kMfFirstAudioStream, 0, nullptr, &flags, nullptr, &sample.value)) ||
                (flags & kMfEndOfStream) || (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) break;
            if (!sample.value) continue;
            AudioCom<IMFMediaBuffer> buffer;
            if (FAILED(sample->ConvertToContiguousBuffer(&buffer.value))) continue;
            BYTE *bytes = nullptr;
            DWORD size = 0;
            if (FAILED(buffer->Lock(&bytes, nullptr, &size))) continue;
            pushPcmFrames(reinterpret_cast<const float *>(bytes), size / (sizeof(float) * channels));
            buffer->Unlock();
        }
    }

    void readWinHttpMiniaudio(const QString &streamUrl) {
        auto pipe = std::make_shared<StreamBytePipe>();
        std::thread downloader([this, pipe, streamUrl] {
            auto tryStream = [&](QUrl current) -> bool {
                WinHttpHandle session(WinHttpOpen(L"PiTunes-Native standalone", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
                if (!session) return false;
                WinHttpSetTimeouts(session, 5000, 6000, 8000, 12000);
                DWORD protocols = 0x00000800u | 0x00002000u;
                if (!WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols))) {
                    protocols = 0x00000800u;
                    WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
                }
                DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
                WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));
                for (int hop = 0; hop <= 5 && !cancelled.load(std::memory_order_acquire); ++hop) {
                    const bool secure = current.scheme() == "https";
                    if ((!secure && current.scheme() != "http") || current.host().isEmpty() || !current.userInfo().isEmpty())
                        return false;
                    const QString host = current.host();
                    const INTERNET_PORT port = INTERNET_PORT(current.port(secure ? 443 : 80));
                    QString resource = current.path(QUrl::FullyEncoded);
                    if (resource.isEmpty()) resource = "/";
                    if (current.hasQuery()) resource += "?" + current.query(QUrl::FullyEncoded);
                    WinHttpHandle conn(WinHttpConnect(session, reinterpret_cast<LPCWSTR>(host.utf16()), port, 0));
                    if (!conn) return false;
                    WinHttpHandle req(WinHttpOpenRequest(conn, L"GET", reinterpret_cast<LPCWSTR>(resource.utf16()),
                                                         nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                         secure ? WINHTTP_FLAG_SECURE : 0));
                    if (!req) return false;
                    const wchar_t *hdrs = L"Icy-MetaData: 0\r\nAccept: */*\r\n";
                    if (!WinHttpSendRequest(req, hdrs, DWORD(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                        !WinHttpReceiveResponse(req, nullptr)) return false;
                    DWORD status = 0, sz = sizeof(status);
                    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX))
                        return false;
                    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
                        DWORD locBytes = 0;
                        WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                                            nullptr, &locBytes, WINHTTP_NO_HEADER_INDEX);
                        if (locBytes == 0 || locBytes > 4096) return false;
                        std::vector<wchar_t> locBuf(locBytes / sizeof(wchar_t) + 1, L'\0');
                        if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                                                 locBuf.data(), &locBytes, WINHTTP_NO_HEADER_INDEX)) return false;
                        current = current.resolved(QUrl(QString::fromWCharArray(locBuf.data())));
                        continue;
                    }
                    if (status < 200 || status >= 300) return false;
                    char chunk[8192];
                    while (!cancelled.load(std::memory_order_acquire)) {
                        DWORD readBytes = 0;
                        if (!WinHttpReadData(req, chunk, sizeof(chunk), &readBytes) || readBytes == 0) break;
                        if (!pipe->push(chunk, readBytes, cancelled)) break;
                    }
                    return true;
                }
                return false;
            };
            if (!tryStream(QUrl(streamUrl)) && streamUrl.startsWith("https://", Qt::CaseInsensitive) && !cancelled.load()) {
                tryStream(QUrl("http://" + streamUrl.mid(8)));
            }
            pipe->close();
        });
        decodeFromPipe(*pipe);
        cancelled.store(true, std::memory_order_release);
        pipe->close();
        if (downloader.joinable()) downloader.join();
    }
#endif

#ifdef Q_OS_MACOS
    struct MacAudioStreamCtx {
        RadioStream *owner = nullptr;
        AudioFileStreamID parser = nullptr;
        AudioConverterRef converter = nullptr;
        AudioStreamBasicDescription inFormat{}, outFormat{};
        struct Packet {
            QByteArray data;
            AudioStreamPacketDescription desc{};
            bool hasDesc = false;
        };
        QQueue<Packet> queue;
        Packet currentPacket;
        bool failed = false;

        ~MacAudioStreamCtx() {
            if (converter) AudioConverterDispose(converter);
            if (parser) AudioFileStreamClose(parser);
        }

        static void onProperty(void *inClientData, AudioFileStreamID inStream,
                               AudioFileStreamPropertyID inPropertyID, AudioFileStreamPropertyFlags *) {
            auto *self = static_cast<MacAudioStreamCtx *>(inClientData);
            if (inPropertyID != kAudioFileStreamProperty_ReadyToProducePackets || self->converter || self->failed)
                return;
            UInt32 size = sizeof(self->inFormat);
            if (AudioFileStreamGetProperty(inStream, kAudioFileStreamProperty_DataFormat, &size, &self->inFormat) != noErr) {
                self->failed = true;
                return;
            }
            const UInt32 ch = self->inFormat.mChannelsPerFrame ? self->inFormat.mChannelsPerFrame : 2;
            const Float64 sr = self->inFormat.mSampleRate > 0 ? self->inFormat.mSampleRate : 44100.0;
            self->outFormat = {};
            self->outFormat.mSampleRate = sr;
            self->outFormat.mFormatID = kAudioFormatLinearPCM;
            self->outFormat.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
            self->outFormat.mFramesPerPacket = 1;
            self->outFormat.mChannelsPerFrame = ch;
            self->outFormat.mBitsPerChannel = 32;
            self->outFormat.mBytesPerFrame = 4 * ch;
            self->outFormat.mBytesPerPacket = 4 * ch;
            if (AudioConverterNew(&self->inFormat, &self->outFormat, &self->converter) != noErr ||
                !self->owner->initRingBuffer(ch, ma_uint32(sr))) {
                self->failed = true;
                return;
            }
            UInt32 cookieSize = 0;
            Boolean writable = false;
            if (AudioFileStreamGetPropertyInfo(inStream, kAudioFileStreamProperty_MagicCookieData, &cookieSize, &writable) == noErr &&
                cookieSize > 0 && cookieSize <= 65536) {
                QByteArray cookie(int(cookieSize), '\0');
                if (AudioFileStreamGetProperty(inStream, kAudioFileStreamProperty_MagicCookieData, &cookieSize, cookie.data()) == noErr) {
                    AudioConverterSetProperty(self->converter, kAudioConverterDecompressionMagicCookie, cookieSize, cookie.constData());
                }
            }
        }

        static OSStatus provideInput(AudioConverterRef, UInt32 *ioNumberDataPackets, AudioBufferList *ioData,
                                     AudioStreamPacketDescription **outDesc, void *inUserData) {
            auto *self = static_cast<MacAudioStreamCtx *>(inUserData);
            if (self->queue.isEmpty()) {
                *ioNumberDataPackets = 0;
                return -2222;
            }
            self->currentPacket = self->queue.dequeue();
            *ioNumberDataPackets = 1;
            ioData->mBuffers[0].mNumberChannels = self->inFormat.mChannelsPerFrame;
            ioData->mBuffers[0].mDataByteSize = UInt32(self->currentPacket.data.size());
            ioData->mBuffers[0].mData = self->currentPacket.data.data();
            if (outDesc) {
                *outDesc = self->currentPacket.hasDesc ? &self->currentPacket.desc : nullptr;
            }
            return noErr;
        }

        static void onPackets(void *inClientData, UInt32 inNumberBytes, UInt32 inNumberPackets,
                              const void *inInputData, AudioStreamPacketDescription *inPacketDescriptions) {
            auto *self = static_cast<MacAudioStreamCtx *>(inClientData);
            if (!self->converter || self->failed || self->owner->cancelled.load(std::memory_order_acquire)) return;
            const auto *raw = static_cast<const char *>(inInputData);
            if (inPacketDescriptions) {
                for (UInt32 i = 0; i < inNumberPackets; ++i) {
                    const auto &d = inPacketDescriptions[i];
                    if (d.mDataByteSize == 0 || d.mStartOffset < 0 ||
                        UInt64(d.mStartOffset) + d.mDataByteSize > inNumberBytes) continue;
                    Packet pkt;
                    pkt.data = QByteArray(raw + d.mStartOffset, int(d.mDataByteSize));
                    pkt.desc = {0, d.mVariableFramesInPacket, d.mDataByteSize};
                    pkt.hasDesc = true;
                    self->queue.enqueue(std::move(pkt));
                }
            } else if (inNumberBytes > 0 && self->inFormat.mBytesPerPacket > 0) {
                const UInt32 bpp = self->inFormat.mBytesPerPacket;
                for (UInt32 off = 0; off + bpp <= inNumberBytes; off += bpp) {
                    Packet pkt;
                    pkt.data = QByteArray(raw + off, int(bpp));
                    self->queue.enqueue(std::move(pkt));
                }
            }
            const UInt32 ch = self->outFormat.mChannelsPerFrame;
            std::vector<float> pcmOut(2048 * ch);
            while (!self->queue.isEmpty() && !self->owner->cancelled.load(std::memory_order_acquire)) {
                AudioBufferList abl{};
                abl.mNumberBuffers = 1;
                abl.mBuffers[0].mNumberChannels = ch;
                abl.mBuffers[0].mDataByteSize = UInt32(pcmOut.size() * sizeof(float));
                abl.mBuffers[0].mData = pcmOut.data();
                UInt32 frames = 2048;
                const OSStatus st = AudioConverterFillComplexBuffer(self->converter, provideInput, self, &frames, &abl, nullptr);
                if (frames > 0) self->owner->pushPcmFrames(pcmOut.data(), frames);
                if (st != noErr && st != -2222) break;
                if (st == -2222) break;
            }
        }
    };

    void readMacAudioToolbox(const QString &streamUrl) {
        MacAudioStreamCtx mac;
        mac.owner = this;
        if (AudioFileStreamOpen(&mac, MacAudioStreamCtx::onProperty, MacAudioStreamCtx::onPackets, 0, &mac.parser) != noErr)
            return;

        QNetworkAccessManager nam;
        QEventLoop loop;
        QNetworkReply *reply = nullptr;
        int redirects = 0;
        int icyMetaInt = 0;
        int bytesUntilMeta = 0;
        int metaRemaining = 0;
        int pendingLenByte = false;
        QByteArray icyScratch;

        bool streamEnded = false;
        auto pumpReply = [&] {
            if (!reply || cancelled.load(std::memory_order_acquire) || mac.failed) {
                if (cancelled.load(std::memory_order_acquire) || mac.failed) loop.quit();
                return;
            }
            if (ready.load(std::memory_order_acquire) && ma_pcm_rb_available_write(&pcm) < rate / 2) {
                return;
            }
            while (reply && reply->bytesAvailable() > 0 && !cancelled.load(std::memory_order_acquire) && !mac.failed) {
                if (ready.load(std::memory_order_acquire) && ma_pcm_rb_available_write(&pcm) < rate / 2) break;
                const QByteArray chunk = reply->read(8192);
                if (chunk.isEmpty()) break;
                if (icyMetaInt <= 0) {
                    if (AudioFileStreamParseBytes(mac.parser, UInt32(chunk.size()), chunk.constData(), 0) != noErr) {
                        mac.failed = true;
                        loop.quit();
                        return;
                    }
                } else {
                    icyScratch.clear();
                    for (int i = 0; i < chunk.size();) {
                        if (pendingLenByte) {
                            metaRemaining = int(static_cast<unsigned char>(chunk[i++])) * 16;
                            pendingLenByte = false;
                            if (metaRemaining == 0) bytesUntilMeta = icyMetaInt;
                        } else if (metaRemaining > 0) {
                            const int skip = qMin(metaRemaining, chunk.size() - i);
                            i += skip;
                            metaRemaining -= skip;
                            if (metaRemaining == 0) bytesUntilMeta = icyMetaInt;
                        } else {
                            const int take = qMin(bytesUntilMeta, chunk.size() - i);
                            icyScratch.append(chunk.constData() + i, take);
                            i += take;
                            bytesUntilMeta -= take;
                            if (bytesUntilMeta == 0) pendingLenByte = true;
                        }
                    }
                    if (!icyScratch.isEmpty() &&
                        AudioFileStreamParseBytes(mac.parser, UInt32(icyScratch.size()), icyScratch.constData(), 0) != noErr) {
                        mac.failed = true;
                        loop.quit();
                        return;
                    }
                }
            }
            if (streamEnded && (!reply || reply->bytesAvailable() == 0)) {
                loop.quit();
            }
        };

        std::function<void(const QUrl &)> startRequest = [&](const QUrl &target) {
            streamEnded = false;
            QNetworkRequest req(target);
            req.setRawHeader("User-Agent", "PiTunes-Native standalone");
            req.setRawHeader("Icy-MetaData", "0");
            req.setRawHeader("Accept", "*/*");
            req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
            reply = nam.get(req);
            reply->setReadBufferSize(64 * 1024);

            QObject::connect(reply, &QNetworkReply::metaDataChanged, &loop, [&] {
                if (!reply) return;
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                if ((status == 301 || status == 302 || status == 303 || status == 307 || status == 308) && redirects < 5) {
                    const QUrl next = reply->url().resolved(reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl());
                    if ((next.scheme() == "http" || next.scheme() == "https") && !next.host().isEmpty() && next.userInfo().isEmpty()) {
                        ++redirects;
                        auto *old = reply;
                        reply = nullptr;
                        old->abort();
                        old->deleteLater();
                        startRequest(next);
                        return;
                    }
                }
                icyMetaInt = reply->rawHeader("icy-metaint").trimmed().toInt();
                bytesUntilMeta = icyMetaInt;
            });

            QObject::connect(reply, &QNetworkReply::readyRead, &loop, pumpReply);
            QObject::connect(reply, &QNetworkReply::finished, &loop, [&] {
                if (!reply) return;
                streamEnded = true;
                pumpReply();
            });
        };

        QTimer pumpTimer;
        pumpTimer.setInterval(25);
        QObject::connect(&pumpTimer, &QTimer::timeout, &loop, pumpReply);
        pumpTimer.start();

        startRequest(QUrl(streamUrl));
        loop.exec();
        if (reply) {
            reply->abort();
            delete reply;
            reply = nullptr;
        }
    }
#endif

#ifndef Q_OS_WIN
    void readQtNetworkMiniaudio(const QString &streamUrl) {
        auto pipe = std::make_shared<StreamBytePipe>();
        std::thread downloader([this, pipe, streamUrl] {
            QNetworkAccessManager nam;
            QEventLoop loop;
            QNetworkReply *reply = nullptr;
            int redirects = 0;

            std::function<void(const QUrl &)> startReq = [&](const QUrl &target) {
                QNetworkRequest req(target);
                req.setRawHeader("User-Agent", "PiTunes-Native standalone");
                req.setRawHeader("Icy-MetaData", "0");
                req.setRawHeader("Accept", "*/*");
                req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
                reply = nam.get(req);
                reply->setReadBufferSize(64 * 1024);
                QObject::connect(reply, &QNetworkReply::metaDataChanged, &loop, [&] {
                    if (!reply) return;
                    const int st = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    if ((st == 301 || st == 302 || st == 303 || st == 307 || st == 308) && redirects < 5) {
                        const QUrl next = reply->url().resolved(reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl());
                        if ((next.scheme() == "http" || next.scheme() == "https") && !next.host().isEmpty() && next.userInfo().isEmpty()) {
                            ++redirects;
                            auto *old = reply;
                            reply = nullptr;
                            old->abort();
                            old->deleteLater();
                            startReq(next);
                        }
                    }
                });
                QObject::connect(reply, &QNetworkReply::finished, &loop, [&] {
                    if (reply) loop.quit();
                });
            };

            QTimer pump;
            pump.setInterval(20);
            QObject::connect(&pump, &QTimer::timeout, &loop, [&] {
                if (cancelled.load(std::memory_order_acquire)) {
                    loop.quit();
                    return;
                }
                while (reply && reply->bytesAvailable() > 0 && !cancelled.load(std::memory_order_acquire)) {
                    const QByteArray chunk = reply->read(8192);
                    if (chunk.isEmpty()) break;
                    if (!pipe->push(chunk.constData(), size_t(chunk.size()), cancelled)) {
                        loop.quit();
                        return;
                    }
                }
            });
            pump.start();
            startReq(QUrl(streamUrl));
            loop.exec();
            if (reply) {
                while (reply->bytesAvailable() > 0 && !cancelled.load(std::memory_order_acquire)) {
                    const QByteArray chunk = reply->read(8192);
                    if (chunk.isEmpty() || !pipe->push(chunk.constData(), size_t(chunk.size()), cancelled)) break;
                }
                reply->abort();
                delete reply;
            }
            pipe->close();
        });
        decodeFromPipe(*pipe);
        cancelled.store(true, std::memory_order_release);
        pipe->close();
        if (downloader.joinable()) downloader.join();
    }
#endif

    void decode(const QString &streamUrl) {
#ifdef Q_OS_WIN
        const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE) {
            if (mf().loaded && SUCCEEDED(mf().startup(kMfVersion, 0))) {
                readMediaFoundation(streamUrl);
                if (!ready.load(std::memory_order_acquire) && !cancelled.load(std::memory_order_acquire) &&
                    streamUrl.startsWith("https://", Qt::CaseInsensitive)) {
                    readMediaFoundation("http://" + streamUrl.mid(8));
                }
                mf().shutdown();
            }
            if (SUCCEEDED(apartment)) CoUninitialize();
        }
        if (!ready.load(std::memory_order_acquire) && !cancelled.load(std::memory_order_acquire)) {
            readWinHttpMiniaudio(streamUrl);
        }
#elif defined(Q_OS_MACOS)
        readMacAudioToolbox(streamUrl);
        if (!ready.load(std::memory_order_acquire) && !cancelled.load(std::memory_order_acquire)) {
            readQtNetworkMiniaudio(streamUrl);
        }
#else
        readQtNetworkMiniaudio(streamUrl);
#endif
        finished.store(true, std::memory_order_release);
    }
};
}

struct Backend::Data {
    ma_context context{};
    ma_decoder decoder{};
    ma_device device{};
    bool haveContext = false, haveDecoder = false, haveDevice = false;
    ma_uint32 sampleRate = 0, channels = 0;
    std::shared_ptr<RadioStream> radio;
    std::weak_ptr<RadioStream> radioWorker;
#ifdef Q_OS_MACOS
    ExtAudioFileRef appleDecoder = nullptr;
    std::unique_ptr<MacTrackPlayer> navTrack;
    std::unique_ptr<MacTrackPlayer> preparedTrack;
    QUrl navStreamUrl;
    QUrl preparedStreamUrl;
    QString preparedFile;
    QElapsedTimer navStartup;
    bool navStarted = false;
#endif
#ifdef Q_OS_WIN
    bool mfStarted = false;
    IMFSourceReader *mfReader = nullptr;
    std::vector<float> mfBuffer;
    size_t mfOffset = 0;
#endif
    bool playing = false, paused = false, loadingTrack = false, silent = false;
    int position = -1, volume = 100;
    bool shuffle = false;
    double seconds = 0;
    QString repeatMode = "off";
    QString output, mixer = "software", outputMode = "shared";
    QString problem;
    QString radioError;
    QString scanError;
    QStringList queue;
    QStringList albumSequence;
    int albumPosition = -1;
    QJsonObject track;
    std::shared_ptr<EqualizerProcessor> eq = std::make_shared<EqualizerProcessor>();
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
#elif defined(Q_OS_MACOS)
            const ma_backend backends[]{ma_backend_coreaudio};
            haveContext = ma_context_init(backends, 1, nullptr, &context) == MA_SUCCESS;
#else
            haveContext = ma_context_init(nullptr, 0, nullptr, &context) == MA_SUCCESS;
#endif
        }
        return haveContext;
    }

    static void render(ma_device *device, void *output, const void *, ma_uint32 count) {
        auto *data = static_cast<Data *>(device->pUserData);
        auto *out = static_cast<float *>(output);
        if (data->radio) {
            auto &stream = *data->radio;
            ma_uint32 written = 0;
            while (written < count) {
                ma_uint32 available = count - written;
                void *samples = nullptr;
                if (ma_pcm_rb_acquire_read(&stream.pcm, &available, &samples) != MA_SUCCESS || !available) break;
                std::memcpy(out + written * stream.channels, samples, available * stream.channels * sizeof(float));
                ma_pcm_rb_commit_read(&stream.pcm, available);
                written += available;
            }
            std::memset(out + written * stream.channels, 0, (count - written) * stream.channels * sizeof(float));
            if (data->eq && stream.channels > 0 && stream.rate > 0) {
                data->eq->processInterleaved(out, int(count), int(stream.channels), int(stream.rate));
            }
            data->frames.fetch_add(written, std::memory_order_relaxed);
            if (written < count && stream.finished.load(std::memory_order_acquire))
                data->eof.store(true, std::memory_order_release);
            return;
        }
#ifdef Q_OS_WIN
        if (data->mfReader) {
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
            if (data->eq && ch > 0 && data->sampleRate > 0) {
                data->eq->processInterleaved(out, int(count), int(ch), int(data->sampleRate));
            }
            data->frames.fetch_add(written, std::memory_order_relaxed);
            return;
        }
#endif
#ifdef Q_OS_MACOS
        if (data->appleDecoder) {
            const UInt32 bytesPerFrame = data->channels * sizeof(float);
            AudioBufferList buffers{1, {{data->channels, count * bytesPerFrame, output}}};
            UInt32 frames = count;
            if (ExtAudioFileRead(data->appleDecoder, &frames, &buffers) != noErr) frames = 0;
            if (frames < count) {
                std::memset(static_cast<char *>(output) + frames * bytesPerFrame, 0, (count - frames) * bytesPerFrame);
                data->eof.store(true, std::memory_order_release);
            }
            if (data->eq && data->channels > 0 && data->sampleRate > 0) {
                data->eq->processInterleaved(out, int(count), int(data->channels), int(data->sampleRate));
            }
            data->frames.fetch_add(frames, std::memory_order_relaxed);
            return;
        }
#endif
        ma_uint64 read = 0;
        const auto result = ma_decoder_read_pcm_frames(&data->decoder, output, count, &read);
        if (read < count && data->channels > 0) {
            std::memset(out + read * data->channels, 0, (count - read) * data->channels * sizeof(float));
        }
        if (data->eq && data->channels > 0 && data->sampleRate > 0) {
            data->eq->processInterleaved(out, int(count), int(data->channels), int(data->sampleRate));
        }
        data->frames.fetch_add(read, std::memory_order_relaxed);
        if (result != MA_SUCCESS || read < count) data->eof.store(true, std::memory_order_release);
    }
};

Backend::Backend(QString initialFolder, QObject *parent, QString indexPath, bool silentOutput)
    : QObject(parent), m_data(std::make_unique<Data>()) {
    g_backendShuttingDown.store(false, std::memory_order_release);
    m_data->silent = silentOutput;
    QSettings preferences;
    if (!silentOutput) {
        m_data->output = preferences.value("windows/audioOutput").toString();
        m_eqSettings = EqualizerSettings::loadFromPreferences();
        m_data->volume = qBound(0, preferences.value("native/volume", 100).toInt(), 100);
#ifdef Q_OS_WIN
        const auto mixer = preferences.value("windows/mixer", "software").toString();
        if (mixer == "hardware" || mixer == "none") m_data->mixer = mixer;
        if (preferences.value("windows/outputMode").toString() == "exclusive") m_data->outputMode = "exclusive";
#endif
    }
    if (m_data->eq) m_data->eq->applySettings(m_eqSettings);
    m_folder = initialFolder.isEmpty()
        ? preferences.value("windows/musicDirectory", QStandardPaths::writableLocation(QStandardPaths::MusicLocation)).toString()
        : QDir(initialFolder).absolutePath();
    // Auto-heal legacy mount paths so startup never touches stale kernel mounts.
    if (initialFolder.isEmpty() && (m_folder.contains("/cloud-sources/") || m_folder.contains("\\cloud-sources\\"))) {
        m_folder = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
        if (!silentOutput) preferences.setValue("windows/musicDirectory", m_folder);
    }
    if (indexPath.isEmpty()) {
        const auto storage = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        QDir().mkpath(storage);
        m_index = QDir(storage).filePath("library.sqlite3");
#ifdef Q_OS_WIN
        const auto localAppData = qEnvironmentVariable("LOCALAPPDATA");
        m_artCache = localAppData.isEmpty()
            ? QDir(storage).filePath("art-cache")
            : QDir(localAppData).filePath("PiTunes/art-cache");
#else
        const auto cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        if (!cache.isEmpty()) m_artCache = QDir(cache).filePath("art-cache");
#endif
    } else {
        m_index = std::move(indexPath);
        m_artCache = QFileInfo(m_index).dir().filePath("art-cache");
    }
    const auto caps = systemCapabilities();
    m_artDisplayEdge = recommendedArtworkTierPx(caps);
    m_artMicroEdge = recommendedMicroThumbnailPx(caps);
    m_artWarmCancel = std::make_shared<std::atomic<bool>>(false);
    m_artWarmer.setMaxThreadCount(1);
    {
        Database db(m_index);
        if (db.connection.isOpen()) schema(db.connection);
    }
    m_cloudSources = std::make_unique<CloudSources>(QFileInfo(m_index).dir().absolutePath());
    loadNavidromeConfig();
#ifdef Q_OS_MACOS
    m_prepareExpiry.setSingleShot(true);
    m_prepareExpiry.setInterval(12000);
    connect(&m_prepareExpiry, &QTimer::timeout, this, &Backend::clearPreparedTrack);
#endif
    m_finishPlayback.setInterval(100);
    connect(&m_finishPlayback, &QTimer::timeout, this, [this] {
#ifdef Q_OS_MACOS
        auto &d = *m_data;
        if (d.navTrack) {
            const auto state = d.navTrack->state();
            if (state.elapsed > 0.) d.navStarted = true;
            if (state.failed && !d.navStarted) {
                const auto url = d.navStreamUrl;
                const auto extension = d.track["codec"].toString().toLower();
                d.navTrack.reset();
                m_finishPlayback.stop();
                downloadNavidromeTrack(url, extension, d.seconds, d.paused);
            } else if (state.failed || (!d.navStarted && d.navStartup.elapsed() >= 15000)) {
                stop();
                d.problem = "Could not play the Navidrome audio stream.";
            } else if (state.ended && d.playing) {
                advanceTrack(false);
            }
            return;
        }
#endif
        if (m_data->radio && !m_data->haveDevice) {
            auto &stream = *m_data->radio;
            if (!stream.started && m_data->radioWorker.expired()) {
                stream.started = true;
                const auto worker = m_data->radio;
                m_data->radioWorker = worker;
                QtConcurrent::run([worker] { worker->decode(worker->url); });
            }
            if (stream.ready.load(std::memory_order_acquire) &&
                (ma_pcm_rb_available_read(&stream.pcm) >= stream.rate / 12 || stream.finished.load())) {
                m_data->channels = stream.channels;
                m_data->sampleRate = stream.rate;
                startOutput(0);
                if (!m_data->problem.isEmpty()) {
                    m_data->radioError = m_data->problem;
                    m_data->track = {};
                }
                return;
            }
            if (stream.finished.load() || m_radioConnectTime.elapsed() >= 15000) {
                stop();
                m_data->track = {};
                m_data->radioError = "The radio stream could not be opened or decoded.";
            }
            return;
        }
        if (!m_data->playing || !m_data->eof.load(std::memory_order_acquire)) return;
        if (m_data->radio) { stop(); return; }
        advanceTrack(false);
    });
    QTimer::singleShot(0, this, &Backend::scan);
    QTimer::singleShot(0, this, &Backend::warmArtCache);
    if (!m_navUrl.isEmpty() && !m_navUser.isEmpty() && !m_navPass.isEmpty()) {
        QTimer::singleShot(250, this, &Backend::startNavidromeSync);
    }
}

Backend::~Backend() {
    g_backendShuttingDown.store(true, std::memory_order_release);
    if (m_artWarmCancel) m_artWarmCancel->store(true, std::memory_order_release);
    if (m_radioEnrichCancel) m_radioEnrichCancel->store(true, std::memory_order_release);
    if (m_navSync) m_navSync->cancelled.store(true);
    m_artWarmer.clear();
    QThreadPool::globalInstance()->clear();
    stop();
    m_artWarmer.waitForDone(1500);
    QThreadPool::globalInstance()->waitForDone(1500);
    m_cloudSources.reset();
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
        warmArtCache();
    });
    const QString index = m_index, folder = m_folder;
    watcher->setFuture(QtConcurrent::run([index, folder] { return scanLibrary(index, folder); }));
}

void Backend::warmArtCache() {
    if (m_artCache.isEmpty() || !m_artWarmCancel) return;
    const QString index = m_index;
    const QString cacheDir = m_artCache;
    const int displayEdge = m_artDisplayEdge;
    const int microEdge = m_artMicroEdge;
    const QString navUrl = m_navUrl, navUser = m_navUser, navPass = m_navPass;
    CloudSources *cloudPtr = m_cloudSources.get();
    m_artWarmCancel->store(true, std::memory_order_release);
    const auto cancel = std::make_shared<std::atomic<bool>>(false);
    m_artWarmCancel = cancel;
    m_artWarmer.clear();
    (void)QtConcurrent::run(&m_artWarmer, [index, cacheDir, displayEdge, microEdge, navUrl, navUser, navPass, cloudPtr, cancel] {
        const int warmEdge = displayEdge >= 600 ? displayEdge : microEdge;
        struct AlbumArtSource { int id; QString trackPath; QString folderArt; };
        QVector<AlbumArtSource> pending;
        {
            Database db(index);
            if (!db.connection.isOpen()) return;
            QSqlQuery q(db.connection);
            if (!q.exec("SELECT a.id, COALESCE((SELECT t.file FROM tracks t WHERE t.album_id=a.id ORDER BY t.track,t.title LIMIT 1), ''), "
                        "a.art FROM albums a ORDER BY a.year DESC, a.title COLLATE NOCASE"))
                return;
            while (q.next()) {
                const int id = q.value(0).toInt();
                const auto art = q.value(2).toString();
                if (art.startsWith("navidrome:") && navUrl.isEmpty()) continue;
                if (art.startsWith("cloud:") && !cloudPtr) continue;
                pending.append({id, q.value(1).toString(), art});
            }
        }
        if (!QDir().mkpath(cacheDir)) return;
        QStorageInfo storage(cacheDir);
        QNetworkAccessManager session;
        for (const auto &item : pending) {
            if (cancel->load(std::memory_order_acquire)) break;
            const bool isNav = item.folderArt.startsWith("navidrome:");
            const bool isCloud = item.folderArt.startsWith("cloud:");
            const auto key = isNav ? navidromeArtCacheKey(navUrl, navUser, item.folderArt.mid(10))
                             : isCloud ? cloudArtCacheKey(item.folderArt)
                                       : localArtCacheKey(item.trackPath, item.folderArt);
            if (QFileInfo(coverCachePath(cacheDir, warmEdge, key)).size() > 0) continue;
            storage.refresh();
            if (storage.isValid() && storage.bytesAvailable() >= 0 && storage.bytesAvailable() < 256LL * 1024 * 1024) break;
            if (isNav) {
                ensureNavidromeArtCached(cacheDir, item.folderArt.mid(10), navUrl, navUser, navPass, warmEdge,
                                         displayEdge, microEdge, false, &session);
            } else if (isCloud) {
                ensureCloudArtCached(cacheDir, item.folderArt, cloudPtr, warmEdge, displayEdge, microEdge, false, &session);
            } else if (!item.trackPath.startsWith("cloud:")) {
                ensureArtCached(cacheDir, item.id, item.trackPath, item.folderArt, warmEdge, displayEdge, microEdge);
            }
        }
    });
}

void Backend::loadNavidromeConfig() {
    Database db(m_index);
    if (!db.connection.isOpen()) return;
    QSqlQuery q(db.connection);
    if (!q.exec("SELECT key, value FROM navidrome_config")) return;
    while (q.next()) {
        const auto k = q.value(0).toString();
        const auto v = q.value(1).toString();
        if (k == "url") m_navUrl = v;
        else if (k == "username") m_navUser = v;
        else if (k == "password") m_navPass = v;
        else if (k == "source_mode") m_navSourceMode = normalizeSourceMode(v);
    }
}

void Backend::saveNavidromeConfig() {
    Database db(m_index);
    if (!db.connection.isOpen() || !schema(db.connection)) return;
    QSqlQuery q(db.connection);
    q.prepare("INSERT OR REPLACE INTO navidrome_config(key, value) VALUES(?, ?)");
    const QVector<QPair<QString, QString>> entries{
        {"url", m_navUrl}, {"username", m_navUser}, {"password", m_navPass}, {"source_mode", m_navSourceMode}
    };
    for (const auto &entry : entries) {
        q.bindValue(0, entry.first);
        q.bindValue(1, entry.second);
        q.exec();
    }
}

QJsonObject Backend::navidromeStatus() const {
    int albumCount = 0, trackCount = 0;
    {
        Database db(m_index);
        if (db.connection.isOpen()) {
            QSqlQuery q(db.connection);
            if (q.exec("SELECT COUNT(*) FROM albums WHERE folder LIKE 'navidrome:%'") && q.next())
                albumCount = q.value(0).toInt();
            if (q.exec("SELECT COUNT(*) FROM tracks WHERE file LIKE 'navidrome:%'") && q.next())
                trackCount = q.value(0).toInt();
        }
    }
    const bool configured = !m_navUrl.isEmpty() && !m_navUser.isEmpty() && !m_navPass.isEmpty();
    return {
        {"ok", true},
        {"configured", configured},
        {"connected", configured && (m_navConnected || albumCount > 0)},
        {"syncing", m_navSyncing},
        {"url", m_navUrl},
        {"username", m_navUser},
        {"hasPassword", !m_navPass.isEmpty()},
        {"sourceMode", m_navSourceMode},
        {"albumCount", albumCount},
        {"trackCount", trackCount},
        {"albumsToFetch", m_navSync ? m_navSync->albumsToFetch.load() : -1},
        {"albumsFetched", m_navSync ? m_navSync->albumsFetched.load() : 0},
        {"lastSync", m_navLastSync},
        {"serverVersion", m_navServerVersion},
        {"error", m_navError}
    };
}

void Backend::startNavidromeSync() {
    if (m_navSyncing || m_navUrl.isEmpty() || m_navUser.isEmpty() || m_navPass.isEmpty()) return;
    m_navSyncing = true;
    m_navError.clear();
    auto sync = std::make_shared<NavidromeSyncState>();
    m_navSync = sync;
    const auto index = m_index;
    const auto url = m_navUrl, user = m_navUser, pass = m_navPass;
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, sync] {
        const auto err = watcher->result();
        watcher->deleteLater();
        if (sync != m_navSync || sync->cancelled.load()) return;
        m_navSyncing = false;
        if (err.isEmpty()) {
            m_navConnected = true;
            m_navLastSync = QDateTime::currentSecsSinceEpoch();
            m_navError.clear();
            emit libraryChanged();
            warmArtCache();
            enrichRadioFavicons();
        } else {
            m_navError = err;
        }
    });
    watcher->setFuture(QtConcurrent::run([index, url, user, pass, sync] {
        return syncNavidromeLibrary(index, url, user, pass, *sync);
    }));
}

void Backend::enrichRadioFavicons() {
    if (m_enrichingRadio || m_index.isEmpty()) return;
    struct PendingStation { QString id; QJsonObject info; };
    QVector<PendingStation> pending;
    {
        Database db(m_index);
        QSqlQuery q(db.connection);
        if (!q.exec("SELECT id, info FROM radio_stations ORDER BY rowid")) return;
        while (q.next()) {
            const auto id = q.value(0).toString();
            if (m_attemptedRadioFavicons.contains(id)) continue;
            const auto info = QJsonDocument::fromJson(q.value(1).toByteArray()).object();
            if (!sanitizeRadioFavicon(textValue(info["favicon"])).isEmpty() ||
                !sanitizeRadioFavicon(textValue(info["artUrl"])).isEmpty()) continue;
            pending.append({id, info});
        }
    }
    if (pending.isEmpty()) return;
    for (const auto &item : pending) m_attemptedRadioFavicons.insert(item.id);
    m_enrichingRadio = true;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    m_radioEnrichCancel = cancel;
    const auto index = m_index;
    const auto artCache = m_artCache;
    auto *watcher = new QFutureWatcher<int>(this);
    connect(watcher, &QFutureWatcher<int>::finished, this, [this, watcher, cancel] {
        const int updated = watcher->result();
        watcher->deleteLater();
        m_enrichingRadio = false;
        if (!cancel->load(std::memory_order_acquire) && updated > 0) emit radioUpdated();
    });
    watcher->setFuture(QtConcurrent::run([pending = std::move(pending), index, artCache, cancel]() -> int {
#ifndef Q_OS_WIN
        QNetworkAccessManager session;
        QNetworkAccessManager *sessionPtr = &session;
#else
        QNetworkAccessManager *sessionPtr = nullptr;
#endif
        int updated = 0;
        Database db(index);
        QSqlQuery updateQ(db.connection);
        updateQ.prepare("UPDATE radio_stations SET info=? WHERE id=?");
        for (const auto &item : pending) {
            if (cancel->load(std::memory_order_acquire)) break;
            const auto fav = lookupRadioFavicon(item.info, artCache, sessionPtr, *cancel);
            if (fav.isEmpty()) continue;
            auto next = item.info;
            next["favicon"] = fav;
            next["artUrl"] = fav;
            updateQ.bindValue(0, QJsonDocument(next).toJson(QJsonDocument::Compact));
            updateQ.bindValue(1, item.id);
            if (updateQ.exec()) ++updated;
        }
        return updated;
    }));
}

void Backend::dispatch(const QUrl &url, bool mutation, const QByteArray &body, ApiClient::BytesCallback callback) {
    if (!mutation && url.path() == "/api/sources/remote-contents" && m_cloudSources) {
        const auto query = QUrlQuery(url);
        const auto sid = query.queryItemValue("id");
        const auto rpath = query.queryItemValue("path");
        auto *cs = m_cloudSources.get();
        auto *watcher = new QFutureWatcher<QJsonObject>(this);
        connect(watcher, &QFutureWatcher<QJsonObject>::finished, this, [watcher, callback] {
            const auto out = watcher->result();
            watcher->deleteLater();
            callback(QJsonDocument(out).toJson(QJsonDocument::Compact), out["error"].toString());
        });
        watcher->setFuture(QtConcurrent::run([cs, sid, rpath] {
            return cs->listRemoteContents(sid, rpath);
        }));
        return;
    }
    if (mutation && url.path() == "/api/sources/nas" && m_cloudSources) {
        const auto obj = QJsonDocument::fromJson(body).object();
        auto *cs = m_cloudSources.get();
        auto *watcher = new QFutureWatcher<QJsonObject>(this);
        connect(watcher, &QFutureWatcher<QJsonObject>::finished, this, [watcher, callback] {
            const auto out = watcher->result();
            watcher->deleteLater();
            callback(QJsonDocument(out).toJson(QJsonDocument::Compact), out["error"].toString());
        });
        watcher->setFuture(QtConcurrent::run([cs, obj] {
            return cs->connectSmbNas(obj);
        }));
        return;
    }
    if (mutation && url.path() == "/api/navidrome/connect") {
        const auto obj = QJsonDocument::fromJson(body).object();
        const QString cleanUrl = normalizeNavidromeUrl(obj["url"].toString());
        const QString cleanUser = obj["username"].toString().trimmed();
        const QString rawPass = obj["password"].toString();
        const QString effectivePass = !rawPass.isEmpty()
            ? rawPass
            : (cleanUrl == m_navUrl && cleanUser == m_navUser ? m_navPass : QString());
        const QString requestedMode = obj.contains("sourceMode")
            ? normalizeSourceMode(obj["sourceMode"].toString()) : m_navSourceMode;
        if (cleanUrl.isEmpty()) {
            callback(QJsonDocument(error("Navidrome URL must start with http:// or https:// and include a host.")).toJson(QJsonDocument::Compact), {});
            return;
        }
        if (cleanUser.isEmpty() || effectivePass.isEmpty()) {
            callback(QJsonDocument(error("Username and password are required.")).toJson(QJsonDocument::Compact), {});
            return;
        }
        struct PingResult { QString error; QString version; };
        auto *watcher = new QFutureWatcher<PingResult>(this);
        QPointer<Backend> guard(this);
        connect(watcher, &QFutureWatcher<PingResult>::finished, this,
                [this, guard, watcher, cleanUrl, cleanUser, effectivePass, requestedMode, callback = std::move(callback)] {
            const auto res = watcher->result();
            watcher->deleteLater();
            if (!guard) return;
            if (!res.error.isEmpty()) {
                m_navError = res.error;
                callback(QJsonDocument(error(res.error)).toJson(QJsonDocument::Compact), {});
                return;
            }
#ifdef Q_OS_MACOS
            clearPreparedTrack();
#endif
            m_navUrl = cleanUrl;
            m_navUser = cleanUser;
            m_navPass = effectivePass;
            m_navSourceMode = requestedMode;
            m_navConnected = true;
            m_navServerVersion = res.version;
            m_navError.clear();
            saveNavidromeConfig();
            startNavidromeSync();
            auto st = navidromeStatus();
            st["message"] = "Connected to Navidrome. Syncing library…";
            callback(QJsonDocument(st).toJson(QJsonDocument::Compact), {});
        });
        watcher->setFuture(QtConcurrent::run([cleanUrl, cleanUser, effectivePass]() -> PingResult {
            QString err;
            const auto sub = subsonicJson(cleanUrl, cleanUser, effectivePass, "ping", {}, err);
            if (!err.isEmpty()) return {err, {}};
            const auto ver = sub.value("serverVersion").toString().isEmpty()
                ? sub.value("version").toString() : sub.value("serverVersion").toString();
            return {{}, ver};
        }));
        return;
    }
    const bool searchRadio = url.path() == "/api/library/radio/search";
    if (!mutation && (searchRadio || url.path() == "/api/library/radio/icon")) {
        const QUrlQuery args(url);
        QUrl target(args.queryItemValue("url", QUrl::FullyDecoded));
        const int limit = qBound(1, args.queryItemValue("limit").toInt(), 80);
        QUrlQuery search;
        const QStringList mirrors{
            "https://de1.api.radio-browser.info/json/stations/search",
            "https://fi1.api.radio-browser.info/json/stations/search",
            "https://at1.api.radio-browser.info/json/stations/search",
            "http://de1.api.radio-browser.info/json/stations/search",
            "http://fi1.api.radio-browser.info/json/stations/search"
        };
        if (searchRadio) {
            search.addQueryItem("name", args.queryItemValue("q", QUrl::FullyDecoded).left(140));
            search.addQueryItem("limit", QString::number(limit + 1));
            search.addQueryItem("offset", QString::number(qBound(0, args.queryItemValue("offset").toInt(), 2000)));
            search.addQueryItem("hidebroken", "true");
            search.addQueryItem("order", "clickcount");
            search.addQueryItem("reverse", "true");
            target = QUrl(mirrors.first());
            target.setQuery(search);
        }
        if ((target.scheme() != "https" && target.scheme() != "http") || target.host().isEmpty() ||
            !target.userInfo().isEmpty()) {
            callback({}, "Invalid station artwork URL.");
            return;
        }
        const auto artCache = m_artCache;
        const auto targetStr = target.toString();
        if (!searchRadio) {
            const auto cached = readRadioIconCache(artCache, targetStr);
            if (!cached.isEmpty()) {
                callback(cached, {});
                return;
            }
        }
        constexpr int maxBytes = 512 * 1024;
#ifdef Q_OS_WIN
        const bool loopback = target.host() == "127.0.0.1" || target.host().compare("localhost", Qt::CaseInsensitive) == 0;
        if (searchRadio || !loopback) {
            struct RadioFetchResult { QByteArray payload; QString error; };
            auto *watcher = new QFutureWatcher<RadioFetchResult>(this);
            connect(watcher, &QFutureWatcher<RadioFetchResult>::finished, this,
                    [watcher, callback = std::move(callback)] {
                const auto res = watcher->result();
                watcher->deleteLater();
                callback(res.payload, res.error);
            });
            watcher->setFuture(QtConcurrent::run([searchRadio, mirrors, search, target, targetStr, artCache, limit, maxBytes]() -> RadioFetchResult {
                if (!searchRadio) {
                    QString err;
                    auto bytes = winHttpGet(target, maxBytes, false, err);
                    if (!err.isEmpty() && target.scheme() == "https") {
                        QUrl httpFallback = target;
                        httpFallback.setScheme("http");
                        bytes = winHttpGet(httpFallback, maxBytes, false, err);
                    }
                    if (!err.isEmpty() || bytes.isEmpty()) return {{}, "Station logo unavailable."};
                    writeRadioIconCache(artCache, targetStr, bytes);
                    return {bytes, {}};
                }
                for (const auto &mirror : mirrors) {
                    QUrl candidate(mirror);
                    candidate.setQuery(search);
                    QString err;
                    const auto raw = winHttpGet(candidate, maxBytes, true, err);
                    if (!err.isEmpty()) continue;
                    QString parseErr;
                    const auto formatted = formatRadioSearchPayload(raw, limit, parseErr);
                    if (parseErr.isEmpty()) return {formatted, {}};
                }
                return {{}, "Could not reach the radio directory over HTTPS."};
            }));
            return;
        }
#endif
        auto tryMirror = std::make_shared<std::function<void(int)>>();
        QPointer<Backend> guard(this);
        *tryMirror = [this, guard, tryMirror, searchRadio, mirrors, search, target, targetStr, artCache, limit, maxBytes,
                      callback = std::move(callback)](int index) mutable {
            if (!guard) return;
            QUrl reqUrl = target;
            if (searchRadio) {
                reqUrl = QUrl(mirrors.value(index));
                reqUrl.setQuery(search);
            } else if (index == 1 && reqUrl.scheme() == "https") {
                reqUrl.setScheme("http");
            }
            QNetworkRequest request(reqUrl);
            request.setRawHeader("User-Agent", searchRadio ? "PiTunes-Native standalone" : "Mozilla/5.0 (compatible; PiTunes/1.0)");
            if (!searchRadio) request.setRawHeader("Accept", "image/*,*/*;q=0.8");
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                searchRadio ? QNetworkRequest::SameOriginRedirectPolicy : QNetworkRequest::NoLessSafeRedirectPolicy);
            request.setMaximumRedirectsAllowed(5);
            auto *reply = m_radioNetwork.get(request);
            reply->setReadBufferSize(maxBytes + 1);
            auto data = std::make_shared<QByteArray>();
            connect(reply, &QNetworkReply::readyRead, reply, [reply, data, maxBytes] {
                data->append(reply->read(maxBytes + 1 - data->size()));
                if (data->size() > maxBytes) reply->abort();
            });
            QTimer::singleShot(8000, reply, [reply] { if (!reply->isFinished()) reply->abort(); });
            connect(reply, &QNetworkReply::finished, this,
                    [guard, reply, data, tryMirror, index, mirrorsCount = mirrors.size(), searchRadio, target, targetStr, artCache, limit, maxBytes, callback]() mutable {
                if (data->size() <= maxBytes) data->append(reply->read(maxBytes + 1 - data->size()));
                const auto networkError = reply->error();
                reply->deleteLater();
                if (!guard) return;
                if (networkError != QNetworkReply::NoError || (!searchRadio && data->isEmpty())) {
                    if (searchRadio && index + 1 < mirrorsCount) {
                        (*tryMirror)(index + 1);
                        return;
                    }
                    if (!searchRadio && index == 0 && target.scheme() == "https") {
                        (*tryMirror)(1);
                        return;
                    }
                    *tryMirror = nullptr;
                    callback({}, searchRadio ? "Could not reach the radio directory over HTTPS." : "Station logo unavailable.");
                    return;
                }
                if (!searchRadio) {
                    *tryMirror = nullptr;
                    writeRadioIconCache(artCache, targetStr, *data);
                    callback(*data, {});
                    return;
                }
                QString parseErr;
                const auto formatted = formatRadioSearchPayload(*data, limit, parseErr);
                if (!parseErr.isEmpty() && index + 1 < mirrorsCount) {
                    (*tryMirror)(index + 1);
                    return;
                }
                *tryMirror = nullptr;
                callback(formatted, parseErr);
            });
        };
        (*tryMirror)(0);
        return;
    }
    if (!mutation && url.path() == "/api/art") {
        const QUrlQuery args(url);
        const int albumId = args.queryItemValue("album_id").toInt();
        const int reqSize = args.queryItemValue("size").toInt();
        const bool cacheOnly = args.queryItemValue("cached") == "1";
        const QString cacheDir = m_artCache;
        const int displayEdge = m_artDisplayEdge;
        const int microEdge = m_artMicroEdge;
        QString path;
        QString trackPath;
        {
            Database db(m_index);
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
        const auto navUrl = m_navUrl, navUser = m_navUser, navPass = m_navPass;
        CloudSources *cloudPtr = m_cloudSources.get();
        watcher->setFuture(QtConcurrent::run([cacheDir, albumId, path, trackPath, reqSize, displayEdge, microEdge, cacheOnly, navUrl, navUser, navPass, cloudPtr] {
            if (path.startsWith("navidrome:")) {
                return ensureNavidromeArtCached(cacheDir, path.mid(10), navUrl, navUser, navPass, reqSize, displayEdge, microEdge, cacheOnly);
            }
            if (path.startsWith("cloud:")) {
                return ensureCloudArtCached(cacheDir, path, cloudPtr, reqSize, displayEdge, microEdge, cacheOnly);
            }
            if (trackPath.startsWith("cloud:")) return QByteArray();
            return ensureArtCached(cacheDir, albumId, trackPath, path, reqSize, displayEdge, microEdge, cacheOnly);
        }));
        return;
    }
    if (!mutation && !m_navUrl.isEmpty() && !m_navUser.isEmpty() && !m_navPass.isEmpty()) {
        const auto p = url.path();
        const QUrlQuery qArgs(url);
        const bool isFavRead = (p == "/api/library/favourites") ||
            (p == "/api/library/starred/tracks" && qArgs.queryItemValue("limit") != "0") ||
            (p == "/api/library/albums" && qArgs.queryItemValue("filter").startsWith("favourite"));
        if (isFavRead) {
            syncNavidromeFavouritesAsync(url, std::move(callback), qArgs.queryItemValue("fresh") == "1");
            return;
        }
    }
    const auto result = mutation ? mutate(url.path(), QJsonDocument::fromJson(body).object()) : query(url);
    callback(QJsonDocument(result).toJson(QJsonDocument::Compact), {});
}

void Backend::syncNavidromeFavouritesAsync(const QUrl &url, ApiClient::BytesCallback callback, bool force) {
    const qint64 minIntervalMs = force ? 1500 : 5000;
    if (m_navPendingFavPushCount > 0 ||
        (!m_navFavSyncActive && m_navFavSyncClock.isValid() && m_navFavSyncClock.elapsed() < minIntervalMs)) {
        const auto result = query(url);
        callback(QJsonDocument(result).toJson(QJsonDocument::Compact), {});
        return;
    }
    m_navFavPendingReads.append({url, std::move(callback)});
    if (m_navFavSyncActive) return;
    m_navFavSyncActive = true;

    const auto navUrl = m_navUrl, navUser = m_navUser, navPass = m_navPass, indexPath = m_index;
    const auto pendingMutations = m_navPendingFavMutations;
    auto *watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher] {
        const bool synced = watcher->result();
        watcher->deleteLater();
        m_navFavSyncActive = false;
        if (synced) m_navFavSyncClock.restart();
        auto reads = std::move(m_navFavPendingReads);
        m_navFavPendingReads.clear();
        for (auto &entry : reads) {
            const auto result = query(entry.first);
            entry.second(QJsonDocument(result).toJson(QJsonDocument::Compact), {});
        }
    });
    watcher->setFuture(QtConcurrent::run([navUrl, navUser, navPass, indexPath, pendingMutations]() -> bool {
        QString starErr;
        const auto starSub = subsonicJson(navUrl, navUser, navPass, "getStarred2", {}, starErr);
        if (!starErr.isEmpty()) return false;
        Database db(indexPath);
        if (!db.connection.isOpen() || !schema(db.connection)) return false;

        const auto starred = starSub.value("starred2").toObject();
        const auto collectArray = [](const QJsonValue &v) {
            QJsonArray out;
            if (v.isArray()) out = v.toArray();
            else if (v.isObject()) out.append(v.toObject());
            return out;
        };

        QHash<QString, int> navToDbAlbum;
        QHash<QString, int> folderToDbAlbum;
        {
            QSqlQuery mq(db.connection);
            if (mq.exec("SELECT nav_album_id, db_album_id FROM navidrome_album_map")) {
                while (mq.next()) navToDbAlbum.insert(mq.value(0).toString(), mq.value(1).toInt());
            }
            QSqlQuery aq(db.connection);
            if (aq.exec("SELECT id, folder FROM albums WHERE folder LIKE 'navidrome:%'")) {
                while (aq.next()) folderToDbAlbum.insert(aq.value(1).toString(), aq.value(0).toInt());
            }
        }

        QSet<QString> remoteFavAlbums;
        for (const auto &av : collectArray(starred.value("album"))) {
            const auto obj = av.toObject();
            const auto nid = textValue(obj["id"]);
            int dbId = navToDbAlbum.value(nid, 0);
            if (dbId <= 0 && !nid.isEmpty()) dbId = folderToDbAlbum.value("navidrome:" + nid, 0);
            if (dbId <= 0) {
                const auto title = textValue(obj["name"]).isEmpty() ? textValue(obj["title"]) : textValue(obj["name"]);
                const int year = int(numberValue(obj["year"], 0));
                const auto norm = title.trimmed().toLower();
                if (!norm.isEmpty() && norm != "unknown album") {
                    dbId = folderToDbAlbum.value(QString("navidrome:grp:%1|%2").arg(norm).arg(year), 0);
                }
            }
            if (dbId > 0) remoteFavAlbums.insert(QString::number(dbId));
        }

        const auto starredSongs = collectArray(starred.value("song"));
        QSet<QString> remoteFavTracks;
        QSet<QString> existingTrackFiles;
        {
            QSqlQuery tq(db.connection);
            if (tq.exec("SELECT file FROM tracks WHERE file LIKE 'navidrome:%'")) {
                while (tq.next()) existingTrackFiles.insert(tq.value(0).toString());
            }
        }

        if (!db.connection.transaction()) return false;
        QSqlQuery upsertAlbum(db.connection), findAlbum(db.connection), upsertTrack(db.connection), mapAlbum(db.connection);
        upsertAlbum.prepare("INSERT INTO albums(folder,title,artist,year,art) VALUES(?,?,?,?,?) "
                            "ON CONFLICT(folder) DO UPDATE SET title=excluded.title,artist=excluded.artist,year=excluded.year,art=excluded.art");
        findAlbum.prepare("SELECT id FROM albums WHERE folder=?");
        upsertTrack.prepare("INSERT INTO tracks(file,album_id,title,artist,track,seconds,codec) VALUES(?,?,?,?,?,?,?) "
                            "ON CONFLICT(file) DO UPDATE SET album_id=excluded.album_id,title=excluded.title,"
                            "artist=excluded.artist,track=excluded.track,seconds=excluded.seconds,codec=excluded.codec");
        mapAlbum.prepare("INSERT OR IGNORE INTO navidrome_album_map(db_album_id, nav_album_id) VALUES(?,?)");

        for (const auto &sv : starredSongs) {
            const auto songObj = sv.toObject();
            const auto sid = textValue(songObj["id"]);
            if (sid.isEmpty()) continue;
            const QString fileKey = "navidrome:" + sid;
            remoteFavTracks.insert(fileKey);
            if (existingTrackFiles.contains(fileKey)) continue;

            const auto navAlbumId = textValue(songObj["albumId"]).isEmpty() ? textValue(songObj["parent"]) : textValue(songObj["albumId"]);
            const auto title = textValue(songObj["album"]).isEmpty()
                ? (textValue(songObj["title"]).isEmpty() ? QString("Unknown Album") : textValue(songObj["title"]))
                : textValue(songObj["album"]);
            const auto artist = textValue(songObj["albumArtist"]).isEmpty()
                ? (textValue(songObj["artist"]).isEmpty() ? QString("Unknown Artist") : textValue(songObj["artist"]))
                : textValue(songObj["albumArtist"]);
            const int year = int(numberValue(songObj["year"], 0));
            const auto coverId = textValue(songObj["coverArt"]).isEmpty() ? navAlbumId : textValue(songObj["coverArt"]);
            const auto normTitle = title.trimmed().toLower();
            const QString folderKey = (!normTitle.isEmpty() && normTitle != "unknown album")
                ? QString("navidrome:grp:%1|%2").arg(normTitle).arg(year)
                : ("navidrome:" + (navAlbumId.isEmpty() ? ("song:" + sid) : navAlbumId));

            int dbAlbumId = navToDbAlbum.value(navAlbumId, 0);
            if (dbAlbumId <= 0) dbAlbumId = folderToDbAlbum.value(folderKey, 0);
            if (dbAlbumId <= 0) {
                upsertAlbum.bindValue(0, folderKey);
                upsertAlbum.bindValue(1, title);
                upsertAlbum.bindValue(2, artist);
                upsertAlbum.bindValue(3, year);
                upsertAlbum.bindValue(4, coverId.isEmpty() ? QString() : ("navidrome:" + coverId));
                if (upsertAlbum.exec()) {
                    findAlbum.bindValue(0, folderKey);
                    if (findAlbum.exec() && findAlbum.next()) dbAlbumId = findAlbum.value(0).toInt();
                    findAlbum.finish();
                }
                if (dbAlbumId > 0) folderToDbAlbum.insert(folderKey, dbAlbumId);
            }
            if (dbAlbumId <= 0) continue;
            if (!navAlbumId.isEmpty()) {
                navToDbAlbum.insert(navAlbumId, dbAlbumId);
                mapAlbum.bindValue(0, dbAlbumId);
                mapAlbum.bindValue(1, navAlbumId);
                mapAlbum.exec();
            }

            const QString songTitle = textValue(songObj["title"]).isEmpty() ? QString("Unknown track") : textValue(songObj["title"]);
            const QString songArtist = textValue(songObj["artist"]).isEmpty() ? artist : textValue(songObj["artist"]);
            const int trackNo = int(numberValue(songObj["track"], 1));
            const int secs = int(numberValue(songObj["duration"], 0));
            const QString codec = textValue(songObj["suffix"]).toLower();
            upsertTrack.bindValue(0, fileKey);
            upsertTrack.bindValue(1, dbAlbumId);
            upsertTrack.bindValue(2, songTitle);
            upsertTrack.bindValue(3, songArtist);
            upsertTrack.bindValue(4, trackNo);
            upsertTrack.bindValue(5, secs);
            upsertTrack.bindValue(6, codec.isEmpty() ? QString("mp3") : codec);
            if (upsertTrack.exec()) existingTrackFiles.insert(fileKey);
        }

        for (auto it = pendingMutations.constBegin(); it != pendingMutations.constEnd(); ++it) {
            if (it.key().startsWith("track:")) {
                const auto tid = it.key().mid(6);
                if (it.value()) remoteFavTracks.insert(tid);
                else remoteFavTracks.remove(tid);
            } else if (it.key().startsWith("album:")) {
                const auto aid = it.key().mid(6);
                if (it.value()) remoteFavAlbums.insert(aid);
                else remoteFavAlbums.remove(aid);
            }
        }

        QSqlQuery delFav(db.connection), insFav(db.connection);
        delFav.exec("DELETE FROM favourites WHERE kind='track' AND id LIKE 'navidrome:%'");
        delFav.exec("DELETE FROM favourites WHERE kind='album' AND id IN (SELECT CAST(id AS TEXT) FROM albums WHERE folder LIKE 'navidrome:%')");
        insFav.prepare("INSERT OR IGNORE INTO favourites(kind, id) VALUES(?, ?)");
        for (const auto &aid : remoteFavAlbums) {
            insFav.bindValue(0, "album"); insFav.bindValue(1, aid); insFav.exec();
        }
        for (const auto &tid : remoteFavTracks) {
            insFav.bindValue(0, "track"); insFav.bindValue(1, tid); insFav.exec();
        }
        return db.connection.commit();
    }));
}

QJsonObject Backend::equalizerPayload(const QString &message) const {
    auto obj = m_eqSettings.toJson();
    obj["ok"] = true;
    obj["supported"] = true;
    obj["platform"] = "standalone";
    if (!message.isEmpty()) obj["message"] = message;
    return obj;
}

QJsonObject Backend::query(const QUrl &url) {
    const auto path = url.path();
    if (path == "/api/player/state") return status();
    if (path == "/api/navidrome/status") return navidromeStatus();
    if (path == "/api/audio/equalizer") return equalizerPayload();
    if (path == "/api/sources" && m_cloudSources) return m_cloudSources->listSources(m_folder);
    if (path == "/api/sources/oauth/status" && m_cloudSources)
        return m_cloudSources->oauthStatus(QUrlQuery(url).queryItemValue("id"));
    if (path == "/api/sources/remote-contents" && m_cloudSources) {
        const auto q = QUrlQuery(url);
        return m_cloudSources->listRemoteContents(q.queryItemValue("id"), q.queryItemValue("path"));
    }
    if (path == "/api/settings")
        return {{"settings", QJsonObject{{"music_directory", m_folder}, {"storage_source", "local"}}}};
    if (path == "/api/audio/devices") {
#ifdef Q_OS_MACOS
        return {{"platform", "macos"},
                {"current", QJsonObject{{"device", "default"}, {"mixer", m_data->mixer}}},
                {"routes", QJsonArray{QJsonObject{{"id", "coreaudio"}, {"label", "Core Audio"}}}}};
#else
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
#endif
    }
    Database db(m_index);
    QSqlQuery collections(db.connection);
    if (path == "/api/library/favourites") {
        QJsonArray tracks, albums;
        if (!collections.exec("SELECT kind,id FROM favourites ORDER BY id")) return error("Could not read favourites.");
        while (collections.next())
            (collections.value(0) == "track" ? tracks : albums).append(collections.value(1).toString());
        return {{"tracks", tracks}, {"albums", albums}};
    }
    if (path == "/api/library/playlists") {
        QJsonArray playlists;
        if (!collections.exec("SELECT id,name FROM playlists ORDER BY rowid")) return error("Could not read playlists.");
        while (collections.next())
            playlists.append(QJsonObject{{"id", collections.value(0).toString()}, {"name", collections.value(1).toString()}});
        return {{"playlists", playlists}, {"tracks", QJsonArray{}}, {"total", 0}};
    }
    const auto albumSourceClause = sourceClause(m_navSourceMode);
    if (path == "/api/library/artists") {
        QJsonArray artists;
        if (!collections.exec("SELECT a.artist,COUNT(*) FROM albums a WHERE EXISTS "
                              "(SELECT 1 FROM tracks t WHERE t.album_id=a.id)" + albumSourceClause +
                              " GROUP BY a.artist ORDER BY a.artist COLLATE NOCASE"))
            return error("Could not read artists.");
        while (collections.next())
            artists.append(QJsonObject{{"name", collections.value(0).toString()}, {"album_count", collections.value(1).toInt()}});
        return {{"artists", artists}};
    }
    if (path == "/api/library/radio") {
        QJsonArray stations;
        bool missingFavicon = false;
        if (!collections.exec("SELECT info FROM radio_stations ORDER BY rowid")) return error("Could not read saved stations.");
        while (collections.next()) {
            const auto obj = QJsonDocument::fromJson(collections.value(0).toByteArray()).object();
            if (sanitizeRadioFavicon(textValue(obj["favicon"])).isEmpty() &&
                sanitizeRadioFavicon(textValue(obj["artUrl"])).isEmpty()) missingFavicon = true;
            stations.append(obj);
        }
        if (missingFavicon) QTimer::singleShot(0, this, &Backend::enrichRadioFavicons);
        return {{"stations", stations}, {"total", stations.size()}};
    }
    if (path == "/api/library/years") {
        QJsonArray years;
        if (!collections.exec("SELECT a.year FROM albums a WHERE a.year > 0" + albumSourceClause + " GROUP BY a.year ORDER BY a.year DESC"))
            return error("Could not read album years.");
        while (collections.next()) years.append(QJsonObject{{"year", collections.value(0).toInt()}});
        return {{"years", years}};
    }
    const bool albums = path == "/api/library/albums" || path == "/api/search";
    const bool search = path == "/api/search";
    const bool filterTracks = path.startsWith("/api/library/album/") && path.endsWith("/tracks");
    const bool playlistTracks = path.startsWith("/api/library/playlists/") && path.endsWith("/tracks");
    const bool favouriteTracks = path == "/api/library/starred/tracks";
    if (!albums && !filterTracks && !playlistTracks && !favouriteTracks && path != "/api/library/tracks")
        return error("This feature is unavailable in standalone mode.");
    const QUrlQuery args(url);
    const int offset = qBound(0, args.queryItemValue("offset").toInt(), libraryLimit);
    const int limit = qBound(1, args.queryItemValue("limit").toInt() ? args.queryItemValue("limit").toInt() : 200, 400);
    const auto sort = args.queryItemValue("sort");
    const auto rawQuery = args.queryItemValue("q", QUrl::FullyDecoded).left(140).trimmed();
    if (search) {
        const auto normQuery = normalizeSearchText(rawQuery);
        const auto tokens = normQuery.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const auto collapsedQuery = collapseSearchSpaces(normQuery);
        if (normQuery.isEmpty() && rawQuery.isEmpty()) {
            return {{"albums", QJsonArray{}}, {"tracks", QJsonArray{}}, {"total", 0}, {"offset", 0}, {"limit", limit},
                    {"scanning", m_scanning}, {"scanError", m_data->scanError}};
        }
        struct RankedItem {
            int rank;
            QString sortKey;
            QJsonObject json;
        };
        QVector<RankedItem> rankedAlbums;
        QSqlQuery albumQ(db.connection);
        albumQ.prepare("SELECT id,title,artist,year,folder FROM albums a WHERE EXISTS(SELECT 1 FROM tracks t WHERE t.album_id=a.id)" + albumSourceClause);
        if (!albumQ.exec()) return error("Could not read the standalone music index.");
        while (albumQ.next()) {
            const QString title = albumQ.value(1).toString();
            const QString artist = albumQ.value(2).toString();
            const int year = albumQ.value(3).toInt();
            const QString normTitle = normalizeSearchText(title);
            const QString normMeta = normalizeSearchText(artist + (year > 0 ? QString(" %1").arg(year) : QString()));
            int rank = -1;
            if (!normQuery.isEmpty()) {
                rank = rankSearchMatch(normTitle, normMeta, normQuery, tokens, collapsedQuery);
            } else if (title.contains(rawQuery, Qt::CaseInsensitive) || artist.contains(rawQuery, Qt::CaseInsensitive)) {
                rank = 3;
            }
            if (rank < 0) continue;
            rankedAlbums.append({rank, normTitle.isEmpty() ? title.toLower() : normTitle,
                                 QJsonObject{{"id", albumQ.value(0).toInt()}, {"title", title},
                                             {"artist", artist}, {"year", year},
                                             {"source", albumQ.value(4).toString().startsWith("navidrome:") ? "navidrome" : "local"},
                                             {"artUrl", artPath(albumQ.value(0).toInt())}}});
        }
        std::stable_sort(rankedAlbums.begin(), rankedAlbums.end(), [](const RankedItem &a, const RankedItem &b) {
            if (a.rank != b.rank) return a.rank < b.rank;
            return QString::compare(a.sortKey, b.sortKey, Qt::CaseInsensitive) < 0;
        });

        QVector<RankedItem> rankedTracks;
        QSqlQuery trackQ(db.connection);
        trackQ.prepare(QString("SELECT t.*,a.title,a.year,a.artist FROM tracks t JOIN albums a ON a.id=t.album_id WHERE 1=1") + albumSourceClause);
        if (!trackQ.exec()) return error("Could not read the standalone tracks.");
        while (trackQ.next()) {
            const QString title = trackQ.value(2).toString();
            const QString artist = trackQ.value(3).toString();
            const QString albumTitle = trackQ.value(7).toString();
            const int year = trackQ.value(8).toInt();
            const QString albumArtist = trackQ.value(9).toString();
            const QString normTitle = normalizeSearchText(title);
            const QString normMeta = normalizeSearchText(artist + QLatin1Char(' ') + albumTitle + QLatin1Char(' ') + albumArtist +
                                                         (year > 0 ? QString(" %1").arg(year) : QString()));
            int rank = -1;
            if (!normQuery.isEmpty()) {
                rank = rankSearchMatch(normTitle, normMeta, normQuery, tokens, collapsedQuery);
            } else if (title.contains(rawQuery, Qt::CaseInsensitive) || artist.contains(rawQuery, Qt::CaseInsensitive) ||
                       albumTitle.contains(rawQuery, Qt::CaseInsensitive)) {
                rank = 3;
            }
            if (rank < 0) continue;
            rankedTracks.append({rank, normTitle.isEmpty() ? title.toLower() : normTitle, song(trackQ)});
        }
        std::stable_sort(rankedTracks.begin(), rankedTracks.end(), [](const RankedItem &a, const RankedItem &b) {
            if (a.rank != b.rank) return a.rank < b.rank;
            return QString::compare(a.sortKey, b.sortKey, Qt::CaseInsensitive) < 0;
        });

        QJsonArray albumResults, trackResults;
        for (int i = 0; i < qMin(rankedAlbums.size(), limit); ++i) albumResults.append(rankedAlbums[i].json);
        for (int i = 0; i < qMin(rankedTracks.size(), limit); ++i) trackResults.append(rankedTracks[i].json);
        const int total = rankedAlbums.size() + rankedTracks.size();
        return {{"albums", albumResults}, {"tracks", trackResults}, {"total", total}, {"offset", 0}, {"limit", limit},
                {"scanning", m_scanning}, {"scanError", m_data->scanError}};
    }
    const auto text = "%" + rawQuery + "%";
    QJsonArray albumResults, trackResults;
    int total = 0;
    if (albums) {
        const auto filter = args.queryItemValue("filter", QUrl::FullyDecoded);
        QString where = " WHERE EXISTS(SELECT 1 FROM tracks t WHERE t.album_id=a.id) AND (a.title LIKE ? OR a.artist LIKE ?)" + albumSourceClause;
        QVariantList bindings{text, text};
        if (!applyAlbumFilter(filter, where, bindings)) return {{"albums", QJsonArray{}}, {"total", 0}};
        QSqlQuery count(db.connection), page(db.connection);
        count.prepare("SELECT COUNT(*) FROM albums a" + where);
        page.prepare("SELECT id,title,artist,year,folder FROM albums a" + where + " ORDER BY " + albumOrder(sort) + " LIMIT ? OFFSET ?");
        for (auto *q : {&count, &page}) {
            for (const auto &value : bindings) q->addBindValue(value);
        }
        page.addBindValue(limit); page.addBindValue(offset);
        if (!count.exec() || !count.next() || !page.exec()) return error("Could not read the standalone music index.");
        total = count.value(0).toInt();
        while (page.next())
            albumResults.append(QJsonObject{{"id", page.value(0).toInt()}, {"title", page.value(1).toString()},
                                            {"artist", page.value(2).toString()}, {"year", page.value(3).toInt()},
                                            {"source", page.value(4).toString().startsWith("navidrome:") ? "navidrome" : "local"},
                                            {"artUrl", artPath(page.value(0).toInt())}});
    }
    if (!albums || search) {
        const QString playlistJoin = playlistTracks ? " JOIN playlist_items p ON p.file=t.file" : "";
        const QString trackSourceClause = (filterTracks || playlistTracks) ? QString() : albumSourceClause;
        const QString where = filterTracks ? " WHERE t.album_id=?" : playlistTracks ? " WHERE p.playlist=?" :
            favouriteTracks ? (" WHERE EXISTS(SELECT 1 FROM favourites f WHERE f.kind='track' AND f.id=t.file)" + trackSourceClause) :
            " WHERE (t.title LIKE ? OR t.artist LIKE ?)" + trackSourceClause;
        const QString order = sort.isEmpty() && playlistTracks ? "p.rowid" :
            sort.isEmpty() && filterTracks ? "t.track,t.title,t.file" : songOrder(sort);
        QSqlQuery count(db.connection), page(db.connection);
        count.prepare(QString("SELECT COUNT(*) FROM tracks t JOIN albums a ON a.id=t.album_id") + playlistJoin + where);
        page.prepare(QString(joinedTracks) + playlistJoin + where + " ORDER BY " + order + " LIMIT ? OFFSET ?");
        for (auto *q : {&count, &page}) {
            if (filterTracks) q->addBindValue(path.section('/', 4, 4).toInt());
            else if (playlistTracks) q->addBindValue(path.section('/', 4, 4));
            else if (!favouriteTracks) { q->addBindValue(text); q->addBindValue(text); }
        }
        const bool countOnly = favouriteTracks && args.queryItemValue("limit") == "0";
        page.addBindValue(countOnly ? 0 : favouriteTracks ? 10000 : filterTracks || playlistTracks ? 2000 : limit);
        page.addBindValue(offset);
        if (!count.exec() || !count.next() || !page.exec()) return error("Could not read the standalone tracks.");
        total += count.value(0).toInt();
        while (page.next()) trackResults.append(song(page));
    }
    return {{"albums", albumResults}, {"tracks", trackResults}, {"total", total}, {"offset", offset}, {"limit", limit},
            {"scanning", m_scanning}, {"scanError", m_data->scanError}};
}

QJsonObject Backend::mutate(const QString &path, const QJsonObject &body) {
#ifdef Q_OS_MACOS
    if (path == "/api/player/prepare") {
        prepareNavidromeTrack(body);
        return okay();
    }
#endif
    if (path == "/api/navidrome/disconnect") {
#ifdef Q_OS_MACOS
        clearPreparedTrack();
#endif
        if (m_navSync) m_navSync->cancelled.store(true);
        if (m_artWarmCancel) m_artWarmCancel->store(true);
        m_navSyncing = false;
        m_navConnected = false;
        m_navUrl.clear();
        m_navUser.clear();
        m_navPass.clear();
        m_navError.clear();
        m_navServerVersion.clear();
        m_navLastSync = 0;
        if (m_navSourceMode == "navidrome") m_navSourceMode = "all";
        saveNavidromeConfig();
        {
            Database db(m_index);
            if (db.connection.isOpen()) {
                QSqlQuery q(db.connection);
                q.exec("DELETE FROM favourites WHERE kind='track' AND id LIKE 'navidrome:%'");
                q.exec("DELETE FROM favourites WHERE kind='album' AND id IN (SELECT CAST(id AS TEXT) FROM albums WHERE folder LIKE 'navidrome:%')");
                q.exec("DELETE FROM playlist_items WHERE playlist LIKE 'navidrome:%'");
                q.exec("DELETE FROM playlists WHERE id LIKE 'navidrome:%'");
                q.exec("DELETE FROM radio_stations WHERE id LIKE 'navidrome:%'");
                q.exec("DELETE FROM navidrome_album_map");
                q.exec("DELETE FROM tracks WHERE file LIKE 'navidrome:%'");
                q.exec("DELETE FROM albums WHERE folder LIKE 'navidrome:%'");
            }
        }
        emit libraryChanged();
        auto st = navidromeStatus();
        st["message"] = "Disconnected from Navidrome.";
        return st;
    }
    if (path == "/api/navidrome/sync") {
        if (m_navUrl.isEmpty() || m_navUser.isEmpty() || m_navPass.isEmpty())
            return error("Navidrome is not configured.");
        startNavidromeSync();
        auto st = navidromeStatus();
        st["message"] = "Syncing Navidrome library…";
        return st;
    }
    if (path == "/api/navidrome/source") {
        const auto mode = normalizeSourceMode(body.contains("sourceMode")
            ? body["sourceMode"].toString() : body["source"].toString());
        m_navSourceMode = mode;
        saveNavidromeConfig();
        emit libraryChanged();
        auto st = navidromeStatus();
        st["message"] = mode == "local" ? "Showing local library."
            : mode == "navidrome" ? "Showing Navidrome library."
            : "Showing unified library (Local + Navidrome).";
        return st;
    }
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
    if (path == "/api/library/favourites") {
        const auto album = textValue(body["albumId"]);
        const auto track = textValue(body["trackId"]);
        if (album.isEmpty() == track.isEmpty()) return error("Choose one album or song.");
        const bool starred = boolValue(body["starred"]);
        Database db(m_index);
        QSqlQuery q(db.connection);
        q.prepare(starred ? "INSERT OR IGNORE INTO favourites VALUES(?,?)" :
                            "DELETE FROM favourites WHERE kind=? AND id=?");
        q.addBindValue(album.isEmpty() ? "track" : "album");
        q.addBindValue(album.isEmpty() ? track : album);
        if (!q.exec()) return error("Could not save the favourite.");
        if (!m_navUrl.isEmpty() && !m_navUser.isEmpty() && !m_navPass.isEmpty()) {
            const auto navUrl = m_navUrl, navUser = m_navUser, navPass = m_navPass;
            const QString endpoint = starred ? "star" : "unstar";
            const QString mutKey = (album.isEmpty() ? "track:" + track : "album:" + album);
            m_navFavSyncClock.invalidate();
            if (album.isEmpty() && track.startsWith("navidrome:")) {
                const QString songId = track.mid(10);
                m_navPendingFavMutations.insert(mutKey, starred);
                ++m_navPendingFavPushCount;
                auto *pushWatcher = new QFutureWatcher<void>(this);
                connect(pushWatcher, &QFutureWatcher<void>::finished, this, [this, pushWatcher, mutKey, starred] {
                    pushWatcher->deleteLater();
                    m_navPendingFavPushCount = qMax(0, m_navPendingFavPushCount - 1);
                    if (m_navPendingFavMutations.value(mutKey) == starred) m_navPendingFavMutations.remove(mutKey);
                    m_navFavSyncClock.invalidate();
                });
                pushWatcher->setFuture(QtConcurrent::run([navUrl, navUser, navPass, endpoint, songId] {
                    QString err;
                    subsonicJson(navUrl, navUser, navPass, endpoint, {{"id", songId}}, err);
                }));
            } else if (!album.isEmpty()) {
                QStringList navAlbumIds;
                QSqlQuery mq(db.connection);
                mq.prepare("SELECT nav_album_id FROM navidrome_album_map WHERE db_album_id=?");
                mq.addBindValue(album.toInt());
                if (mq.exec()) {
                    while (mq.next()) navAlbumIds.append(mq.value(0).toString());
                }
                if (!navAlbumIds.isEmpty()) {
                    m_navPendingFavMutations.insert(mutKey, starred);
                    ++m_navPendingFavPushCount;
                    auto *pushWatcher = new QFutureWatcher<void>(this);
                    connect(pushWatcher, &QFutureWatcher<void>::finished, this, [this, pushWatcher, mutKey, starred] {
                        pushWatcher->deleteLater();
                        m_navPendingFavPushCount = qMax(0, m_navPendingFavPushCount - 1);
                        if (m_navPendingFavMutations.value(mutKey) == starred) m_navPendingFavMutations.remove(mutKey);
                        m_navFavSyncClock.invalidate();
                    });
                    pushWatcher->setFuture(QtConcurrent::run([navUrl, navUser, navPass, endpoint, navAlbumIds] {
                        for (const auto &nid : navAlbumIds) {
                            QString err;
                            subsonicJson(navUrl, navUser, navPass, endpoint, {{"albumId", nid}}, err);
                        }
                    }));
                }
            }
        }
        return {{"ok", true}, {"starred", starred}};
    }
    if (path == "/api/library/playlists" || path == "/api/library/playlists/tracks") {
        const bool create = path == "/api/library/playlists";
        const auto name = body["name"].toString().trimmed().left(200);
        const auto id = create ? QUuid::createUuid().toString(QUuid::WithoutBraces) : body["playlistId"].toString();
        if (create ? name.isEmpty() : id.isEmpty() || body["trackId"].toString().isEmpty())
            return error("Enter a playlist name or choose a playlist and song.");
        Database db(m_index);
        if (!db.connection.transaction()) return error("Could not update the playlist.");
        QSqlQuery q(db.connection);
        q.prepare(create ? "INSERT INTO playlists VALUES(?,?)" : "SELECT name FROM playlists WHERE id=?");
        q.addBindValue(id);
        if (create) q.addBindValue(name);
        if (!q.exec() || (!create && !q.next())) return error("Could not find or create the playlist.");
        const auto playlistName = create ? name : q.value(0).toString();
        q.finish();
        const auto files = create ? body["trackIds"].toArray() : QJsonArray{body["trackId"]};
        q.prepare("INSERT OR IGNORE INTO playlist_items SELECT ?,file FROM tracks WHERE file=?");
        for (int i = 0; i < qMin(files.size(), 2000); ++i) {
            q.bindValue(0, id);
            q.bindValue(1, files.at(i).toString());
            if (!q.exec()) return error("Could not add a song to the playlist.");
        }
        if (!db.connection.commit()) return error("Could not save the playlist.");
        if (!create && id.startsWith("navidrome:") && !m_navUrl.isEmpty() && !m_navUser.isEmpty() && !m_navPass.isEmpty()) {
            const auto trackId = body["trackId"].toString();
            if (trackId.startsWith("navidrome:")) {
                const auto navUrl = m_navUrl, navUser = m_navUser, navPass = m_navPass;
                const auto navPlId = id.mid(10), navSongId = trackId.mid(10);
                QtConcurrent::run([navUrl, navUser, navPass, navPlId, navSongId] {
                    QString err;
                    subsonicJson(navUrl, navUser, navPass, "updatePlaylist",
                                 {{"playlistId", navPlId}, {"songIdToAdd", navSongId}}, err);
                });
            }
        }
        return {{"ok", true}, {"playlist", QJsonObject{{"id", id}, {"name", playlistName}}}};
    }
    if (path == "/api/library/radio/stations") {
        const QUrl url(radioStreamUrl(body));
        const auto name = body["name"].toString().trimmed().left(200);
        if ((url.scheme() != "http" && url.scheme() != "https") || url.host().isEmpty() ||
            !url.userInfo().isEmpty() || name.isEmpty()) return error("A station name and HTTP or HTTPS stream URL are required.");
        Database db(m_index);
        QSqlQuery q(db.connection);
        q.prepare("SELECT info FROM radio_stations WHERE url=?");
        q.addBindValue(url.toString());
        if (!q.exec()) return error("Could not read the station.");
        if (q.next()) return {{"ok", true}, {"station", QJsonDocument::fromJson(q.value(0).toByteArray()).object()}};
        auto station = body;
        station["id"] = QUuid::createUuid().toString(QUuid::WithoutBraces);
        station["name"] = name;
        station["url"] = url.toString();
        q.prepare("INSERT INTO radio_stations VALUES(?,?,?)");
        q.addBindValue(station["id"].toString());
        q.addBindValue(url.toString());
        q.addBindValue(QJsonDocument(station).toJson(QJsonDocument::Compact));
        if (!q.exec()) return error("Could not save the station.");
        if (!m_navUrl.isEmpty() && !m_navUser.isEmpty() && !m_navPass.isEmpty()) {
            const auto navUrl = m_navUrl, navUser = m_navUser, navPass = m_navPass;
            const auto streamStr = url.toString();
            const auto homeStr = textValue(station["homepage"]);
            QtConcurrent::run([navUrl, navUser, navPass, streamStr, name, homeStr] {
                QString err;
                subsonicJson(navUrl, navUser, navPass, "createInternetRadioStation",
                             {{"streamUrl", streamStr}, {"name", name}, {"homepageUrl", homeStr}}, err);
            });
        }
        return {{"ok", true}, {"station", station}};
    }
    if (path == "/api/library/radio/remove") {
        const auto reqId = textValue(body["stationId"]).isEmpty() ? textValue(body["id"]) : textValue(body["stationId"]);
        const auto reqUrl = radioStreamUrl(body).trimmed();
        if (reqId.isEmpty() && reqUrl.isEmpty()) return error("Station ID or stream URL is required.");
        Database db(m_index);
        QSqlQuery find(db.connection);
        QString matchedId;
        if (!reqId.isEmpty()) {
            find.prepare("SELECT id FROM radio_stations WHERE id=?");
            find.addBindValue(reqId);
            if (find.exec() && find.next()) matchedId = find.value(0).toString();
        }
        if (matchedId.isEmpty() && !reqUrl.isEmpty()) {
            find.prepare("SELECT id FROM radio_stations WHERE url=?");
            find.addBindValue(reqUrl);
            if (find.exec() && find.next()) matchedId = find.value(0).toString();
        }
        if (matchedId.isEmpty()) return error("Station not found.");
        QSqlQuery del(db.connection);
        del.prepare("DELETE FROM radio_stations WHERE id=?");
        del.addBindValue(matchedId);
        if (!del.exec()) return error("Could not remove the station.");
        if (matchedId.startsWith("navidrome:") && !m_navUrl.isEmpty() && !m_navUser.isEmpty() && !m_navPass.isEmpty()) {
            const auto navUrl = m_navUrl, navUser = m_navUser, navPass = m_navPass;
            const auto navId = matchedId.mid(10);
            QtConcurrent::run([navUrl, navUser, navPass, navId] {
                QString err;
                subsonicJson(navUrl, navUser, navPass, "deleteInternetRadioStation", {{"id", navId}}, err);
            });
        }
        return {{"ok", true}, {"stationId", matchedId}};
    }
    if (path == "/api/sources/nas" && m_cloudSources) return m_cloudSources->connectSmbNas(body);
    if (path == "/api/sources/oauth/start" && m_cloudSources) return m_cloudSources->startOAuth(body);
    if (path == "/api/sources/oauth/cancel" && m_cloudSources)
        return m_cloudSources->cancelOAuth(body["id"].toString());
    if (path == "/api/sources/activate" && m_cloudSources) {
        return m_cloudSources->activateSource(body, [this](CloudSources::ActivatedFolder activated) {
            const auto err = indexCloudSourceInDb(m_index, activated);
            if (!err.isEmpty()) m_data->problem = err;
            emit libraryChanged();
            warmArtCache();
        });
    }
    if (path == "/api/sources/remove" && m_cloudSources) {
        return m_cloudSources->removeSource(body["id"].toString(), [this](QString removedId) {
            removeCloudSourceFromDb(m_index, removedId);
            emit libraryChanged();
        });
    }
    if (path == "/api/audio/equalizer") {
        const auto action = textValue(body["action"]);
        QString msg;
        if (action == "reset") {
            m_eqSettings.reset();
            msg = "Equalizer reset to Flat.";
        } else if (action == "apply_preset") {
            const auto id = textValue(body["presetId"]);
            if (!m_eqSettings.applyPreset(id)) return error("Equalizer preset not found.");
            const auto *preset = m_eqSettings.findPreset(id);
            msg = preset ? QString("Applied preset \"%1\".").arg(preset->name) : QString("Preset applied.");
        } else if (action == "save_preset") {
            QString err;
            EqualizerPreset saved;
            if (!m_eqSettings.saveCustomPreset(textValue(body["name"]), err, &saved)) return error(err);
            msg = QString("Saved preset \"%1\".").arg(saved.name);
        } else if (action == "delete_preset") {
            if (!m_eqSettings.deleteCustomPreset(textValue(body["id"]))) return error("Custom preset not found.");
            msg = "Custom preset deleted.";
        } else {
            if (body.contains("enabled")) m_eqSettings.setEnabled(boolValue(body["enabled"]));
            if (body.contains("bands") && body["bands"].isArray()) {
                const auto arr = body["bands"].toArray();
                for (int i = 0; i < qMin(arr.size(), kEqualizerBandCount); ++i) {
                    m_eqSettings.setBand(i, arr.at(i).toDouble());
                }
            } else if (body.contains("bandIndex") && body.contains("gain")) {
                m_eqSettings.setBand(body["bandIndex"].toInt(-1), body["gain"].toDouble());
            } else if (body.contains("presetId")) {
                m_eqSettings.applyPreset(textValue(body["presetId"]));
            }
            if (body.contains("preamp")) m_eqSettings.setPreamp(body["preamp"].toDouble());
        }
        if (m_data->eq) m_data->eq->applySettings(m_eqSettings);
        const bool persist = !body.contains("persist") || boolValue(body["persist"]);
        if (!m_data->silent && persist) m_eqSettings.saveToPreferences();
        return equalizerPayload(msg);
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
    m_data->radioError.clear();
    if (path == "/api/player/radio/play") {
        QJsonObject station = body;
        const auto stationId = body["stationId"].toString();
        if (!stationId.isEmpty()) {
            Database db(m_index);
            QSqlQuery q(db.connection);
            q.prepare("SELECT info FROM radio_stations WHERE id=?");
            q.addBindValue(stationId);
            if (!q.exec() || !q.next()) return error("Could not find the saved station.");
            station = QJsonDocument::fromJson(q.value(0).toByteArray()).object();
        }
        const QUrl stream(radioStreamUrl(station));
        if ((stream.scheme() != "http" && stream.scheme() != "https") || stream.host().isEmpty() ||
            !stream.userInfo().isEmpty()) return error("Choose an HTTP or HTTPS radio stream.");
        stop();
        m_data->queue.clear();
        m_data->albumSequence.clear();
        m_data->albumPosition = -1;
        m_data->position = -1;
        const auto genre = textValue(station["genre"]);
        const auto codec = textValue(station["codec"]);
        const int bitrate = int(numberValue(station["bitrate"]));
        QStringList streamInfo;
        if (!codec.isEmpty() && codec.compare("unknown", Qt::CaseInsensitive) != 0) streamInfo << codec;
        if (bitrate > 0) streamInfo << QString("%1 kbps").arg(bitrate);
        m_data->track = {
            {"file", stream.toString()},
            {"title", textValue(station["name"])},
            {"artist", genre.isEmpty() ? QString("Internet radio") : genre},
            {"album", streamInfo.isEmpty() ? QString("Internet radio") : streamInfo.join(" · ")},
            {"genre", genre},
            {"codec", codec},
            {"bitRate", bitrate},
            {"artUrl", radioArtworkPath(station)}
        };
        m_data->radio = std::make_shared<RadioStream>();
        m_data->radio->url = stream.toString();
        m_radioConnectTime.start();
        m_finishPlayback.start();
        return status();
    }
    if (path == "/api/player/restore") {
        const auto file = body["file"].toString();
        const double seconds = qMax(0., body["seconds"].toDouble());
        if (file.isEmpty() || !QFileInfo(file).isFile()) return status();
        QStringList queue;
        {
            Database db(m_index);
            QSqlQuery aq(db.connection);
            aq.prepare("SELECT album_id FROM tracks WHERE file=?");
            aq.addBindValue(file);
            if (aq.exec() && aq.next()) {
                const int albumId = aq.value(0).toInt();
                QSqlQuery tq(db.connection);
                tq.prepare("SELECT file FROM tracks WHERE album_id=? ORDER BY track,title");
                tq.addBindValue(albumId);
                if (tq.exec()) {
                    while (tq.next()) queue.append(tq.value(0).toString());
                }
            }
        }
        int first = queue.indexOf(file);
        if (first < 0) { queue.prepend(file); first = 0; }
        m_data->queue = std::move(queue);
        m_data->albumSequence.clear();
        m_data->albumPosition = -1;
        play(first, true);
        if (m_data->haveDevice && seconds > 0. && m_data->seconds > 0.) {
            mutate("/api/player/seek", {{"seconds", qBound(0., seconds, m_data->seconds)}});
        }
        return status();
    }
    if (path == "/api/player/play") {
        const auto file = body["file"].toString();
        if (!file.isEmpty()) {
            QStringList queue;
            for (const auto &value : body["queue"].toArray()) {
                if (queue.size() >= libraryLimit) break;
                if (!value.toString().isEmpty()) queue.append(value.toString());
            }
            const auto context = body["browseContext"].toObject();
            m_data->albumSequence.clear();
            m_data->albumPosition = -1;
            if (context["trackShelf"] == "library" || body["continuous"].toBool()) {
                Database db(m_index);
                if (context["trackShelf"] == "library") {
                    auto shelf = orderedFiles(db.connection, "SELECT t.file FROM tracks t JOIN albums a ON a.id=t.album_id WHERE 1=1"
                                              + sourceClause(m_navSourceMode) + " ORDER BY " + songOrder(textValue(context["songBrowseSort"])));
                    if (shelf.contains(file)) queue = std::move(shelf);
                } else if (context["albumIds"].isArray()) {
                    for (const auto &id : context["albumIds"].toArray()) m_data->albumSequence.append(textValue(id));
                } else {
                    auto filter = textValue(context["albumFilter"]);
                    if (filter.isEmpty() && context["mode"] == "artist") filter = "artist:" + textValue(context["selectedArtist"]);
                    if (filter.isEmpty() && context["albumBrowseScope"] == "favourite") filter = "favourite";
                    QString where = " WHERE EXISTS(SELECT 1 FROM tracks t WHERE t.album_id=a.id)" + sourceClause(m_navSourceMode);
                    QVariantList bindings;
                    if (applyAlbumFilter(filter, where, bindings)) {
                        m_data->albumSequence = orderedFiles(db.connection, "SELECT a.id FROM albums a" + where
                                                            + " ORDER BY " + albumOrder(textValue(context["albumBrowseSort"])), bindings);
                    }
                }
                m_data->albumPosition = m_data->albumSequence.indexOf(textValue(body["albumId"]));
            }
            int first = queue.indexOf(file);
            if (first < 0) { queue.prepend(file); first = 0; }
            m_data->queue = std::move(queue);
            play(first);
#ifdef Q_OS_MACOS
        } else if (m_data->paused && m_data->navTrack) {
            m_data->navStartup.restart();
            m_data->navTrack->play();
            m_data->playing = true;
            m_data->paused = false;
            m_finishPlayback.start();
#endif
        } else if (m_data->paused && (m_data->haveDevice || m_data->loadingTrack)) {
            if (m_data->haveDevice && ma_device_start(&m_data->device) != MA_SUCCESS) return error("Could not resume playback.");
            m_data->playing = true;
            m_data->paused = false;
            m_finishPlayback.start();
        } else if (m_data->position >= 0) play(m_data->position);
        else return error("Choose an album or a song first.");
    } else if (path == "/api/player/pause") {
        if (m_data->playing) {
#ifdef Q_OS_MACOS
            if (m_data->navTrack) m_data->navTrack->pause();
#endif
            if (m_data->haveDevice) ma_device_stop(&m_data->device);
            m_data->playing = false;
            m_data->paused = true;
            m_finishPlayback.stop();
        }
    } else if (path == "/api/player/stop") {
#ifdef Q_OS_MACOS
        clearPreparedTrack();
#endif
        stop();
    } else if (path == "/api/player/previous" || path == "/api/player/next") {
        if (m_data->queue.isEmpty()) return error("The playback queue is empty.");
        if (path.endsWith("next")) advanceTrack(true);
        else play(qMax(0, m_data->position - 1));
    } else if (path == "/api/player/volume") {
        const int volume = qBound(0, body["volume"].toInt(), 100);
        if (m_data->mixer == "none") return error("Use the Windows or DAC volume control.");
#ifdef Q_OS_WIN
        if (m_data->mixer == "hardware" && !controlHardwareVolume(m_data->output, nullptr, volume))
            return error("Could not change the selected device's hardware volume.");
#endif
        m_data->volume = volume;
        if (!m_data->silent) {
            QSettings().setValue("native/volume", volume);
        }
#ifdef Q_OS_MACOS
        if (m_data->navTrack) m_data->navTrack->setVolume(volume);
#endif
        if (m_data->mixer == "software" && m_data->haveDevice)
            ma_device_set_master_volume(&m_data->device, volume / 100.f);
    } else if (path == "/api/player/seek") {
#ifdef Q_OS_MACOS
        if (m_data->navTrack) {
            const auto duration = m_data->navTrack->state().duration;
            if (duration <= 0.) return error("The Navidrome track is still loading.");
            m_data->navTrack->seek(qBound(0., body["seconds"].toDouble(), duration));
            return status();
        }
#endif
        if (!m_data->haveDevice) return error("The current source is not ready to seek.");
        if (m_data->seconds <= 0) return error("This source cannot be seeked.");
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
#elif defined(Q_OS_MACOS)
        if (m_data->appleDecoder) {
            seekOk = ExtAudioFileSeek(m_data->appleDecoder, SInt64(frame)) == noErr;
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
    double elapsed = d.sampleRate ? double(d.frames.load()) / d.sampleRate : 0;
    double duration = d.seconds;
    bool buffering = d.playing && d.loadingTrack;
#ifdef Q_OS_MACOS
    if (d.navTrack) {
        const auto state = d.navTrack->state();
        elapsed = state.elapsed;
        if (state.duration > 0.) duration = state.duration;
        buffering = d.playing && state.waiting;
    }
#endif
    const bool radio = bool(d.radio);
    return {{"inputSource", radio ? "radio" : "local"},
            {"status", QJsonObject{{"state", d.playing ? "play" : d.paused ? "pause" : "stop"},
                                  {"elapsed", elapsed}, {"duration", duration}, {"buffering", buffering}, {"playlistlength", d.queue.size()},
                                  {"volume", d.mixer == "none" ? -1 : d.volume}, {"repeat", d.repeatMode != "off"}, {"single", d.repeatMode == "song"},
                                  {"random", d.shuffle}, {"playbackError", d.radioError.isEmpty() ? d.problem : d.radioError}}},
            {"song", d.track}};
}

void Backend::advanceTrack(bool manual) {
    auto &d = *m_data;
    int next = !manual && d.repeatMode == "song" ? d.position : d.position + 1;
    if (manual && d.shuffle && d.queue.size() > 1) {
        next = (d.position + 1 + int(QUuid::createUuid().data4[0] % (d.queue.size() - 1))) % d.queue.size();
    }
    if (next >= d.queue.size() && d.repeatMode == "all") next = 0;
    if (next >= 0 && next < d.queue.size()) {
        play(next);
        return;
    }
    if (!d.shuffle && d.repeatMode == "off" && d.albumPosition >= 0) {
        Database db(m_index);
        while (++d.albumPosition < d.albumSequence.size()) {
            auto queue = orderedFiles(db.connection, "SELECT file FROM tracks WHERE album_id=? ORDER BY track,title,file",
                                      {d.albumSequence.at(d.albumPosition).toInt()});
            if (queue.isEmpty()) continue;
            d.queue = std::move(queue);
            play(0);
            return;
        }
        d.albumPosition = -1;
    }
    stop();
}

void Backend::stop() {
    auto &d = *m_data;
    ++m_navPlayGen;
    m_finishPlayback.stop();
    if (d.haveDevice) { ma_device_uninit(&d.device); d.haveDevice = false; }
    if (d.haveDecoder) { ma_decoder_uninit(&d.decoder); d.haveDecoder = false; }
#ifdef Q_OS_MACOS
    if (d.appleDecoder) { ExtAudioFileDispose(d.appleDecoder); d.appleDecoder = nullptr; }
    d.navTrack.reset();
    d.navStreamUrl.clear();
    d.navStarted = false;
#endif
    if (d.radio) {
        d.radio->cancelled.store(true, std::memory_order_release);
        d.radio.reset();
    }
#ifdef Q_OS_WIN
    if (d.mfReader) { d.mfReader->Release(); d.mfReader = nullptr; }
    d.mfBuffer.clear();
    d.mfOffset = 0;
#endif
    m_navTempAudio.reset();
    d.sampleRate = 0;
    d.channels = 0;
    d.playing = d.paused = false;
    d.loadingTrack = false;
    d.frames.store(0);
    d.eof.store(false);
    d.seconds = 0;
}

void Backend::play(int position, bool startPaused) {
    auto &d = *m_data;
    stop();
    d.problem.clear();
    d.position = position;
    d.track = {};
    const auto file = d.queue.value(position);
#ifdef Q_OS_MACOS
    if (file != d.preparedFile) clearPreparedTrack();
#endif
    {
        Database db(m_index);
        QSqlQuery tracks(db.connection);
        tracks.prepare(QString(joinedTracks) + " WHERE t.file=?");
        tracks.addBindValue(file);
        if (tracks.exec() && tracks.next()) d.track = song(tracks);
    }
    if (d.track.isEmpty()) {
        d.problem = "This song is unavailable in the library.";
        return;
    }
    const double fallbackDuration = d.track["duration"].toDouble();
    if (file.startsWith("navidrome:")) {
        if (m_navUrl.isEmpty() || m_navUser.isEmpty() || m_navPass.isEmpty()) {
            d.problem = "Navidrome is not configured.";
            return;
        }
        const QString songId = file.mid(10);
        const QString codec = d.track["codec"].toString().toLower();
        const QString ext = codec.isEmpty() ? QString("mp3") : codec;
        QUrl streamUrl = subsonicUrl(m_navUrl, m_navUser, m_navPass, "stream",
                                     {{"id", songId}, {"format", "raw"}});
#ifdef Q_OS_MACOS
        if (ext == "m4a" || ext == "mp3") {
            if (d.preparedTrack && !d.preparedTrack->failed()) {
                streamUrl = d.preparedStreamUrl;
                d.navTrack = std::move(d.preparedTrack);
                d.navTrack->setVolume(d.volume);
            } else {
                d.navTrack = std::make_unique<MacTrackPlayer>(streamUrl, d.volume, d.silent, d.eq);
            }
            clearPreparedTrack();
            d.navStreamUrl = streamUrl;
            d.seconds = fallbackDuration;
            d.playing = !startPaused;
            d.paused = startPaused;
            d.navStartup.start();
            if (!startPaused) {
                d.navTrack->play();
                m_finishPlayback.start();
            }
            return;
        }
#endif
        downloadNavidromeTrack(streamUrl, ext, fallbackDuration, startPaused);
        return;
    }
    if (file.startsWith("cloud:") && m_cloudSources) {
        QString err;
        const QUrl streamUrl = m_cloudSources->streamUrlForRef(file, err);
        if (!streamUrl.isValid()) {
            d.problem = err.isEmpty() ? "This cloud song is currently unavailable." : err;
            return;
        }
        const QString codec = d.track["codec"].toString().toLower();
        const QString ext = codec.isEmpty() ? QFileInfo(file).suffix().toLower() : codec;
#ifdef Q_OS_MACOS
        if (ext == "m4a" || ext == "mp3") {
            d.navTrack = std::make_unique<MacTrackPlayer>(streamUrl, d.volume, d.silent, d.eq);
            clearPreparedTrack();
            d.navStreamUrl = streamUrl;
            d.seconds = fallbackDuration;
            d.playing = !startPaused;
            d.paused = startPaused;
            d.navStartup.start();
            if (!startPaused) {
                d.navTrack->play();
                m_finishPlayback.start();
            }
            return;
        }
#endif
        downloadNavidromeTrack(streamUrl, ext, fallbackDuration, startPaused);
        return;
    }
    if (!QFileInfo(file).isFile()) {
        d.problem = "This song is unavailable in the selected music folder.";
        return;
    }
    playLocalFile(file, fallbackDuration, startPaused);
}

#ifdef Q_OS_MACOS
void Backend::clearPreparedTrack() {
    m_prepareExpiry.stop();
    m_data->preparedTrack.reset();
    m_data->preparedStreamUrl.clear();
    m_data->preparedFile.clear();
}

void Backend::prepareNavidromeTrack(const QJsonObject &candidate) {
    auto &d = *m_data;
    const auto requestedFile = candidate["file"].toString();
    const int albumId = textValue(candidate["albumId"]).toInt();
    if (m_navUrl.isEmpty() || m_navUser.isEmpty() || m_navPass.isEmpty() ||
        (albumId <= 0 && !requestedFile.startsWith("navidrome:"))) {
        clearPreparedTrack();
        return;
    }
    if (d.loadingTrack || (d.playing && d.navTrack && d.navTrack->state().waiting)) return;

    Database db(m_index);
    QSqlQuery track(db.connection);
    if (albumId > 0) {
        track.prepare("SELECT file,codec FROM tracks WHERE album_id=? ORDER BY track,title,file LIMIT 1");
        track.addBindValue(albumId);
    } else {
        track.prepare("SELECT file,codec FROM tracks WHERE file=?");
        track.addBindValue(requestedFile);
    }
    if (!track.exec() || !track.next()) {
        clearPreparedTrack();
        return;
    }
    const auto file = track.value(0).toString();
    if (file == d.preparedFile) return;
    clearPreparedTrack();
    const auto codec = track.value(1).toString();
    if (!file.startsWith("navidrome:") || (codec != "m4a" && codec != "mp3") ||
        (d.navTrack && file == d.track["file"].toString())) return;
    d.preparedFile = file;
    d.preparedStreamUrl = subsonicUrl(m_navUrl, m_navUser, m_navPass, "stream",
                                      {{"id", file.mid(10)}, {"format", "raw"}});
    d.preparedTrack = std::make_unique<MacTrackPlayer>(d.preparedStreamUrl, d.volume, d.silent, d.eq);
    m_prepareExpiry.start();
}
#endif

void Backend::downloadNavidromeTrack(const QUrl &streamUrl, const QString &extension, double duration, bool startPaused) {
    const auto temp = std::make_shared<QTemporaryDir>();
    if (!temp->isValid()) {
        stop();
        m_data->problem = "Could not create temporary storage for Navidrome audio.";
        return;
    }
    const auto safeExtension = audioExtensions.contains(extension) ? extension : QString("mp3");
    const auto tempFile = temp->filePath("track." + safeExtension);
    const auto generation = ++m_navPlayGen;
    m_data->playing = !startPaused;
    m_data->paused = startPaused;
    m_data->loadingTrack = true;
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this,
            [this, watcher, generation, temp, tempFile, duration] {
        const auto error = watcher->result();
        watcher->deleteLater();
        if (generation != m_navPlayGen.load()) return;
        m_data->loadingTrack = false;
        if (!error.isEmpty()) {
            stop();
            m_data->problem = error;
            return;
        }
        m_navTempAudio = temp;
        const bool paused = m_data->paused;
        m_data->playing = m_data->paused = false;
        playLocalFile(tempFile, duration, paused);
    });
    watcher->setFuture(QtConcurrent::run([streamUrl, temp, safeExtension]() -> QString {
        QString error;
        const auto bytes = httpGetBytes(streamUrl, 128 * 1024 * 1024, error);
        if (!error.isEmpty()) return error;
        if (bytes.isEmpty()) return "Navidrome stream returned no audio data.";
        QFile out(temp->filePath("track." + safeExtension));
        if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size())
            return "Could not buffer Navidrome audio stream.";
        return {};
    }));
}

void Backend::playLocalFile(const QString &file, double decodedSeconds, bool startPaused) {
    auto &d = *m_data;
#ifdef Q_OS_MACOS
    if (QFileInfo(file).suffix().compare("m4a", Qt::CaseInsensitive) == 0) {
        const auto url = QUrl::fromLocalFile(file).toCFURL();
        const auto opened = ExtAudioFileOpenURL(url, &d.appleDecoder);
        CFRelease(url);
        AudioStreamBasicDescription format{};
        UInt32 size = sizeof(format);
        if (opened != noErr ||
            ExtAudioFileGetProperty(d.appleDecoder, kExtAudioFileProperty_FileDataFormat, &size, &format) != noErr ||
            format.mSampleRate <= 0 || format.mChannelsPerFrame == 0) {
            stop();
            d.problem = "The selected M4A file could not be opened.";
            return;
        }
        d.channels = format.mChannelsPerFrame;
        d.sampleRate = ma_uint32(format.mSampleRate);
        AudioStreamBasicDescription pcm{};
        pcm.mSampleRate = format.mSampleRate;
        pcm.mFormatID = kAudioFormatLinearPCM;
        pcm.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
        pcm.mBytesPerPacket = pcm.mBytesPerFrame = d.channels * sizeof(float);
        pcm.mFramesPerPacket = 1;
        pcm.mChannelsPerFrame = d.channels;
        pcm.mBitsPerChannel = 8 * sizeof(float);
        if (ExtAudioFileSetProperty(d.appleDecoder, kExtAudioFileProperty_ClientDataFormat, sizeof(pcm), &pcm) != noErr) {
            stop();
            d.problem = "The selected M4A file could not be decoded.";
            return;
        }
        SInt64 frames = 0;
        size = sizeof(frames);
        if (ExtAudioFileGetProperty(d.appleDecoder, kExtAudioFileProperty_FileLengthFrames, &size, &frames) == noErr)
            decodedSeconds = double(frames) / d.sampleRate;
        startOutput(decodedSeconds, startPaused);
        return;
    }
#endif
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
    startOutput(decodedSeconds, startPaused);
}

void Backend::startOutput(double decodedSeconds, bool startPaused) {
    auto &d = *m_data;
    if (!d.openContext()) { stop(); d.problem = "Could not initialise the local sound system."; return; }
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
    if (d.eq) d.eq->resetState();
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
    if (startPaused) {
        d.playing = false;
        d.paused = true;
        return;
    }
    if (ma_device_start(&d.device) != MA_SUCCESS) {
        stop();
        d.problem = "Could not start the selected output device.";
        return;
    }
    d.playing = true;
    m_finishPlayback.start();
}
}
