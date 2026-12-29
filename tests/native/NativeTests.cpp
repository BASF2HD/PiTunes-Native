#include "audio/Equalizer.h"
#include "models/Domain.h"
#include "rendering/HardwareCapabilities.h"
#ifndef Q_OS_WIN
#include "rendering/GlShelf.h"
#endif
#ifdef PITUNES_LOCAL_BACKEND
#include "backend/Backend.h"
#include "backend/CloudSources.h"
#include <QDataStream>
#include <QDir>
#include <QLayout>
#include <QProcess>
#include <QSqlDatabase>
#include <QSqlQuery>
#endif
#include "models/LibraryModel.h"
#include "coverflow/CoverFlowWidget.h"
#include "ui/MainWindow.h"
#include "ui/MediaInfoPanel.h"
#include "ui/RadioDialog.h"
#include "ui/PerformanceMonitor.h"
#include "ui/SettingsDialog.h"
#include "ui/TouchKeyboard.h"
#include "boot/BootSplashLayout.h"
#include <QScrollArea>
#include <QSettings>
#include <QStandardItemModel>
#include "ui/TrackDrawer.h"
#include <QBuffer>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QListView>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QStyleOptionSlider>
#include <QTabBar>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QTemporaryDir>
#include <QDir>
#include <QLayout>
#include <QFile>
#include <QToolButton>
#include <QTouchEvent>
#include <QUrlQuery>
#include <QWheelEvent>
#include <algorithm>

using namespace PiTunes;

class HttpFixture : public QTcpServer {
public:
    struct Response {
        QByteArray body;
        int delay = 0;
        int status = 200;
        QByteArray headers;
        int firstChunk = 0;
        int tailDelay = 0;
    };
    std::function<Response(QByteArray)> respond;
    QList<QByteArray> requests;
    HttpFixture() {
        listen(QHostAddress::LocalHost, 0);
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (hasPendingConnections()) {
                auto *socket = nextPendingConnection(); auto data = std::make_shared<QByteArray>();
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                connect(socket, &QTcpSocket::readyRead, this, [this, socket, data] {
                    data->append(socket->readAll());
                    if (!data->contains("\r\n\r\n") || socket->property("responded").toBool()) return;
                    // Tests issue only GET or empty-body POST, except where the body is inspected after arrival.
                    const auto headers = data->left(data->indexOf("\r\n\r\n"));
                    int length = 0;
                    for (const auto &line : headers.split('\n'))
                        if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toInt();
                    if (data->size() < data->indexOf("\r\n\r\n") + 4 + length) return;
                    socket->setProperty("responded", true); requests.append(*data);
                    const auto response = respond ? respond(*data) : Response{"{}"};
                    QPointer<QTcpSocket> guard(socket);
                    QTimer::singleShot(response.delay, this, [this, guard, response] {
                        if (!guard) return;
                        guard->write("HTTP/1.1 " + QByteArray::number(response.status) + " OK\r\nContent-Length: "
                            + QByteArray::number(response.body.size()) + "\r\nConnection: close\r\n" + response.headers + "\r\n");
                        if (response.firstChunk > 0 && response.firstChunk < response.body.size()) {
                            guard->write(response.body.left(response.firstChunk));
                            QTimer::singleShot(response.tailDelay, this, [guard, tail = response.body.mid(response.firstChunk)] {
                                if (!guard) return;
                                guard->write(tail);
                                guard->disconnectFromHost();
                            });
                        } else {
                            guard->write(response.body);
                            guard->disconnectFromHost();
                        }
                    });
                });
            }
        });
    }
    QUrl url() const { return QUrl("http://127.0.0.1:" + QString::number(serverPort())); }
};

class NativeTests : public QObject {
    Q_OBJECT
    QTemporaryDir m_settings;
private slots:
    void graphicsPolicyUsesRendererEvidence() {
        QVERIFY(!isSoftwareGraphicsRenderer("Mesa DRI Intel 945GME"));
        QVERIFY(!isSoftwareGraphicsRenderer("Intel GMA 950"));
        QVERIFY(!isSoftwareGraphicsRenderer("V3D 4.2"));
        QVERIFY(!isSoftwareGraphicsRenderer("Mali-G52"));
        QVERIFY(isSoftwareGraphicsRenderer("llvmpipe (LLVM 15.0.6, 128 bits)"));
        QVERIFY(isSoftwareGraphicsRenderer("softpipe"));
        QVERIFY(isSoftwareGraphicsRenderer(""));
        const auto system = systemCapabilities();
        QVERIFY(!system["cpuArchitecture"].toString().isEmpty());
        QVERIFY(system["logicalProcessors"].toInt() != 0);
    }

    void initTestCase() {
        QVERIFY(m_settings.isValid());
        QCoreApplication::setOrganizationName("PiTunes Native Tests");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, m_settings.path());
        QApplication::setStyle("Fusion");
    }
#ifdef PITUNES_LOCAL_BACKEND
    void standaloneIndexesAndDecodesWithoutAnAppliance() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("music");
        QVERIFY(QDir().mkpath(QDir(root).filePath("Test Album")));
        const auto path = QDir(root).filePath("Test Album/Test Track.wav");
        QFile wav(path);
        QVERIFY(wav.open(QIODevice::WriteOnly));
        QDataStream out(&wav);
        out.setByteOrder(QDataStream::LittleEndian);
        const quint32 frames = 48000 * 2, bytes = frames * 4;
        out.writeRawData("RIFF", 4); out << quint32(bytes + 36); out.writeRawData("WAVEfmt ", 8);
        out << quint32(16) << quint16(1) << quint16(2) << quint32(48000) << quint32(192000) << quint16(4) << quint16(16);
        out.writeRawData("data", 4); out << bytes;
        QCOMPARE(wav.write(QByteArray(bytes, '\0')), qint64(bytes));
        wav.close();

        Backend backend(root, nullptr, temp.filePath("index.sqlite"), true);
        QSignalSpy indexed(&backend, &Backend::libraryChanged);
        ApiClient api(QUrl("http://127.0.0.1:8080"));
        api.setLocalDispatch(backend.transport());
        QTRY_COMPARE(indexed.count(), 1);
        QJsonObject page;
        api.get("/api/library/albums", [&](QJsonObject result, QString error) {
            QVERIFY2(error.isEmpty(), qPrintable(error));
            page = result;
        });
        QTRY_COMPARE(page["total"].toInt(), 1);
        const auto album = page["albums"].toArray().first().toObject();
        QCOMPARE(album["title"].toString(), QString("Test Album"));
        QJsonObject tracks;
        api.get(QString("/api/library/album/%1/tracks").arg(album["id"].toInt()),
                [&](QJsonObject result, QString error) {
            QVERIFY2(error.isEmpty(), qPrintable(error));
            tracks = result;
        });
        QTRY_COMPARE(tracks["tracks"].toArray().size(), 1);
        const auto trackId = tracks["tracks"].toArray().first().toObject()["file"].toString();
        const auto request = [](Backend &target, const QString &path, const QJsonObject *body = nullptr) {
            QJsonObject response;
            target.transport()(QUrl("http://127.0.0.1" + path), body != nullptr,
                body ? QJsonDocument(*body).toJson() : QByteArray(),
                [&](QByteArray payload, QString) { response = QJsonDocument::fromJson(payload).object(); });
            return response;
        };
        const QJsonObject favourite{{"trackId", trackId}, {"starred", true}};
        const QJsonObject favouriteAlbum{{"albumId", album["id"]}, {"starred", true}};
        const QJsonObject playlist{{"name", "Road trip"}, {"trackIds", QJsonArray{trackId}}};
        const QJsonObject station{{"name", "Test station"}, {"streamUrl", "http://example.invalid/live.mp3"}};
        QVERIFY(request(backend, "/api/library/favourites", &favourite)["ok"].toBool());
        QVERIFY(request(backend, "/api/library/favourites", &favouriteAlbum)["ok"].toBool());
        const auto created = request(backend, "/api/library/playlists", &playlist)["playlist"].toObject();
        QVERIFY(!created["id"].toString().isEmpty());
        QVERIFY(request(backend, "/api/library/radio/stations", &station)["ok"].toBool());
        {
            Backend reopened(root, nullptr, temp.filePath("index.sqlite"), true);
            QCOMPARE(request(reopened, "/api/library/playlists")["playlists"].toArray().size(), 1);
            const auto route = "/api/library/playlists/" + created["id"].toString() + "/tracks";
            QCOMPARE(request(reopened, route)["tracks"].toArray().first().toObject()["file"].toString(), trackId);
            QCOMPARE(request(reopened, "/api/library/starred/tracks")["tracks"].toArray().size(), 1);
            const auto favouriteCount = request(reopened, "/api/library/starred/tracks?limit=0");
            QCOMPARE(favouriteCount["total"].toInt(), 1);
            QVERIFY(favouriteCount["tracks"].toArray().isEmpty());
            QCOMPARE(request(reopened, "/api/library/albums?filter=favourites")["albums"].toArray().size(), 1);
            QCOMPARE(request(reopened, "/api/library/artists")["artists"].toArray().size(), 1);
            const auto saved = request(reopened, "/api/library/radio")["stations"].toArray();
            QCOMPARE(saved.size(), 1);
            QCOMPARE(saved.first().toObject()["name"].toString(), QString("Test station"));
        }
#ifdef Q_OS_WIN
        HttpFixture stationServer;
        QFile localAudio(path);
        QVERIFY(localAudio.open(QIODevice::ReadOnly));
        const auto streamBytes = localAudio.readAll();
        stationServer.respond = [streamBytes](const QByteArray &) { return HttpFixture::Response{streamBytes}; };
        const QJsonObject playStation{{"name", "Loopback radio"}, {"url", stationServer.url().toString() + "/audio.wav"}};
        QCOMPARE(request(backend, "/api/player/radio/play", &playStation)["inputSource"].toString(), QString("radio"));
        QTRY_COMPARE_WITH_TIMEOUT(request(backend, "/api/player/state")["status"].toObject()["state"].toString(),
                                  QString("play"), 10000);
        const QJsonObject stop;
        QCOMPARE(request(backend, "/api/player/stop", &stop)["status"].toObject()["state"].toString(), QString("stop"));
#endif
        QJsonObject playback;
        api.post("/api/player/play", {{"file", tracks["tracks"].toArray().first().toObject()["file"]}},
                 [&](QJsonObject result, QString error) {
            QVERIFY2(error.isEmpty(), qPrintable(error));
            playback = result;
        });
        QTRY_COMPARE(playback["status"].toObject()["state"].toString(), QString("play"));
        QCOMPARE(playback["status"].toObject()["duration"].toDouble(), 2.);
    }

    void standaloneAdvancesInTheOriginalPlaybackScope() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto music = temp.filePath("music");
        const auto writeWav = [](const QString &path, int milliseconds) {
            QFile wav(path);
            if (!wav.open(QIODevice::WriteOnly)) return false;
            QDataStream out(&wav);
            out.setByteOrder(QDataStream::LittleEndian);
            const quint32 bytes = 48 * milliseconds * 4;
            out.writeRawData("RIFF", 4); out << quint32(bytes + 36); out.writeRawData("WAVEfmt ", 8);
            out << quint32(16) << quint16(1) << quint16(2) << quint32(48000) << quint32(192000) << quint16(4) << quint16(16);
            out.writeRawData("data", 4); out << bytes;
            return wav.write(QByteArray(bytes, '\0')) == bytes;
        };
        for (const QString name : {"A", "B", "C"}) QVERIFY(QDir().mkpath(music + "/" + name));
        const QString prefix = music + "/A/1.wav";
        QString last = music + "/A/2.wav";
        const QString outside = music + "/B/3.wav";
        const QString following = music + "/C/4.wav";
        QVERIFY(writeWav(prefix, 1200));
        QVERIFY(writeWav(outside, 1500));
        QVERIFY(writeWav(following, 1500));
#ifdef Q_OS_MACOS
        const QString pcm = temp.filePath("aac-source.wav");
        QVERIFY(writeWav(pcm, 550));
        last = music + "/A/2.m4a";
        QCOMPARE(QProcess::execute("/usr/bin/afconvert", {"-f", "m4af", "-d", "aac", "-b", "64000", pcm, last}), 0);
#else
        QVERIFY(writeWav(last, 550));
#endif
        const auto index = temp.filePath("index.sqlite");
        Backend backend(music, nullptr, index, true);
        QSignalSpy indexed(&backend, &Backend::libraryChanged);
        QTRY_COMPARE(indexed.count(), 1);
        const QString fixture = "album-continuation-fixture";
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", fixture);
            db.setDatabaseName(index);
            QVERIFY(db.open());
            QSqlQuery update(db);
            QVERIFY(update.exec("UPDATE albums SET artist='Selected artist', year=2024"));
            QVERIFY(update.exec("UPDATE albums SET artist='Outside artist', year=2025 WHERE title='B'"));
        }
        QSqlDatabase::removeDatabase(fixture);

        const auto request = [&backend](const QString &path, const QJsonObject *body = nullptr) {
            QJsonObject result;
            backend.transport()(QUrl("http://127.0.0.1" + path), body != nullptr,
                body ? QJsonDocument(*body).toJson() : QByteArray(),
                [&](QByteArray bytes, QString) { result = QJsonDocument::fromJson(bytes).object(); });
            return result;
        };
        const QJsonObject empty;
        const auto albums = request("/api/library/albums?sort=title")["albums"].toArray();
        QCOMPARE(albums.size(), 3);
        const auto albumId = albums.first().toObject().value("id");
        const auto current = [&] { return request("/api/player/state")["song"].toObject()["file"].toString(); };
        const auto playFromEnd = [&](const QString &filter) {
            const QJsonObject body{{"file", last}, {"albumId", albumId}, {"queue", QJsonArray{prefix, last}},
                                   {"continuous", true}, {"browseContext", QJsonObject{
                                       {"albumFilter", filter}, {"albumBrowseSort", "title"}}}};
            const auto result = request("/api/player/play", &body);
            QCOMPARE(result["status"].toObject()["state"].toString(), QString("play"));
            QCOMPARE(current(), last);
        };
        playFromEnd({});
        request("/api/player/next", &empty);
        QCOMPARE(current(), outside);
        playFromEnd("artist:Selected artist");
        request("/api/player/next", &empty);
        QCOMPARE(current(), following);
        playFromEnd("year:2024");
        QTRY_COMPARE(current(), following);

        const QJsonObject wholeLibrary{{"file", last}, {"queue", QJsonArray{last}}, {"continuous", false},
            {"browseContext", QJsonObject{{"trackShelf", "library"}, {"songBrowseSort", "title"}}}};
        QCOMPARE(request("/api/player/play", &wholeLibrary)["status"].toObject()["playlistlength"].toInt(), 4);
        request("/api/player/next", &empty);
        QCOMPARE(current(), outside);

        const QJsonObject explicitQueue{{"file", last}, {"queue", QJsonArray{last, following}}, {"continuous", false}};
        request("/api/player/play", &explicitQueue);
        request("/api/player/next", &empty);
        QCOMPARE(current(), following);
        const auto ended = request("/api/player/next", &empty);
        QCOMPARE(ended["status"].toObject()["state"].toString(), QString("stop"));
    }

    void standaloneNavidromeReportsFetchProgressAndKeepsLibraryOnFailure() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        HttpFixture server;
        bool failDetail = false;
        QImage cover(640, 640, QImage::Format_RGB32);
        cover.fill(Qt::darkRed);
        QByteArray artwork;
        QBuffer artworkBuffer(&artwork);
        QVERIFY(artworkBuffer.open(QIODevice::WriteOnly));
        QVERIFY(cover.save(&artworkBuffer, "JPEG"));
        server.respond = [&failDetail, &artwork](const QByteArray &request) -> HttpFixture::Response {
            const auto url = QUrl::fromEncoded(request.split(' ').value(1));
            if (url.path() == "/rest/getCoverArt") return {artwork};
            if (url.path() == "/rest/getAlbumList2") {
                return {R"({"subsonic-response":{"status":"ok","albumList2":{"album":[{"id":"slow"},{"id":"fast"}]}}})"};
            }
            if (url.path() == "/rest/getAlbum") {
                if (QUrlQuery(url).queryItemValue("id") == "slow") {
                    if (failDetail) return {"{}", 0, 503};
                    return {R"({"subsonic-response":{"status":"ok","album":{"name":"First","song":[{"id":"one"}]}}})", 700};
                }
                return {R"({"subsonic-response":{"status":"ok","album":{"name":"Second","song":[{"id":"two"}]}}})"};
            }
            return {R"({"subsonic-response":{"status":"ok"}})"};
        };
        Backend backend(temp.path(), nullptr, temp.filePath("index.sqlite"), true);
        ApiClient api(server.url());
        api.setLocalDispatch(backend.transport());
        const auto status = [&backend] {
            QJsonObject result;
            backend.transport()(QUrl("http://127.0.0.1/api/navidrome/status"), false, {},
                [&](QByteArray bytes, QString) { result = QJsonDocument::fromJson(bytes).object(); });
            return result;
        };
        QJsonObject connected;
        api.post("/api/navidrome/connect", {{"url", server.url().toString()}, {"username", "test"}, {"password", "test"}},
            [&](QJsonObject result, QString error) {
                QVERIFY2(error.isEmpty(), qPrintable(error));
                connected = result;
            });
        QTRY_VERIFY(connected["connected"].toBool());
        QTRY_COMPARE(status()["albumsFetched"].toInt(), 1);
        QCOMPARE(status()["albumsToFetch"].toInt(), 2);
        QCOMPARE(status()["albumCount"].toInt(), 0);
        QTRY_COMPARE(status()["albumCount"].toInt(), 2);
        QTRY_VERIFY(!status()["syncing"].toBool());
        QCOMPARE(status()["trackCount"].toInt(), 2);
        const auto caps = systemCapabilities();
        const int display = recommendedArtworkTierPx(caps);
        const int warmSize = display >= 600 ? display : recommendedMicroThumbnailPx(caps);
        QDir warmed(temp.filePath(QString("art-cache/%1").arg(warmSize)));
        QTRY_COMPARE(warmed.entryList({"navidrome-*.jpg"}, QDir::Files).size(), 2);
        const auto sample = QImage(warmed.filePath(warmed.entryList({"navidrome-*.jpg"}, QDir::Files).first()));
        QCOMPARE(sample.size(), QSize(warmSize, warmSize));

        failDetail = true;
        api.post("/api/navidrome/sync", {}, [](QJsonObject, QString error) {
            QVERIFY2(error.isEmpty(), qPrintable(error));
        });
        QTRY_VERIFY(status()["error"].toString().contains("Could not fetch Navidrome album details"));
        QCOMPARE(status()["albumCount"].toInt(), 2);
        QCOMPARE(status()["trackCount"].toInt(), 2);
    }
#ifdef Q_OS_MACOS
    void standaloneMacStartsNavidromeBeforeTheDownloadFinishes() {
        if (QGuiApplication::platformName() != "cocoa") QSKIP("AVFoundation playback requires the Cocoa event loop.");
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QFile pcm(temp.filePath("input.wav"));
        QVERIFY(pcm.open(QIODevice::WriteOnly));
        QDataStream wav(&pcm);
        wav.setByteOrder(QDataStream::LittleEndian);
        const quint32 dataBytes = 18 * 48000 * 4;
        wav.writeRawData("RIFF", 4); wav << quint32(dataBytes + 36); wav.writeRawData("WAVEfmt ", 8);
        wav << quint32(16) << quint16(1) << quint16(2) << quint32(48000) << quint32(192000) << quint16(4) << quint16(16);
        wav.writeRawData("data", 4); wav << dataBytes;
        QByteArray noise(dataBytes, '\0');
        QRandomGenerator generator(42);
        for (auto &sample : noise) sample = char(generator.generate() & 0xff);
        QCOMPARE(pcm.write(noise), qint64(dataBytes));
        pcm.close();
        QFile m4a(temp.filePath("test.m4a"));
        QCOMPARE(QProcess::execute("/usr/bin/afconvert", {"-f", "m4af", "-d", "aac", "-b", "128000", pcm.fileName(), m4a.fileName()}), 0);
        QVERIFY(m4a.open(QIODevice::ReadOnly));
        const auto audio = m4a.readAll();
        const int firstChunk = 96 * 1024;
        QVERIFY(audio.size() > firstChunk);

        HttpFixture server;
        const int slowTailMs = 4500;
        server.respond = [&](const QByteArray &request) -> HttpFixture::Response {
            const auto url = QUrl::fromEncoded(request.split(' ').value(1));
            if (url.path() == "/rest/getAlbumList2") {
                return {R"({"subsonic-response":{"status":"ok","albumList2":{"album":[{"id":"sample"}]}}})"};
            }
            if (url.path() == "/rest/getAlbum") {
                return {R"({"subsonic-response":{"status":"ok","album":{"name":"Sample","song":[
                    {"id":"first","title":"First","suffix":"m4a","duration":18},
                    {"id":"second","title":"Second","suffix":"m4a","duration":18},
                    {"id":"third","title":"Third","suffix":"m4a","duration":18}]}}})"};
            }
            if (url.path() != "/rest/stream") return {R"({"subsonic-response":{"status":"ok"}})"};

            int start = 0;
            int last = audio.size() - 1;
            QByteArray headers = "Content-Type: audio/mp4\r\nAccept-Ranges: bytes\r\n";
            int status = 200;
            for (const auto &line : request.split('\n')) {
                if (!line.toLower().startsWith("range: bytes=")) continue;
                const auto bounds = line.mid(sizeof("range: bytes=") - 1).trimmed().split('-');
                start = bounds.value(0).toInt();
                if (!bounds.value(1).isEmpty()) last = qMin(last, bounds.value(1).toInt());
                status = 206;
                headers += "Content-Range: bytes " + QByteArray::number(start) + '-' + QByteArray::number(last)
                    + '/' + QByteArray::number(audio.size()) + "\r\n";
                break;
            }
            return {audio.mid(start, last - start + 1), 0, status, headers, firstChunk, slowTailMs};
        };
        Backend backend(temp.path(), nullptr, temp.filePath("index.sqlite"), true);
        ApiClient api(server.url());
        api.setLocalDispatch(backend.transport());
        const auto request = [&](const QString &path, const QJsonObject *body = nullptr) {
            QJsonObject result;
            backend.transport()(server.url().resolved(QUrl(path)), body != nullptr,
                body ? QJsonDocument(*body).toJson() : QByteArray(),
                [&](QByteArray bytes, QString) { result = QJsonDocument::fromJson(bytes).object(); });
            return result;
        };
        const auto status = [&] { return request("/api/player/state")["status"].toObject(); };
        bool connected = false;
        api.post("/api/navidrome/connect", {{"url", server.url().toString()}, {"username", "test"}, {"password", "test"}},
            [&](QJsonObject result, QString error) {
                QVERIFY2(error.isEmpty(), qPrintable(error));
                connected = result["connected"].toBool();
            });
        QTRY_VERIFY(connected);
        QTRY_COMPARE(request("/api/navidrome/status")["trackCount"].toInt(), 3);
        const auto streamSalts = [&] {
            QSet<QString> salts;
            for (const auto &entry : server.requests) {
                const auto url = QUrl::fromEncoded(entry.split(' ').value(1));
                const QUrlQuery args(url);
                if (url.path() == "/rest/stream" && args.queryItemValue("id") == "first")
                    salts.insert(args.queryItemValue("s"));
            }
            return salts;
        };
        const QJsonObject candidate{{"file", "navidrome:first"}};
        QVERIFY(request("/api/player/prepare", &candidate)["ok"].toBool());
        QTRY_COMPARE(streamSalts().size(), 1);
        QCOMPARE(status()["state"].toString(), QString("stop"));
        QCOMPARE(status()["playlistlength"].toInt(), 0);
        const QJsonObject play{{"file", "navidrome:first"},
            {"queue", QJsonArray{"navidrome:first", "navidrome:second", "navidrome:third"}}};
        QCOMPARE(request("/api/player/play", &play)["status"].toObject()["state"].toString(), QString("play"));
        QElapsedTimer startup;
        startup.start();
        QTRY_VERIFY_WITH_TIMEOUT(status()["elapsed"].toDouble() > 0.1, 3500);
        QVERIFY(startup.elapsed() < slowTailMs);
        QCOMPARE(streamSalts().size(), 1);
        qInfo() << "Navidrome M4A playback reached 100 ms after" << startup.elapsed() << "ms";
        QVERIFY(!status()["buffering"].toBool());

        const QJsonObject empty;
        QCOMPARE(request("/api/player/pause", &empty)["status"].toObject()["state"].toString(), QString("pause"));
        const QJsonObject seek{{"seconds", 2.0}};
        QVERIFY(request("/api/player/seek", &seek)["status"].isObject());
        QTRY_VERIFY(status()["elapsed"].toDouble() > 1.9);
        QCOMPARE(request("/api/player/play", &empty)["status"].toObject()["state"].toString(), QString("play"));
        QTRY_VERIFY(status()["elapsed"].toDouble() > 2.1);
        QCOMPARE(request("/api/player/next", &empty)["song"].toObject()["file"].toString(), QString("navidrome:second"));
        QTRY_VERIFY_WITH_TIMEOUT(status()["elapsed"].toDouble() > 0.1, 3500);
        const QJsonObject seekNearEnd{{"seconds", 17.4}};
        QVERIFY(request("/api/player/seek", &seekNearEnd)["status"].isObject());
        QTRY_COMPARE_WITH_TIMEOUT(request("/api/player/state")["song"].toObject()["file"].toString(),
                                  QString("navidrome:third"), 7000);
        QCOMPARE(request("/api/player/stop", &empty)["status"].toObject()["state"].toString(), QString("stop"));
    }
#endif
#endif
    void callbackCanDestroyItsApiClient() {
        HttpFixture server; auto *api = new ApiClient(server.url()); QPointer<ApiClient> guard(api);
        bool done = false;
        api->get("/api/test", [&](QJsonObject, QString error) { QVERIFY(error.isEmpty()); delete api; done = true; });
        QTRY_VERIFY(done); QVERIFY(guard.isNull());
    }
    void navigatingCancelsAPendingAlbumDrawer() {
        HttpFixture server;
        server.respond = [](QByteArray request) {
            if (request.startsWith("GET /api/library/albums")) return HttpFixture::Response{
                "{\"albums\":[{\"id\":\"1\",\"title\":\"First\"},{\"id\":\"2\",\"title\":\"Second\"}],\"total\":2}"};
            if (request.startsWith("GET /api/library/album/")) return HttpFixture::Response{
                "{\"tracks\":[{\"file\":\"first/song.flac\",\"title\":\"Old result\"}]}", 150};
            return HttpFixture::Response{"{}"};
        };
        MainWindow window(server.url()); window.show();
        auto *library = window.findChild<LibraryModel *>(); QVERIFY(library); QTRY_COMPARE(library->rowCount(), 2);
        QTest::keyClick(window.coverFlow(), Qt::Key_Return);
        const auto requestedAlbum = [&server] {
            for (const auto &request : server.requests) if (request.startsWith("GET /api/library/album/")) return true;
            return false;
        };
        QTRY_VERIFY(requestedAlbum());
        window.coverFlow()->select(1, false); QTest::qWait(220);
        QVERIFY(!window.findChild<TrackDrawer *>());
    }
    void clickingPlaybackSeekSendsTheClickedTimeAndMuteRestoresVolume() {
        HttpFixture server;
        int volume = 61;
        QList<int> volumes, seeks;
        server.respond = [&](const QByteArray &request) {
            const auto body = QJsonDocument::fromJson(request.mid(request.indexOf("\r\n\r\n") + 4)).object();
            if (request.startsWith("POST /api/player/seek ")) seeks.append(body["seconds"].toInt());
            if (request.startsWith("POST /api/player/volume ")) {
                volume = body["volume"].toInt();
                volumes.append(volume);
            }
            return HttpFixture::Response{QJsonDocument(QJsonObject{{"status", QJsonObject{
                {"state", "pause"}, {"duration", 400}, {"elapsed", 8}, {"volume", volume}}}}).toJson()};
        };
        MainWindow window(server.url());
        window.resize(1280, 680);
        window.show();
        QSlider *seek = nullptr;
        for (auto *slider : window.findChildren<QSlider *>())
            if (slider->accessibleName() == "Playback position") seek = slider;
        QVERIFY(seek);
        QTRY_COMPARE(seek->maximum(), 400);
        QCOMPARE(seek->width(), qBound(120, qRound(window.coverFlow()->centreCoverRect().width() * 0.58), 260));
        const auto coverCentre = window.coverFlow()->mapToGlobal(window.coverFlow()->centreCoverRect().center()).x();
        QVERIFY(qAbs(seek->mapToGlobal(seek->rect().center()).x() - coverCentre) <= 1);
        QCOMPARE(seek->height(), 24);
        QTest::mouseClick(seek, Qt::LeftButton, Qt::NoModifier, seek->rect().center());
        QTRY_COMPARE(seeks.size(), 1);
        QVERIFY(qAbs(seeks[0] - 200) <= 2);
        QToolButton *mute = nullptr;
        for (auto *button : window.findChildren<QToolButton *>())
            if (button->accessibleName() == "Mute") mute = button;
        QVERIFY(mute);
        mute->click();
        QTRY_COMPARE(mute->accessibleName(), QString("Unmute"));
        mute->click();
        QTRY_COMPARE(mute->accessibleName(), QString("Mute"));
        QCOMPARE(volumes, QList<int>({0, 61}));
    }
    void captionFollowsTheCentredAlbumWhileBrowsing() {
        HttpFixture server;
        server.respond = [](const QByteArray &request) {
            if (request.startsWith("GET /api/library/albums")) {
                return HttpFixture::Response{R"({"albums":[{"id":1,"title":"Playing album"},{"id":2,"title":"Browsing album","albumArtist":"Album artist","year":1992}],"total":2})"};
            }
            return HttpFixture::Response{R"json({"status":{"state":"play"},"song":{"file":"record/song.flac",
                "Title":"The song","Artist":"The singer","Album":"Playing album (1983)","year":"1983","albumId":1}})json"};
        };
        MainWindow window(server.url());
        window.show();
        auto *flow = window.coverFlow();
        QTRY_COMPARE(flow->visibleCoverCount(), 2);
        const QString caption = "The song\nThe singer\nPlaying album | 1983";
        QTRY_COMPARE(flow->accessibleDescription(), caption);
        flow->select(1);
        QTRY_COMPARE(flow->accessibleDescription(), QString("Browsing album\nAlbum artist | 1992"));
        flow->select(0, false);
        QCOMPARE(flow->accessibleDescription(), caption);
    }
    void searchOverlayKeepsTheStageAndTransportInPlace() {
        HttpFixture server;
        MainWindow window(server.url(), true);
        window.resize(800, 480);
        window.show();
        auto *flow = window.coverFlow();
        auto *transport = window.findChild<QFrame *>("transportPanel");
        auto *panel = window.findChild<QFrame *>("librarySearchPanel");
        QVERIFY(transport); QVERIFY(panel);
        QTest::qWait(30);
        const auto originalStage = flow->geometry();
        const auto originalCover = flow->centreCoverRect();
        const auto originalTransport = transport->geometry();
        QToolButton *search = nullptr;
        for (auto *button : window.findChildren<QToolButton *>()) {
            if (button->accessibleName() == "Open search") search = button;
        }
        QVERIFY(search);
        QTest::mouseClick(search, Qt::LeftButton);
        QTRY_VERIFY(panel->isVisible());
        QCOMPARE(panel->parentWidget(), flow);
        for (auto *button : panel->findChildren<QPushButton *>()) {
            if (button->accessibleName() == "Open search keyboard") QTest::mouseClick(button, Qt::LeftButton);
        }
        QCoreApplication::processEvents();
        QCOMPARE(flow->geometry(), originalStage);
        QCOMPARE(flow->centreCoverRect(), originalCover);
        QCOMPARE(transport->geometry(), originalTransport);
        QTest::mouseClick(search, Qt::LeftButton);
        QVERIFY(!panel->isVisible());
        QCOMPARE(flow->geometry(), originalStage);
    }
    void browseButtonsHaveContextMenus() {
        HttpFixture server;
        MainWindow window(server.url(), true);
        window.resize(1280, 680);
        window.show();
        const QMap<QString, QString> items{
            {"Albums", "Favourite"}, {"Songs", "Group by album"}, {"Artists", "Browse artists"},
            {"Playlists", "Playlist order"}, {"More", "Genres"}, {"Settings", "Font"}
        };
        int found = 0;
        QVector<int> centres;
        for (auto *button : window.findChildren<QToolButton *>()) {
            const auto expected = items.value(button->accessibleName());
            if (expected.isEmpty()) continue;
            ++found;
            centres.append(button->mapTo(&window, button->rect().center()).x());
            QTest::mouseClick(button, Qt::LeftButton);
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QVERIFY(menu);
            QCOMPARE(menu->accessibleName(), button->accessibleName() + " menu");
            bool present = false;
            QAction *iconAction = nullptr;
            for (auto *action : menu->actions()) {
                present |= action->text() == expected;
                if (!action->icon().isNull()) {
                    QVERIFY(action->isIconVisibleInMenu());
                    if (!iconAction && !action->text().isEmpty()) iconAction = action;
                }
            }
            QVERIFY(present);
            if (button->accessibleName() == "More") {
                QVERIFY(iconAction != nullptr);
                const QRect rowRect = menu->actionGeometry(iconAction);
                const QImage rendered = menu->grab().toImage().convertToFormat(QImage::Format_ARGB32);
                const qreal dpr = rendered.devicePixelRatio();
                int brightIconPixels = 0;
                const int x0 = qMax(0, qRound((rowRect.left() + 2) * dpr));
                const int x1 = qMin(rendered.width(), qRound((rowRect.left() + 24) * dpr));
                const int y0 = qMax(0, qRound(rowRect.top() * dpr));
                const int y1 = qMin(rendered.height(), qRound(rowRect.bottom() * dpr));
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x)
                        if (qGray(rendered.pixel(x, y)) > 140) ++brightIconPixels;
                QVERIFY2(brightIconPixels >= 10, "More menu action icon must render visibly");
            }
            menu->hide();
        }
        QCOMPARE(found, items.size());
        const auto horizontal = std::minmax_element(centres.cbegin(), centres.cend());
        QVERIFY(*horizontal.second - *horizontal.first < 520);
        QVERIFY(qAbs((*horizontal.second + *horizontal.first) / 2 - window.width() / 2) < 5);
    }
    void browsePopupHandsOffTheClickToTheNextMenu() {
        HttpFixture server;
        MainWindow window(server.url(), true);
        window.resize(1000, 600);
        window.show();
        QHash<QString, QToolButton *> buttons;
        for (auto *button : window.findChildren<QToolButton *>("browseTab")) buttons.insert(button->accessibleName(), button);
        QVERIFY(buttons.contains("Albums"));
        QTest::mouseClick(buttons["Albums"], Qt::LeftButton);
        for (const QString name : {"Songs", "Artists", "Playlists", "More", "Settings", "Albums"}) {
            QVERIFY(buttons.contains(name));
            auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QVERIFY(popup);
            const auto *button = buttons.value(name);
            const auto global = button->mapToGlobal(button->rect().center());
            const auto local = popup->mapFromGlobal(global);
            QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(popup, &press);
            QCoreApplication::sendEvent(popup, &release);
            auto *next = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QVERIFY(next && next != popup);
            QCOMPARE(next->accessibleName(), name + " menu");
        }
        QApplication::activePopupWidget()->hide();
    }
    void browseMenuHeadersCountTheSelectedScope() {
        HttpFixture server;
        server.respond = [](const QByteArray &request) -> HttpFixture::Response {
            const auto url = QUrl::fromEncoded(request.split(' ').value(1));
            const QUrlQuery query(url);
            const auto path = url.path();
            if (path == "/api/library/albums") {
                const auto filter = query.queryItemValue("filter");
                if (filter == "favourite") return {R"({"albums":[{"id":2,"title":"Favourite"}],"total":3})"};
                return {R"({"albums":[{"id":1,"title":"Album"}],"total":1692})"};
            }
            if (path == "/api/library/tracks") return {R"({"tracks":[{"file":"track.flac"}],"total":9345})"};
            if (path == "/api/library/starred/tracks") {
                if (query.queryItemValue("limit") == "0") return {R"({"total":0})"};
                return {R"({"tracks":[]})"};
            }
            if (path == "/api/library/artists") return {R"({"artists":[{"name":"First"},{"name":"Second"}]})"};
            if (path == "/api/library/playlists") return {R"({"playlists":[{"id":"selected"}],"total":0})"};
            if (path == "/api/library/radio") return {
                "{\"stations\":[{\"id\":\"radio\",\"name\":\"Radio\",\"url\":\"https://example.invalid/live\"}]}"};
            return {"{}"};
        };
        MainWindow window(server.url());
        window.resize(800, 480);
        window.show();
        QHash<QString, QToolButton *> buttons;
        for (auto *button : window.findChildren<QToolButton *>("browseTab")) buttons.insert(button->accessibleName(), button);
        const auto open = [&buttons](const QString &name) {
            QTest::mouseClick(buttons.value(name), Qt::LeftButton);
            return qobject_cast<QMenu *>(QApplication::activePopupWidget());
        };
        const auto choose = [](QMenu *menu, const QString &text) {
            for (auto *action : menu->actions()) {
                if (action->text() != text) continue;
                menu->hide();
                action->trigger();
                return true;
            }
            return false;
        };
        auto *menu = open("Albums");
        QVERIFY(menu);
        for (auto *rowBtn : menu->findChildren<QPushButton *>("menuOptionRow")) {
            QVERIFY2(rowBtn->width() >= rowBtn->sizeHint().width(),
                     qPrintable(QString("Menu option '%1' clipped: %2 < %3")
                                    .arg(rowBtn->accessibleName()).arg(rowBtn->width()).arg(rowBtn->sizeHint().width())));
            for (auto *lbl : rowBtn->findChildren<QLabel *>()) {
                if (!lbl->text().isEmpty()) {
                    QVERIFY2(lbl->width() >= lbl->sizeHint().width(),
                             qPrintable(QString("Menu label '%1' clipped: %2 < %3")
                                            .arg(lbl->text()).arg(lbl->width()).arg(lbl->sizeHint().width())));
                }
            }
        }
        auto *count = menu->findChild<QLabel *>("browseMenuCount");
        QVERIFY(count);
        QTRY_COMPARE(count->text(), QLocale().toString(1692));
        QVERIFY(menu->rect().contains(QRect(count->mapTo(menu, QPoint()), count->size())));
        QVERIFY(choose(menu, "Favourite"));
        QCOMPARE(open("Albums"), menu);
        QTRY_COMPARE(count->text(), QString("3"));
        menu->hide();

        menu = open("Songs");
        QVERIFY(menu);
        count = menu->findChild<QLabel *>("browseMenuCount");
        QVERIFY(count);
        QTRY_COMPARE(count->text(), QLocale().toString(9345));
        QVERIFY(choose(menu, "Group by album"));
        QCOMPARE(open("Songs"), menu);
        QTRY_COMPARE(count->text(), QLocale().toString(9345));
        QVERIFY(choose(menu, "Favourite"));
        QCOMPARE(open("Songs"), menu);
        QTRY_COMPARE(count->text(), QString("0"));
        menu->hide();

        const QVector<QPair<QString, QString>> otherMenus = {{"Artists", "2"}, {"Playlists", "1"}, {"More", "—"}};
        for (const auto &item : otherMenus) {
            menu = open(item.first);
            QVERIFY(menu);
            count = menu->findChild<QLabel *>("browseMenuCount");
            QVERIFY(count);
            QTRY_COMPARE(count->text(), item.second);
            if (item.first != "More") menu->hide();
        }
        QVERIFY(choose(menu, "Saved stations"));
        QCOMPARE(open("More"), menu);
        QTRY_COMPARE(count->text(), QString("1"));
        menu->hide();

        menu = open("Settings");
        QVERIFY(menu);
        QVERIFY(!menu->findChild<QLabel *>("browseMenuCount"));
        menu->hide();
    }
    void settingsTabsSwitchByClick() {
        HttpFixture server;
        server.respond = [](const QByteArray &request) {
            if (request.startsWith("GET /api/audio/devices ")) return HttpFixture::Response{
                R"({"routes":[{"id":"hdmi","label":"HDMI"},{"id":"usb-dac","label":"USB DAC"}]})"};
            return HttpFixture::Response{"{}"};
        };
        ApiClient api(server.url());
        SettingsDialog dialog(&api, {});
        dialog.open();
        auto *tabs = dialog.findChild<QTabWidget *>();
        QVERIFY(tabs);
        QCOMPARE(tabs->count(), 8);
        for (const int row : {1, 2, 3, 4, 5, 6, 7, 0}) {
            QTest::mouseClick(tabs->tabBar(), Qt::LeftButton, Qt::NoModifier, tabs->tabBar()->tabRect(row).center());
            QCOMPARE(tabs->currentIndex(), row);
            QVERIFY(tabs->widget(row)->isVisible());
        }
        tabs->setCurrentIndex(3);
        QTRY_VERIFY(dialog.findChild<QComboBox *>("applianceAudioRoute"));
        auto *routes = dialog.findChild<QComboBox *>("applianceAudioRoute");
        QTRY_COMPARE(routes->count(), 2);
        routes->showPopup();
        auto *popup = routes->view()->window();
        QVERIFY(popup->isVisible());
        const auto global = tabs->tabBar()->mapToGlobal(tabs->tabBar()->tabRect(4).center());
        const auto local = popup->mapFromGlobal(global);
        QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(popup, &press);
        QCoreApplication::sendEvent(popup, &release);
        QCOMPARE(tabs->currentIndex(), 4);
        QVERIFY(!popup->isVisible());
    }
    void windowsAudioShowsDacAvailabilityAndMixerCapabilities() {
        HttpFixture server;
        QJsonObject applied;
        server.respond = [&](const QByteArray &request) {
            if (request.startsWith("GET /api/audio/devices "))
                return HttpFixture::Response{R"({
                    "platform":"windows","routes":[{"id":"wasapi","label":"WASAPI"}],
                    "devices":[{"alsa":"hdmi1","label":"HDMI","available":true},
                               {"alsa":"dac1","label":"USB DAC","available":true,"hardware_volume":true},
                               {"alsa":"dac2","label":"USB DAC 2","available":false,"availability":"Disabled"}],
                    "current":{"device":"hdmi1","mixer":"software","wasapi_mode":"shared"}
                })"};
            if (request.startsWith("POST /api/audio/output "))
                applied = QJsonDocument::fromJson(request.mid(request.indexOf("\r\n\r\n") + 4)).object();
            return HttpFixture::Response{"{}"};
        };
        ApiClient api(server.url());
        SettingsDialog dialog(&api, {});
        dialog.open();
        auto *tabs = dialog.findChild<QTabWidget *>();
        QVERIFY(tabs);
        int audioTab = -1;
        for (int i = 0; i < tabs->count(); ++i) {
            if (tabs->tabText(i) == "Audio") { audioTab = i; break; }
        }
        QVERIFY(audioTab >= 0);
        tabs->setCurrentIndex(audioTab);
        QTRY_VERIFY(dialog.findChild<QComboBox *>("applianceAudioDevice"));
        auto *devices = dialog.findChild<QComboBox *>("applianceAudioDevice");
        auto *mixer = dialog.findChild<QComboBox *>("audioMixer");
        auto *wasapi = dialog.findChild<QComboBox *>("windowsOutputMode");
        QVERIFY(devices && mixer && wasapi);
        QTRY_COMPARE(devices->count(), 4);
        QVERIFY(mixer->isVisible() && wasapi->isVisible());
        const auto *deviceModel = qobject_cast<QStandardItemModel *>(devices->model());
        const auto *mixerModel = qobject_cast<QStandardItemModel *>(mixer->model());
        QVERIFY(deviceModel && mixerModel);
        const int hardware = mixer->findData("hardware");
        QVERIFY(hardware >= 0);
        QVERIFY(!mixerModel->item(hardware)->isEnabled());
        QVERIFY(!deviceModel->item(devices->findData("dac2"))->isEnabled());
        QVERIFY(devices->itemText(devices->findData("dac2")).contains("Disabled"));
        devices->setCurrentIndex(devices->findData("dac1"));
        QVERIFY(mixerModel->item(hardware)->isEnabled());
        mixer->setCurrentIndex(hardware);
        wasapi->setCurrentIndex(wasapi->findData("exclusive"));
        const auto buttons = dialog.findChildren<QPushButton *>();
        const auto it = std::find_if(buttons.cbegin(), buttons.cend(), [](const auto *button) {
            return button->text() == "Apply output";
        });
        QVERIFY(it != buttons.cend());
        (*it)->click();
        QTRY_COMPARE(applied["alsa"].toString(), QString("dac1"));
        QCOMPARE(applied["mixer"].toString(), QString("hardware"));
        QCOMPARE(applied["wasapi_mode"].toString(), QString("exclusive"));
    }

    void settingsKeyboardFitsDisplay_data() {
        QTest::addColumn<QSize>("display");
        QTest::newRow("800x480") << QSize(800, 480);
        QTest::newRow("1024x600") << QSize(1024, 600);
        QTest::newRow("1280x720") << QSize(1280, 720);
        QTest::newRow("1920x1080") << QSize(1920, 1080);
    }
    void settingsKeyboardFitsDisplay() {
        QFETCH(QSize, display);
        HttpFixture server;
        ApiClient api(server.url());
        SettingsDialog dialog(&api, {});
        dialog.resize(QSize(520, 380).boundedTo(display - QSize(16, 16)));
        dialog.open();
        auto *tabs = dialog.findChild<QTabWidget *>();
        auto *keyboard = dialog.findChild<TouchKeyboard *>("settingsKeyboard");
        QVERIFY(tabs && keyboard);
        QVERIFY(!keyboard->isVisible());
        for (const int page : {1, 2, 3, 6}) {
            tabs->setCurrentIndex(page);
            if (page == 3) {
                if (auto *prov = dialog.findChild<QComboBox *>("cloudSourceProvider")) {
                    const int smbIdx = prov->findData("smb");
                    if (smbIdx >= 0) prov->setCurrentIndex(smbIdx);
                }
            }
            auto *scroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
            QVERIFY(scroll);
            QList<QLineEdit *> fields;
            for (auto *candidate : scroll->findChildren<QLineEdit *>()) {
                if (candidate->isVisibleTo(scroll)) fields.append(candidate);
            }
            QVERIFY(!fields.isEmpty());
            auto *field = fields.last();
            keyboard->openFor(field);
            QTRY_VERIFY(keyboard->isVisible());
            QTRY_VERIFY(scroll->viewport()->rect().contains(
                QRect(field->mapTo(scroll->viewport(), QPoint()), field->size())));
            QCOMPARE(dialog.focusWidget(), field);
            QVERIFY(dialog.rect().contains(QRect(keyboard->mapTo(&dialog, QPoint()), keyboard->size())));
            QVERIFY(dialog.height() <= display.height() && dialog.width() <= display.width());
            QTest::keyClick(field, Qt::Key_Escape);
            QVERIFY(!keyboard->isVisible());
        }
    }
    void menuSwitchesCoverShelfWithoutChangingPlayback() {
        HttpFixture server;
        QJsonObject played;
        server.respond = [&](const QByteArray &request) {
            if (request.startsWith("GET /api/library/albums")) return HttpFixture::Response{
                "{\"albums\":[{\"id\":1,\"title\":\"Album shelf\"}],\"total\":1}"};
            if (request.startsWith("GET /api/library/tracks")) return HttpFixture::Response{
                "{\"tracks\":[{\"file\":\"album/song.flac\",\"title\":\"Track shelf\",\"albumId\":1,\"artUrl\":\"/api/art?album_id=1\"}],\"total\":1}"};
            if (request.startsWith("GET /api/search")) return HttpFixture::Response{
                "{\"tracks\":[{\"file\":\"other.flac\",\"title\":\"Matching song\",\"albumId\":2}],\"albums\":[]}"};
            if (request.startsWith("GET /api/library/radio ")) return HttpFixture::Response{
                "{\"stations\":[{\"id\":\"station-id\",\"name\":\"Saved Radio\",\"streamUrl\":\"https://station.invalid/live\",\"artUrl\":\"https://station.invalid/logo.png\"}]}"};
            if (request.startsWith("POST /api/player/radio/play "))
                played = QJsonDocument::fromJson(request.mid(request.indexOf("\r\n\r\n") + 4)).object();
            return HttpFixture::Response{"{}"};
        };
        MainWindow window(server.url());
        window.show();
        auto *model = window.findChild<LibraryModel *>();
        QVERIFY(model);
        QTRY_COMPARE(model->rowCount(), 1);
        for (auto *button : window.findChildren<QToolButton *>("browseTab")) {
            if (button->accessibleName() == "Songs") QTest::mouseClick(button, Qt::LeftButton);
        }
        QTRY_VERIFY(model->entry(0) && model->entry(0)->kind == CoverEntry::TrackCover);
        QCOMPARE(model->entry(0)->face.title, QString("Track shelf"));
        QApplication::activePopupWidget()->hide();
        model->search("Matching");
        QTRY_VERIFY(model->entry(0) && model->entry(0)->face.title == "Matching song");
        model->search({});
        QTRY_VERIFY(model->entry(0) && model->entry(0)->face.title == "Track shelf");
        for (auto *button : window.findChildren<QToolButton *>("browseTab")) {
            if (button->accessibleName() == "More") QTest::mouseClick(button, Qt::LeftButton);
        }
        auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(popup);
        for (auto *action : popup->actions()) {
            if (action->text() != "Saved stations") continue;
            popup->hide();
            action->trigger();
        }
        QTRY_VERIFY(model->entry(0) && model->entry(0)->kind == CoverEntry::StationCover);
        QVERIFY(model->entry(0)->face.artUrl.startsWith("/api/library/radio/icon?"));
        QVERIFY(!window.findChild<RadioDialog *>());
        for (const auto &request : server.requests) QVERIFY(!request.startsWith("POST /api/player/"));
        auto *flow = window.coverFlow();
        flow->grab();
        QTest::mouseDClick(flow, Qt::LeftButton, Qt::NoModifier, flow->centreCoverRect().center());
        QTRY_COMPARE(played["stationId"].toString(), QString("station-id"));
    }
    void radioSearchShowsArtworkAndSavesWithoutPlaying() {
        HttpFixture server;
        QImage art(64, 64, QImage::Format_RGB32);
        art.fill(Qt::red);
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        QVERIFY(art.save(&buffer, "PNG"));
        const QJsonObject station{{"name", "City Radio"}, {"url", "https://radio.invalid/live"}, {"externalUuid", "city-1"},
                                  {"artUrl", "https://radio.invalid/logo?size=64&variant=dark"}, {"genre", "Jazz"}};
        QJsonObject stored;
        QJsonObject played;
        server.respond = [&](const QByteArray &request) {
            if (request.startsWith("GET /api/library/radio/icon?")) return HttpFixture::Response{png};
            QJsonObject response;
            const auto body = QJsonDocument::fromJson(request.mid(request.indexOf("\r\n\r\n") + 4)).object();
            if (request.startsWith("GET /api/library/radio/search?")) response["stations"] = QJsonArray{station};
            if (request.startsWith("GET /api/library/radio ")) response["stations"] = stored.isEmpty() ? QJsonArray{} : QJsonArray{stored};
            if (request.startsWith("POST /api/library/radio/stations ")) {
                stored = body;
                stored["id"] = "saved-id";
                response["station"] = stored;
            }
            if (request.startsWith("POST /api/player/radio/play ")) played = body;
            return HttpFixture::Response{QJsonDocument(response).toJson()};
        };
        MainWindow window(server.url());
        window.show();
        for (auto *button : window.findChildren<QToolButton *>("browseTab"))
            if (button->accessibleName() == "More") QTest::mouseClick(button, Qt::LeftButton);
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        for (auto *action : menu->actions()) {
            if (action->text() != "Find internet radio") continue;
            menu->hide();
            action->trigger();
        }
        auto *dialog = window.findChild<RadioDialog *>();
        QVERIFY(dialog);
        auto *input = dialog->findChild<QLineEdit *>();
        auto *list = dialog->findChild<QListView *>();
        QVERIFY(input && list);
        input->setText("City Radio");
        QTest::keyClick(input, Qt::Key_Return);
        QTRY_COMPARE(list->model()->rowCount(), 1);
        auto *cache = dialog->findChild<ArtworkCache *>();
        QVERIFY(cache);
        const auto key = "/api/library/radio/icon?wait=1&url=" +
            QString::fromUtf8(QUrl::toPercentEncoding(station["artUrl"].toString()));
        QTRY_VERIFY(cache->find(key));
        QCOMPARE(cache->find(key)->cover.pixelColor(32, 32), QColor(Qt::red));
        QMap<QString, QPushButton *> buttons;
        for (auto *button : dialog->findChildren<QPushButton *>()) buttons[button->text()] = button;
        QVERIFY(buttons.contains("Save station") && buttons.contains("Play station") && buttons.contains("Saved stations"));
        auto *save = buttons.value("Save station");
        QTest::mouseClick(save, Qt::LeftButton);
        QTRY_COMPARE(save->text(), QString("Remove station"));
        QVERIFY(save->isEnabled());
        QVERIFY(played.isEmpty());
        QCOMPARE(stored["artUrl"], station["artUrl"]);
        QCOMPARE(stored["externalUuid"], station["externalUuid"]);
        QTest::mouseClick(buttons.value("Saved stations"), Qt::LeftButton);
        QTRY_COMPARE(list->model()->rowCount(), 1);
        QTest::mouseClick(buttons.value("Play station"), Qt::LeftButton);
        QTRY_COMPARE(played["stationId"].toString(), QString("saved-id"));
        auto *library = window.findChild<LibraryModel *>();
        QVERIFY(library);
        QTRY_VERIFY(library->isRadioShelf() && library->rowCount() == 1);
        QVERIFY(library->entry(0)->face.artUrl.startsWith("/api/library/radio/icon?"));
    }
    void radioRowButtonsSaveAndPlayIntoCarousel() {
        HttpFixture server;
        const QJsonObject station{{"name", "Tamil FM"}, {"url", "https://radio.invalid/tamil"},
                                  {"externalUuid", "tamil-1"}, {"favicon", "https://radio.invalid/tamil.png"},
                                  {"genre", "Tamil"}, {"country", "IN"}, {"codec", "MP3"}, {"bitrate", 128}};
        QJsonObject stored, played;
        server.respond = [&](const QByteArray &request) {
            QJsonObject response;
            const auto body = QJsonDocument::fromJson(request.mid(request.indexOf("\r\n\r\n") + 4)).object();
            if (request.startsWith("GET /api/library/radio/search?")) response["stations"] = QJsonArray{station};
            if (request.startsWith("GET /api/library/radio ")) response["stations"] = stored.isEmpty() ? QJsonArray{} : QJsonArray{stored};
            if (request.startsWith("POST /api/library/radio/stations ")) {
                stored = body;
                stored["id"] = "tamil-saved";
                response["station"] = stored;
            }
            if (request.startsWith("POST /api/player/radio/play ")) played = body;
            return HttpFixture::Response{QJsonDocument(response).toJson()};
        };
        MainWindow window(server.url());
        window.show();
        for (auto *button : window.findChildren<QToolButton *>("browseTab"))
            if (button->accessibleName() == "More") QTest::mouseClick(button, Qt::LeftButton);
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        for (auto *action : menu->actions()) {
            if (action->text() != "Find internet radio") continue;
            menu->hide();
            action->trigger();
        }
        auto *dialog = window.findChild<RadioDialog *>();
        QVERIFY(dialog);
        auto *input = dialog->findChild<QLineEdit *>();
        auto *list = dialog->findChild<QListView *>();
        QVERIFY(input && list);
        input->setText("Tamil");
        QTest::keyClick(input, Qt::Key_Return);
        QTRY_COMPARE(list->model()->rowCount(), 1);
        const QRect rowRect = list->visualRect(list->model()->index(0, 0));
        const QPoint heartCenter(rowRect.right() - 22, rowRect.center().y());
        const QPoint playCenter(rowRect.right() - 56, rowRect.center().y());
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, heartCenter);
        QTRY_COMPARE(stored["externalUuid"].toString(), QString("tamil-1"));
        QVERIFY(played.isEmpty());
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, playCenter);
        QTRY_COMPARE(played["url"].toString(), QString("https://radio.invalid/tamil"));
        QCOMPARE(played["bitrate"].toInt(), 128);
        auto *library = window.findChild<LibraryModel *>();
        QVERIFY(library);
        QTRY_VERIFY(library->isRadioShelf() && library->rowCount() == 1);
        QVERIFY(library->entry(0)->face.artUrl.startsWith("/api/library/radio/icon?"));
        QVERIFY(library->entry(0)->face.artist.contains("128 kbps"));
    }
    void songsGroupByAlbumCombinesWithAllAndFavourite() {
        HttpFixture server;
        QJsonObject playback;
        server.respond = [&](const QByteArray &request) {
            if (request.startsWith("POST /api/player/play "))
                playback = QJsonDocument::fromJson(request.mid(request.indexOf("\r\n\r\n") + 4)).object();
            if (request.startsWith("GET /api/library/starred/tracks")) {
                return HttpFixture::Response{
                    "{\"tracks\":["
                    "{\"file\":\"a1.flac\",\"title\":\"Fav One\",\"artist\":\"Artist A\",\"album\":\"Album One\",\"albumArtist\":\"Artist A\",\"albumId\":10,\"year\":\"2022\",\"artUrl\":\"/api/art?id=10\"},"
                    "{\"file\":\"a2.flac\",\"title\":\"Fav Two\",\"artist\":\"Artist A\",\"album\":\"Album One\",\"albumArtist\":\"Artist A\",\"albumId\":10,\"year\":\"2022\",\"artUrl\":\"/api/art?id=10\"},"
                    "{\"file\":\"b1.flac\",\"title\":\"Fav Three\",\"artist\":\"Artist B\",\"album\":\"Album Two\",\"albumArtist\":\"Artist B\",\"albumId\":20,\"year\":\"2024\",\"artUrl\":\"/api/art?id=20\"}"
                    "]}"};
            }
            if (request.startsWith("GET /api/library/albums")) {
                return HttpFixture::Response{
                    "{\"albums\":[{\"id\":1,\"title\":\"All Album\",\"artist\":\"Artist\",\"year\":\"2025\",\"artUrl\":\"/api/art?id=1\"}],\"total\":1}"};
            }
            return HttpFixture::Response{"{\"tracks\":[],\"albums\":[],\"total\":0}"};
        };
        MainWindow window(server.url());
        window.show();
        const auto openSongsMenu = [&]() -> QMenu * {
            for (auto *button : window.findChildren<QToolButton *>("browseTab"))
                if (button->accessibleName() == "Songs") QTest::mouseClick(button, Qt::LeftButton);
            return qobject_cast<QMenu *>(QApplication::activePopupWidget());
        };
        const auto triggerSongsAction = [&](const QString &label) {
            auto *menu = openSongsMenu();
            QVERIFY(menu);
            for (auto *action : menu->actions()) {
                if (action->text() != label) continue;
                menu->hide();
                action->trigger();
                return;
            }
            QFAIL(qPrintable("Missing Songs action: " + label));
        };
        triggerSongsAction("Favourite");
        auto *library = window.findChild<LibraryModel *>();
        QVERIFY(library);
        QTRY_VERIFY(library->rowCount() == 3 && library->entry(0)->kind == CoverEntry::TrackCover);
        triggerSongsAction("Group by album");
        QTRY_VERIFY(library->rowCount() == 2 && library->entry(0)->kind == CoverEntry::AlbumCover);
        QCOMPARE(library->entry(0)->groupedTracks.size(), 2);
        auto *menu = openSongsMenu();
        QVERIFY(menu);
        bool favChecked = false, groupChecked = false;
        for (auto *action : menu->actions()) {
            if (action->text() == "Favourite") favChecked = action->isChecked();
            if (action->text() == "Group by album") groupChecked = action->isChecked();
        }
        menu->hide();
        QVERIFY(favChecked);
        QVERIFY(groupChecked);
        window.findChild<QToolButton *>("mainPlay")->click();
        QTRY_COMPARE(playback["queue"].toArray(), QJsonArray({"a1.flac", "a2.flac", "b1.flac"}));
        QVERIFY(!playback["continuous"].toBool());
        triggerSongsAction("All songs");
        QTRY_VERIFY(library->rowCount() == 1 && library->entry(0)->face.title == "All Album");
    }
    void fontTabResizesAndPersistsEachCaptionLine() {
        HttpFixture server;
        MainWindow window(server.url(), true);
        window.resize(1280, 680);
        window.show();
        QToolButton *settings = nullptr;
        for (auto *button : window.findChildren<QToolButton *>())
            if (button->accessibleName() == "Settings") settings = button;
        QVERIFY(settings);
        QTest::mouseClick(settings, Qt::LeftButton);
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        for (auto *action : menu->actions()) {
            if (action->text() != "Font") continue;
            menu->hide();
            action->trigger();
        }
        auto *dialog = window.findChild<SettingsDialog *>();
        QVERIFY(dialog);
        QCOMPARE(dialog->windowTitle(), QString("Font"));
        auto *tabs = dialog->findChild<QTabWidget *>();
        QVERIFY(tabs);
        QVERIFY(tabs->tabBar()->isHidden());
        QCOMPARE(tabs->tabText(tabs->currentIndex()), QString("Font"));
        auto *title = dialog->findChild<QSpinBox *>("captionTitleSize");
        auto *artist = dialog->findChild<QSpinBox *>("captionArtistSize");
        auto *album = dialog->findChild<QSpinBox *>("captionAlbumSize");
        QVERIFY(title); QVERIFY(artist); QVERIFY(album);
        const auto original = window.coverFlow()->captionFontSizes();
        const auto clickStep = [](QSpinBox *control, bool up) {
            QStyleOptionSpinBox option;
            option.initFrom(control);
            option.buttonSymbols = QAbstractSpinBox::UpDownArrows;
            const auto button = up ? QStyle::SC_SpinBoxUp : QStyle::SC_SpinBoxDown;
            const auto position = control->style()->subControlRect(QStyle::CC_SpinBox, &option, button, control).center();
            QTest::mouseClick(control, Qt::LeftButton, Qt::NoModifier, position);
        };
        title->setValue(45);
        clickStep(title, true);
        artist->setValue(44);
        clickStep(artist, false);
        album->setValue(42);
        const auto updated = window.coverFlow()->captionFontSizes();
        QCOMPARE(updated.title, 46);
        QCOMPARE(updated.artist, 43);
        QCOMPARE(updated.album, 42);
        MainWindow reopened(server.url(), true);
        auto persisted = reopened.coverFlow()->captionFontSizes();
        QCOMPARE(persisted.title, 46);
        QCOMPARE(persisted.artist, 43);
        QCOMPARE(persisted.album, 42);
        title->setValue(original.title);
        artist->setValue(original.artist);
        album->setValue(original.album);
        auto *titleBar = dialog->findChild<QWidget *>("settingsTitleBar");
        auto *close = dialog->findChild<QToolButton *>("settingsClose");
        auto *grip = dialog->findChild<QWidget *>("settingsSizeGrip");
        QVERIFY(titleBar); QVERIFY(close); QVERIFY(grip);
        QVERIFY(dialog->width() <= 520 && dialog->height() <= 380);
        const QPoint start = dialog->pos();
        const QPoint local(45, 14);
        const QPoint global = titleBar->mapToGlobal(local);
        const auto sendMouse = [](QWidget *target, QEvent::Type type, QPoint l, QPoint g,
                                  Qt::MouseButton b, Qt::MouseButtons bs) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            const QPointF scene = target->mapTo(target->window(), l);
            QMouseEvent ev(type, l, scene, g, b, bs, Qt::NoModifier);
#else
            QMouseEvent ev(type, l, g, b, bs, Qt::NoModifier);
#endif
            QCoreApplication::sendEvent(target, &ev);
        };
        sendMouse(titleBar, QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton);
        sendMouse(titleBar, QEvent::MouseMove, local + QPoint(42, 23), global + QPoint(42, 23),
                  Qt::NoButton, Qt::LeftButton);
        QTRY_COMPARE(dialog->pos(), start + QPoint(42, 23));
        const QSize beforeResize = dialog->size();
        const QPoint gripLocal = grip->rect().center();
        const QPoint gripGlobal = grip->mapToGlobal(gripLocal);
        sendMouse(grip, QEvent::MouseButtonPress, gripLocal, gripGlobal, Qt::LeftButton, Qt::LeftButton);
        sendMouse(grip, QEvent::MouseMove, gripLocal + QPoint(60, 45), gripGlobal + QPoint(60, 45),
                  Qt::NoButton, Qt::LeftButton);
        sendMouse(grip, QEvent::MouseButtonRelease, gripLocal + QPoint(60, 45), gripGlobal + QPoint(60, 45),
                  Qt::LeftButton, Qt::NoButton);
        QTRY_COMPARE(dialog->size(), beforeResize + QSize(60, 45));
        QTest::mouseClick(close, Qt::LeftButton);
        QTRY_VERIFY(!window.findChild<SettingsDialog *>());
        QCOMPARE(server.requests.size(), 0);
    }
    void returnsToPlayingAlbumAfterBrowsingAndClosingDrawer() {
        HttpFixture server;
        server.respond = [](const QByteArray &request) {
            if (request.startsWith("GET /api/library/albums")) {
                return HttpFixture::Response{R"({"albums":[{"id":1,"title":"Playing album"},{"id":2,"title":"Other album"}],"total":2})"};
            }
            if (request.startsWith("GET /api/player/state")) {
                return HttpFixture::Response{R"({"status":{"state":"play"},"song":{"file":"record/song.flac","albumId":1}})"};
            }
            return HttpFixture::Response{"{}"};
        };
        MainWindow window(server.url());
        window.show();
        auto *flow = window.coverFlow();
        QTRY_COMPARE(flow->visibleCoverCount(), 2);
        QTRY_VERIFY(flow->accessibleDescription().startsWith("Unknown song\n"));
        flow->select(1, false);
        QTest::keyClick(flow, Qt::Key_Return);
        QTRY_VERIFY(window.findChild<TrackDrawer *>());
        QTest::qWait(5100);
        QCOMPARE(flow->currentIndex(), 1);
        QTest::keyClick(window.findChild<TrackDrawer *>()->findChild<QListView *>(), Qt::Key_Escape);
        QTRY_VERIFY(!window.findChild<TrackDrawer *>());
        QTest::qWait(4000);
        QCOMPARE(flow->currentIndex(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(flow->currentIndex(), 0, 2500);
        for (const auto &request : server.requests) QVERIFY(!request.startsWith("POST "));
    }
    void albumHeartFillsAndRestoresOnSaveError() {
        HttpFixture server;
        int posts = 0;
        server.respond = [&posts](const QByteArray &request) {
            if (request.startsWith("GET /api/library/albums")) {
                return HttpFixture::Response{R"({"albums":[{"id":1,"title":"Album"}],"total":1})"};
            }
            if (request.startsWith("GET /api/library/favourites")) {
                return HttpFixture::Response{R"({"albums":[],"tracks":[]})"};
            }
            if (request.startsWith("POST /api/library/favourites")) {
                ++posts;
                return posts == 1 ? HttpFixture::Response{R"({"ok":true,"starred":true})", 80}
                                  : HttpFixture::Response{R"({"ok":false,"message":"Fixture error"})", 80};
            }
            return HttpFixture::Response{"{}"};
        };
        int completed = 0;
        MainWindow window(server.url());
        auto *api = window.findChild<ApiClient *>();
        QVERIFY(api);
        auto *network = api->findChild<QNetworkAccessManager *>();
        QVERIFY(network);
        connect(network, &QNetworkAccessManager::finished, &window, [&](QNetworkReply *reply) {
            if (reply->operation() == QNetworkAccessManager::PostOperation &&
                reply->url().path() == "/api/library/favourites") ++completed;
        });
        window.show();
        auto *flow = window.coverFlow();
        QTRY_COMPARE(flow->visibleCoverCount(), 1);
        QTest::keyClick(flow, Qt::Key_Return);
        QTRY_VERIFY(window.findChild<TrackDrawer *>());
        QPushButton *heart = nullptr;
        for (auto *button : window.findChild<TrackDrawer *>()->findChildren<QPushButton *>())
            if (button->accessibleName() == "Favourite album") heart = button;
        QVERIFY(heart);
        QTRY_VERIFY(heart->isEnabled());
        auto *captionHeart = window.findChild<QToolButton *>("captionHeart");
        QVERIFY(captionHeart);
        QVERIFY(captionHeart->isVisible());
        QCOMPARE(captionHeart->accessibleName(), QString("Favourite album"));
        const auto outline = heart->icon().cacheKey();
        QTest::mouseClick(captionHeart, Qt::LeftButton);
        QVERIFY(heart->isChecked());
        QVERIFY(heart->icon().cacheKey() != outline);
        QCOMPARE(captionHeart->accessibleName(), QString("Remove favourite album"));
        QTRY_COMPARE(posts, 1);
        QTRY_COMPARE(completed, 1);
        QTest::mouseClick(heart, Qt::LeftButton);
        QVERIFY(!heart->isChecked());
        QTRY_COMPARE(posts, 2);
        QTRY_VERIFY(heart->isChecked());
        QCOMPARE(captionHeart->accessibleName(), QString("Remove favourite album"));
        int mutations = 0;
        for (const auto &request : server.requests) {
            if (!request.startsWith("POST /api/library/favourites")) continue;
            const auto body = QJsonDocument::fromJson(request.mid(request.indexOf("\r\n\r\n") + 4)).object();
            QCOMPARE(body["albumId"].toString(), QString("1"));
            QCOMPARE(body["starred"].toBool(), mutations++ == 0);
        }
        QCOMPARE(mutations, 2);
        QTest::keyClick(window.findChild<TrackDrawer *>()->findChild<QListView *>(), Qt::Key_Escape);
        QTRY_VERIFY(!window.findChild<TrackDrawer *>());
        QToolButton *actions = nullptr;
        for (auto *button : window.findChildren<QToolButton *>())
            if (button->accessibleName() == "Album or song information actions") actions = button;
        QVERIFY(actions); QVERIFY(actions->isVisible());
        QTest::mouseClick(actions, Qt::LeftButton);
        auto *infoMenu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(infoMenu);
        QCOMPARE(infoMenu->accessibleName(), QString("Album actions"));
        const auto menuActions = infoMenu->actions();
        QVERIFY(std::any_of(menuActions.begin(), menuActions.end(), [](const QAction *action) {
            return action->text() == "More info";
        }));
        infoMenu->hide();
    }
    void moreInfoHydratesSongAndAlbumDetails() {
        HttpFixture server;
        bool advanced = false;
        server.respond = [&advanced](const QByteArray &request) {
            if (request.startsWith("GET /api/library/albums")) {
                return HttpFixture::Response{R"({"albums":[{"id":1,"title":"Playing"},{"id":2,"title":"Other","albumArtist":"Album Artist","year":1984,"genre":"Soundtrack"}],"total":2})"};
            }
            if (request.startsWith("GET /api/player/state")) {
                if (advanced)
                    return HttpFixture::Response{R"({"status":{"state":"play"},"song":{"file":"a/other.flac","Title":"Next song","albumId":1}})"};
                return HttpFixture::Response{R"({"status":{"state":"play","bitrate":920},"song":{"file":"a/song.flac","Title":"Playing song","albumId":1}})"};
            }
            if (request.startsWith("GET /api/library/album/1/tracks")) {
                return HttpFixture::Response{R"({"tracks":[{"file":"a/other.flac","composer":"Wrong"},
                    {"file":"a/song.flac","title":"Playing song","singer":"Singer","composer":"Composer","trackNumber":4,"duration":186}]})", 90};
            }
            if (request.startsWith("GET /api/library/album/2/tracks")) {
                return HttpFixture::Response{R"({"tracks":[{"file":"b/one.flac","artist":"First","duration":218},
                    {"file":"b/two.flac","artist":"Second","duration":102}]})"};
            }
            return HttpFixture::Response{"{}"};
        };
        MainWindow window(server.url());
        window.show();
        auto *flow = window.coverFlow();
        QTRY_VERIFY(flow->accessibleDescription().startsWith("Playing song\n"));
        QToolButton *actions = nullptr;
        for (auto *button : window.findChildren<QToolButton *>())
            if (button->accessibleName() == "Album or song information actions") actions = button;
        QVERIFY(actions);
        const auto openDetails = [&] {
            QTest::mouseClick(actions, Qt::LeftButton);
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QVERIFY(menu);
            for (auto *action : menu->actions()) {
                if (action->text() != "More info") continue;
                menu->hide();
                action->trigger();
                return;
            }
            QFAIL("Missing More info action");
        };
        const auto field = [&](const QString &name) {
            auto *panel = window.findChild<MediaInfoPanel *>();
            if (panel) {
                for (auto *label : panel->findChildren<QLabel *>("detailValue"))
                    if (label->accessibleName() == name) return label->text();
            }
            return QString();
        };
        openDetails();
        QTRY_COMPARE(field("Composer"), QString("Composer"));
        QCOMPARE(field("Singer"), QString("Singer"));
        QCOMPARE(field("Nr"), QString("4"));
        QCOMPARE(field("Codec"), QString("FLAC"));
        QCOMPARE(field("Bitrate"), QString("920 kbps"));
        QCOMPARE(field("Path"), QString("a/song.flac"));
        QTest::keyClick(window.findChild<MediaInfoPanel *>(), Qt::Key_Escape);
        QTRY_VERIFY(!window.findChild<MediaInfoPanel *>());
        flow->select(1, false);
        openDetails();
        QTRY_COMPARE(field("Songs"), QString("2"));
        QCOMPARE(field("Artist"), QString("First, Second"));
        QCOMPARE(field("Duration"), QString("5:20"));
        QCOMPARE(field("Genre"), QString("Soundtrack"));
        QCOMPARE(field("Now playing"), QString("Now playing · Playing song"));
        advanced = true;
        QTRY_COMPARE(field("Now playing"), QString("Now playing · Next song"));
    }
    void albumStripBrowsesAcrossPagesWithoutChangingPlayback() {
        HttpFixture server;
        server.respond = [](const QByteArray &request) {
            if (request.startsWith("GET /api/library/albums?offset=0")) {
                return HttpFixture::Response{R"({"albums":[{"id":1,"title":"First"},{"id":2,"title":"Second"}],"total":4})"};
            }
            if (request.startsWith("GET /api/library/albums?offset=2")) {
                return HttpFixture::Response{R"({"albums":[{"id":3,"title":"Third"},{"id":4,"title":"Last"}],"total":4})"};
            }
            return HttpFixture::Response{"{}"};
        };
        MainWindow window(server.url());
        window.show();
        QSlider *strip = nullptr;
        QSlider *topSeek = nullptr;
        for (auto *slider : window.findChildren<QSlider *>()) {
            if (slider->accessibleName() == "Browse albums") strip = slider;
            if (slider->accessibleName() == "Playback position") topSeek = slider;
        }
        QVERIFY(strip && topSeek);
        const auto footerRows = window.findChildren<QWidget *>("footerRow");
        QCOMPARE(footerRows.size(), 2);
        QCOMPARE(footerRows[0]->maximumWidth(), footerRows[1]->maximumWidth());
        QCOMPARE(footerRows[0]->width(), footerRows[1]->width());
        QVERIFY(topSeek->width() < window.coverFlow()->centreCoverRect().width());
        QTRY_COMPARE(strip->maximum(), 3);
        QStyleOptionSlider style;
        style.initFrom(strip);
        style.minimum = strip->minimum();
        style.maximum = strip->maximum();
        style.orientation = Qt::Horizontal;
        style.state |= QStyle::State_Horizontal;
        style.subControls = QStyle::SC_SliderHandle | QStyle::SC_SliderGroove;
        const auto handle = strip->style()->subControlRect(QStyle::CC_Slider, &style, QStyle::SC_SliderHandle, strip);
        const auto groove = strip->style()->subControlRect(QStyle::CC_Slider, &style, QStyle::SC_SliderGroove, strip);
        QVERIFY(handle.height() >= groove.height() - 1);
        QVERIFY(handle.width() > 36);
        QTest::mouseClick(strip, Qt::LeftButton, Qt::NoModifier, QPoint(strip->width() - 2, strip->height() / 2));
        QTRY_COMPARE(window.coverFlow()->currentIndex(), 3);
        QTRY_COMPARE(window.coverFlow()->accessibleDescription(), QString("Last"));
        QToolButton *previousAlbum = nullptr;
        for (auto *button : window.findChildren<QToolButton *>())
            if (button->accessibleName() == "Previous album") previousAlbum = button;
        QVERIFY(previousAlbum);
        QTest::mouseClick(previousAlbum, Qt::LeftButton);
        QCOMPARE(window.coverFlow()->currentIndex(), 2);
        QCOMPARE(strip->value(), 2);
        for (const auto &request : server.requests) QVERIFY(!request.startsWith("POST "));
    }
    void drawerAnimatesOnlyThePlayingMarker() {
        HttpFixture server;
        ApiClient api(server.url());
        LibraryModel library(&api);
        library.setDemo();
        ArtworkCache cache(&api);
        CoverFlowWidget flow(&library, &cache);
        flow.resize(800, 420);
        flow.show();
        Track track;
        track.file = "album/song.flac";
        track.title = "Song";
        TrackDrawer drawer(&flow, "Album", "1983", {track}, true);
        drawer.open();
        auto *list = drawer.findChild<QListView *>();
        const QRect row = list->visualRect(list->model()->index(0, 0));
        QVERIFY(row.isValid());
        const auto marker = [&] {
            return list->viewport()->grab(QRect(row.left(), row.top(), 33, row.height())).toImage();
        };
        PlayerState state;
        state.track = track;
        state.state = "play";
        drawer.setPlayback(state);
        const auto start = marker();
        QVERIFY(!start.isNull());
        QTRY_VERIFY(marker() != start);
        state.state = "pause";
        drawer.setPlayback(state);
        const auto paused = marker();
        QVERIFY(paused != start);
        QTest::qWait(120);
        QCOMPARE(marker(), paused);
        drawer.setReducedMotion(true);
        state.state = "play";
        drawer.setPlayback(state);
        const auto reduced = marker();
        QVERIFY(reduced != paused);
        QTest::qWait(120);
        QCOMPARE(marker(), reduced);
    }
    void trackDrawerPlaysTheSelectedFileWithTheAlbumQueue() {
        HttpFixture server;
        server.respond = [](const QByteArray &request) {
            if (request.startsWith("GET /api/library/albums")) {
                return HttpFixture::Response{R"({"albums":[{"id":7,"title":"Album","year":1986}],"total":1})"};
            }
            if (request.startsWith("GET /api/library/album/7/tracks")) {
                return HttpFixture::Response{R"({"tracks":[
                    {"file":"album/first.flac","title":"First","artist":"Singer One","trackNumber":1},
                    {"file":"album/second.flac","title":"Second","artist":"Singer Two","trackNumber":2,"duration":150}]})"};
            }
            if (request.startsWith("GET /api/library/favourites")) {
                return HttpFixture::Response{R"({"albums":[],"tracks":["album/first.flac"]})"};
            }
            return HttpFixture::Response{"{}"};
        };
        MainWindow window(server.url());
        window.show();
        auto *flow = window.coverFlow();
        QTRY_COMPARE(flow->visibleCoverCount(), 1);
        QTest::keyClick(flow, Qt::Key_Return);
        QTRY_VERIFY(window.findChild<TrackDrawer *>());
        auto *drawer = window.findChild<TrackDrawer *>();
        QCOMPARE(drawer->parentWidget(), flow);
        QCOMPARE(drawer->accessibleName(), QString("Album | 1986"));
        auto *list = drawer->findChild<QListView *>();
        const auto second = list->model()->index(1, 0);
        QVERIFY(second.data(Qt::AccessibleTextRole).toString().contains("Singer Two"));
        const auto playRequest = [&server] {
            for (const auto &request : server.requests) {
                if (request.startsWith("POST /api/player/play ")) return request;
            }
            return QByteArray();
        };
        const QRect row = list->visualRect(second);
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(row.right() - 8, row.center().y()));
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        for (const auto *action : menu->actions()) {
            QVERIFY(action->text() != "Play song");
            QVERIFY(!action->text().contains("favourite", Qt::CaseInsensitive));
        }
        QVERIFY(playRequest().isEmpty());
        menu->hide();
        QTRY_VERIFY(list->model()->index(0, 0).data(Qt::AccessibleTextRole).toString().endsWith(", Favourite"));
        auto *drawerTitle = drawer->findChild<QLabel *>("drawerTitle");
        auto *drawerCount = drawer->findChild<QLabel *>("drawerCount");
        QVERIFY(drawerTitle && drawerCount);
        QCOMPARE(drawerCount->text(), QString("2 songs"));
        QVERIFY(drawerCount->y() > drawerTitle->y());
        for (auto *headerBtn : drawer->findChildren<QPushButton *>()) {
            QCOMPARE(headerBtn->size(), QSize(24, 24));
        }
        // Heart icon sits after TIME and before the three-dots actions button.
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(row.right() - 45, row.center().y()));
        QTRY_VERIFY(second.data(Qt::AccessibleTextRole).toString().endsWith(", Favourite"));
        QVERIFY(playRequest().isEmpty());
        const auto favouriteRequest = [&server] {
            for (const auto &request : server.requests) {
                if (request.startsWith("POST /api/library/favourites ")) return request;
            }
            return QByteArray();
        };
        QTRY_VERIFY(!favouriteRequest().isEmpty());
        const auto favourite = favouriteRequest();
        const auto saved = QJsonDocument::fromJson(favourite.mid(favourite.indexOf("\r\n\r\n") + 4)).object();
        QCOMPARE(saved["trackId"].toString(), QString("album/second.flac"));
        QVERIFY(saved["starred"].toBool());
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, row.center());
        QTRY_VERIFY(!playRequest().isEmpty());
        const auto request = playRequest();
        const auto body = QJsonDocument::fromJson(request.mid(request.indexOf("\r\n\r\n") + 4)).object();
        QCOMPARE(body["file"].toString(), QString("album/second.flac"));
        QCOMPARE(body["queue"].toArray(), QJsonArray({"album/first.flac", "album/second.flac"}));
        QVERIFY(body["continuous"].toBool());
        QTest::keyClick(list, Qt::Key_Escape);
        QTRY_VERIFY(!window.findChild<TrackDrawer *>());
    }
    void demoNeverContactsAnAppliance() {
        HttpFixture server; MainWindow window(server.url(), true); window.show();
        for (auto *button : window.findChildren<QToolButton *>())
            if (button->accessibleName() == "Settings") QTest::mouseClick(button, Qt::LeftButton);
        QTest::qWait(100); QCOMPARE(server.requests.size(), 0);
    }
    void nativeWindowSerializesTransportIntents() {
        HttpFixture server;
        server.respond = [](QByteArray req) {
            if (req.startsWith("GET /api/library/albums")) return HttpFixture::Response{"{\"albums\":[{\"id\":\"7\",\"title\":\"Album\"}],\"total\":1}"};
            if (req.startsWith("GET /api/player/state")) return HttpFixture::Response{
                "{\"inputSource\":\"local\",\"status\":{\"state\":\"play\",\"volume\":65,\"duration\":210,\"random\":true},\"song\":{\"file\":\"album/first.flac\",\"Title\":\"First\",\"albumId\":\"7\"}}"};
            return HttpFixture::Response{"{}", 80};
        };
        MainWindow window(server.url()); window.show();
        QToolButton *play = nullptr, *next = nullptr, *shuffle = nullptr;
        for (auto *b : window.findChildren<QToolButton *>()) {
            if (b->accessibleName() == "Play or pause") play = b;
            if (b->accessibleName() == "Next song") next = b;
            if (b->accessibleName().startsWith("Shuffle")) shuffle = b;
        }
        QVERIFY(play); QVERIFY(next); QVERIFY(shuffle);
        QTRY_VERIFY(play->property("playing").toBool());
        QVERIFY(shuffle->isChecked());
        QTest::mouseClick(next, Qt::LeftButton); QTest::mouseClick(next, Qt::LeftButton);
        const auto nextCount = [&server] { int n = 0; for (const auto &r : server.requests) if (r.startsWith("POST /api/player/next")) ++n; return n; };
        QTRY_COMPARE(nextCount(), 2);
        QTest::mouseClick(play, Qt::LeftButton);
        const auto paused = [&server] { for (const auto &r : server.requests) if (r.startsWith("POST /api/player/pause")) return true; return false; };
        QTRY_VERIFY(paused());
    }
    void mixedPlayerSchema() {
        const auto p = PlayerState::fromJson({{"inputSource", "local"}, {"status", QJsonObject{
            {"state", "play"}, {"volume", "-1"}, {"elapsed", "83.5"}, {"duration", 210},
            {"repeat", "1"}, {"single", true}, {"random", "false"}}}, {"song", QJsonObject{
            {"file", "தமிழ்/பாடல்.flac"}, {"Title", "பாடல்"}, {"Artist", "Singer"}, {"Album", "Release"}, {"albumId", 72}}}});
        QCOMPARE(p.elapsed, 83.5); QCOMPARE(p.volume, -1); QCOMPARE(p.repeatMode, QString("song"));
        QVERIFY(!p.shuffle); QCOMPARE(p.track.albumId, QString("72")); QCOMPARE(p.track.artist, QString("Singer"));
        QCOMPARE(timeLabel(p.elapsed), QString("1:23"));
    }
    void authoritativeAlbumIds() {
        const auto a = Album::fromJson({{"id", "12"}, {"title", "Greatest Hits"}, {"albumArtist", "Various Artists"}, {"year", 1998}});
        const auto b = Album::fromJson({{"id", "13"}, {"title", "Greatest Hits"}, {"year", 2024}});
        QVERIFY(a.id != b.id); QCOMPARE(a.artist, QString("Various Artists")); QCOMPARE(a.year, QString("1998"));
    }
    void payloadFailuresAndInvalidJson() {
        HttpFixture server;
        server.respond = [](QByteArray request) { return HttpFixture::Response{request.contains("invalid") ? "oops" : "{\"ok\":false,\"message\":\"Output unavailable\"}"}; };
        ApiClient api(server.url()); QString error; bool done = false;
        api.get("/api/test", [&](QJsonObject, QString e) { error = e; done = true; });
        QTRY_VERIFY(done); QCOMPARE(error, QString("Output unavailable")); done = false;
        api.get("/api/invalid", [&](QJsonObject, QString e) { error = e; done = true; });
        QTRY_VERIFY(done); QVERIFY(error.contains("invalid JSON"));
    }
    void timeoutsDoNotRetryMutations() {
        HttpFixture server; server.respond = [](QByteArray) { return HttpFixture::Response{"{}", 200}; };
        ApiClient api(server.url()); bool done = false; QString error;
        api.post("/api/player/next", {}, [&](QJsonObject, QString e) { error = e; done = true; }, 40);
        QTRY_VERIFY(done); QVERIFY(error.contains("timed out")); QTest::qWait(220); QCOMPARE(server.requests.size(), 1);
    }
    void originAndSizeBounds() {
        HttpFixture server; ApiClient api(server.url()); bool done = false; QString error;
        api.get("https://example.invalid/api/test", [&](QJsonObject, QString e) { error = e; done = true; });
        QTRY_VERIFY(done); QVERIFY(error.contains("outside")); QCOMPARE(server.requests.size(), 0);
        server.respond = [](QByteArray) { return HttpFixture::Response{QByteArray(20000, 'a')}; }; done = false;
        api.bytes("/api/art", [&](QByteArray bytes, QString e) { QVERIFY(bytes.size() <= 1025); error = e; done = true; }, 1024);
        QTRY_VERIFY(done); QVERIFY(error.contains("size limit"));
    }
    void staleLibraryRepliesAndPagination() {
        HttpFixture server;
        server.respond = [](QByteArray req) {
            if (req.contains("q=new")) return HttpFixture::Response{"{\"albums\":[{\"id\":\"2\",\"title\":\"New\"}],\"total\":1}"};
            if (req.contains("offset=200")) return HttpFixture::Response{"{\"albums\":[],\"total\":5001}"};
            return HttpFixture::Response{"{\"albums\":[{\"id\":\"1\",\"title\":\"Stale\"}],\"total\":5001}", 160};
        };
        ApiClient api(server.url()); LibraryModel model(&api);
        model.reload(); model.reload({}, "title", "new");
        QTRY_COMPARE(model.rowCount(), 1); QCOMPARE(model.album(0)->id, QString("2"));
        QTest::qWait(200); QCOMPARE(model.album(0)->id, QString("2"));
        QCOMPARE(model.total(), 1);
        model.reload(); QTRY_VERIFY(!model.loading()); QCOMPARE(model.total(), 5001);
        QCOMPARE(model.rowCount(), 1); // Display total is independent of loaded row count.
        auto *temporary = new LibraryModel(&api); temporary->reload(); delete temporary;
        QTest::qWait(200); // Pending callbacks must not dereference a deleted model.
    }
    void libraryRecoversWhenBackendStartsLater() {
        HttpFixture server; int requests = 0;
        server.respond = [&requests](QByteArray) {
            if (++requests == 1) return HttpFixture::Response{"{}", 0, 503};
            return HttpFixture::Response{"{\"albums\":[{\"id\":\"9\",\"title\":\"Ready later\"}],\"total\":1}"};
        };
        ApiClient api(server.url()); LibraryModel library(&api); library.reload();
        QTRY_COMPARE(requests, 1); QTRY_COMPARE_WITH_TIMEOUT(library.rowCount(), 1, 5000);
        QCOMPARE(library.album(0)->id, QString("9")); QCOMPARE(requests, 2);
    }
    void paginatesBeyondFiveThousand() {
        HttpFixture server;
        server.respond = [](QByteArray req) {
            const QUrl url("http://localhost" + QString::fromUtf8(req.split(' ')[1]));
            const int offset = QUrlQuery(url).queryItemValue("offset").toInt();
            QJsonArray rows;
            for (int i = offset; i < qMin(5001, offset + 200); ++i) rows.append(QJsonObject{{"id", QString::number(i)}, {"title", "Album"}});
            return HttpFixture::Response{QJsonDocument(QJsonObject{{"albums", rows}, {"total", 5001}}).toJson()};
        };
        ApiClient api(server.url()); LibraryModel model(&api); model.reload();
        while (model.rowCount() < 5001) { QTRY_VERIFY(!model.loading()); model.loadNext(); }
        QTRY_VERIFY(!model.loading()); QCOMPARE(model.rowCount(), 5001); QCOMPARE(model.album(5000)->id, QString("5000"));
        const int requests = server.requests.size(); model.loadNext(); QTest::qWait(50); QCOMPARE(server.requests.size(), requests);
    }
    void imageDecodeAndBudget() {
        QImage image(420, 420, QImage::Format_RGB32); image.fill(Qt::blue);
        QByteArray png; QBuffer buffer(&png); buffer.open(QIODevice::WriteOnly); QVERIFY(image.save(&buffer, "PNG"));
        const auto art = ArtworkCache::decode(png, 128);
        QCOMPARE(art.cover.size(), QSize(128, 128)); QCOMPARE(art.reflection.height(), 64);
        QVERIFY(ArtworkCache::decode("not an image").cover.isNull());
        HttpFixture server; ApiClient api(server.url()); ArtworkCache cache(&api, 4);
        for (int i = 0; i < 5000; ++i) cache.insert(QString::number(i), art);
        QVERIFY(cache.bytesUsed() <= cache.budgetBytes()); QVERIFY(!cache.find("0")); QVERIFY(cache.find("4999"));
    }
    void backendSvgRgbaPaintRetainsItsColorAndAlpha() {
        const QByteArray svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"128\" height=\"128\">"
            "<rect width=\"128\" height=\"128\" fill=\"rgba(255,255,255,.86)\"/></svg>";
        const auto artwork = ArtworkCache::decode(svg, 128);
        QVERIFY(!artwork.cover.isNull());
        const auto color = artwork.cover.pixelColor(64, 64);
        QVERIFY(color.red() > 240 && color.green() > 240 && color.blue() > 240);
        QVERIFY(color.alpha() >= 215 && color.alpha() <= 225);
    }
    void artworkWorkIsBoundedAndDestructionSafe() {
        HttpFixture server; server.respond = [](QByteArray) { return HttpFixture::Response{"bad image", 60}; };
        ApiClient api(server.url()); auto *cache = new ArtworkCache(&api, 4);
        QStringList keys; for (int i = 0; i < 5000; ++i) keys.append("/api/art?id=" + QString::number(i));
        cache->prefetch(keys); QVERIFY(cache->activeJobs() <= 2);
        QTest::qWait(250); QVERIFY(server.requests.size() <= cache->prefetchCapacity()); delete cache;
        QTest::qWait(200);
    }
    void lowMemoryPrefetchSettlesWithoutEvictionLoop() {
        QImage image(420, 420, QImage::Format_RGB32); image.fill(Qt::darkBlue);
        QByteArray png; QBuffer buffer(&png); buffer.open(QIODevice::WriteOnly); QVERIFY(image.save(&buffer, "PNG"));
        HttpFixture server; server.respond = [png](QByteArray) { return HttpFixture::Response{png}; };
        ApiClient api(server.url()); ArtworkCache cache(&api, 4);
        QStringList keys; for (int i = 0; i < 20; ++i) keys.append("/api/art?id=" + QString::number(i));
        cache.prefetch(keys); QTRY_COMPARE(server.requests.size(), cache.prefetchCapacity()); QTRY_COMPARE(cache.activeJobs(), 0);
        const auto requests = server.requests.size(); QTest::qWait(120);
        QCOMPARE(server.requests.size(), requests);
        QVERIFY(cache.bytesUsed() <= cache.budgetBytes());
    }
    void coverPreviewsLoadBeforeDisplayArt() {
        QImage image(320, 320, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        QVERIFY(image.save(&buffer, "PNG"));
        HttpFixture server;
        QStringList requestedSizes;
        server.respond = [&](const QByteArray &request) {
            const auto url = QUrl::fromEncoded(request.split(' ').value(1));
            const auto size = QUrlQuery(url).queryItemValue("size");
            requestedSizes.append(size);
            return HttpFixture::Response{png, size == "320" ? 200 : 0};
        };
        ApiClient api(server.url());
        ArtworkCache cache(&api, 8, nullptr, 320);
        const QString cover = "/api/art?album_id=42";
        cache.prefetch({cover}, true);
        QTRY_VERIFY(cache.findPreview(cover));
        QCOMPARE(requestedSizes.size(), 1);
        QVERIFY(requestedSizes.first().toInt() <= 256);
        QVERIFY(!cache.findPreview(cover)->reflection.isNull());
        QVERIFY(!cache.find(cover));

        cache.prefetch({cover});
        QVERIFY(cache.findPreview(cover));
        QTRY_VERIFY(cache.find(cover));
        QCOMPARE(requestedSizes.last(), QString("320"));
        QCOMPARE(cache.find(cover)->cover.size(), QSize(320, 320));
    }
    void fastScrollUsesWarmFullSizeCoversWithPreviewFallback() {
        QImage source(640, 640, QImage::Format_RGB32);
        source.fill(Qt::darkBlue);
        QByteArray jpeg;
        QBuffer buffer(&jpeg);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(source.save(&buffer, "JPEG"));
        HttpFixture server;
        int foregroundDisplayReads = 0;
        server.respond = [&](const QByteArray &request) -> HttpFixture::Response {
            const QUrlQuery params(QUrl::fromEncoded(request.split(' ').value(1)));
            if (params.queryItemValue("cached") == "1") {
                if (params.queryItemValue("album_id") == "3") return {"", 0, 404};
            } else if (params.queryItemValue("size") == "600") {
                ++foregroundDisplayReads;
            }
            return {jpeg};
        };
        ApiClient api(server.url());
        ArtworkCache cache(&api, 48, nullptr, 600);
        const QString centre = "/api/art?album_id=1";
        const QString side = "/api/art?album_id=2";
        const QString cold = "/api/art?album_id=3";
        cache.prefetch({centre, side, cold}, true);
        QTRY_VERIFY(cache.find(centre));
        QTRY_VERIFY(cache.find(side));
        QTRY_VERIFY(cache.findPreview(cold));
        QCOMPARE(cache.find(side)->cover.size(), QSize(600, 600));
        QVERIFY(!cache.find(cold));
        QCOMPARE(foregroundDisplayReads, 0);

        QImage tiny(40, 40, QImage::Format_RGB32);
        tiny.fill(Qt::darkBlue);
        QByteArray lowRes;
        QBuffer tinyBuffer(&lowRes);
        QVERIFY(tinyBuffer.open(QIODevice::WriteOnly));
        QVERIFY(tiny.save(&tinyBuffer, "JPEG"));
        QCOMPARE(ArtworkCache::decode(lowRes, 600).cover.size(), QSize(40, 40));
    }
    void coverFlowPrioritizesTheDestinationPreview() {
        QImage image(128, 128, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        QVERIFY(image.save(&buffer, "PNG"));
        QJsonArray albums;
        for (int id = 1; id <= 80; ++id) {
            albums.append(QJsonObject{{"id", id}, {"title", QString("Album %1").arg(id)},
                                      {"artUrl", QString("/api/art?album_id=%1").arg(id)}});
        }
        HttpFixture server;
        server.respond = [&](const QByteArray &request) {
            if (request.startsWith("GET /api/library/albums"))
                return HttpFixture::Response{QJsonDocument(QJsonObject{{"albums", albums}, {"total", int(albums.size())}}).toJson()};
            return HttpFixture::Response{png};
        };
        ApiClient api(server.url());
        LibraryModel library(&api);
        ArtworkCache cache(&api, 8, nullptr, 320);
        CoverFlowWidget widget(&library, &cache);
        widget.resize(800, 480);
        widget.show();
        library.reload();
        QTRY_COMPARE(library.rowCount(), 80);
        QTRY_COMPARE(cache.activeJobs(), 0);
        server.requests.clear();

        widget.select(65);
        const QString destination = "/api/art?album_id=66";
        QTRY_VERIFY(cache.find(destination));
        const auto firstBatch = server.requests.mid(0, 2);
        QVERIFY(std::any_of(firstBatch.cbegin(), firstBatch.cend(), [](const QByteArray &request) {
            const auto url = QUrl::fromEncoded(request.split(' ').value(1));
            const QUrlQuery query(url);
            return url.path() == "/api/art" && query.queryItemValue("album_id") == "66"
                && query.queryItemValue("size").toInt() == 320;
        }));
    }
    void coverNavigationAndIdlePainting() {
        HttpFixture server; ApiClient api(server.url()); LibraryModel library(&api); library.setDemo();
        ArtworkCache cache(&api); CoverFlowWidget widget(&library, &cache);
        widget.resize(800, 400); widget.show(); widget.setFocus();
        QTest::qWait(50); QVERIFY(!widget.animating());
        QTest::keyClick(&widget, Qt::Key_Right); QVERIFY(widget.animating());
        QTRY_VERIFY(!widget.animating()); QCOMPARE(widget.currentIndex(), 1);
        widget.select(9); widget.select(12); QTRY_VERIFY(!widget.animating()); QCOMPARE(widget.currentIndex(), 12);
        QTest::qWait(50); const auto paints = widget.paintCount(); QTest::qWait(150);
        QCOMPARE(widget.paintCount(), paints);
        widget.setReducedMotion(true); widget.select(4); QVERIFY(!widget.animating()); QCOMPARE(widget.currentIndex(), 4);
        QSignalSpy opened(&widget, &CoverFlowWidget::activated); QTest::keyClick(&widget, Qt::Key_Return); QCOMPARE(opened.count(), 1);
        const auto frame = widget.grab().toImage(); QVERIFY(!frame.isNull());
        // The 260 px centre cover spans x=270 to x=530. The neighbouring
        // covers should be clickable immediately beyond either edge.
        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(538, 150));
        QCOMPARE(widget.currentIndex(), 5);
        widget.select(4);
        widget.repaint();
        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(262, 150));
        QCOMPARE(widget.currentIndex(), 3);
    }
    void trackpadBurstKeepsPaintingBeforeTheGestureEnds() {
        HttpFixture server;
        ApiClient api(server.url());
        LibraryModel library(&api);
        library.setDemo();
        ArtworkCache cache(&api);
        CoverFlowWidget widget(&library, &cache);
        widget.resize(800, 400);
        widget.show();
        auto scroll = [&widget](QPoint pixels, QPoint angle, Qt::ScrollPhase phase) {
            QWheelEvent event(QPointF(400, 150), QPointF(400, 150), pixels, angle,
                              Qt::NoButton, Qt::NoModifier, phase, false);
            QCoreApplication::sendEvent(&widget, &event);
        };
        QTest::qWait(40);
        const auto paints = widget.paintCount();
        scroll({0, -13}, {}, Qt::ScrollBegin);
        QCOMPARE(widget.currentIndex(), 0);
        // Span several 33 ms Linux paint ticks while packets are still arriving.
        for (int packet = 1; packet < 25; ++packet) {
            QTest::qWait(5);
            scroll({0, -13}, {}, Qt::ScrollUpdate);
        }
        QCOMPARE(widget.currentIndex(), 5);
        QVERIFY(widget.animating());
        QVERIFY(widget.paintCount() > paints);
        QVERIFY(widget.visualPosition() > 0. && widget.visualPosition() < 6.);
        scroll({0, -13}, {}, Qt::ScrollMomentum);
        scroll({}, {}, Qt::ScrollEnd);
        QTRY_VERIFY(!widget.animating());
        QCOMPARE(widget.visualPosition(), 6.);
        scroll({}, {0, 120}, Qt::NoScrollPhase);
        QCOMPARE(widget.currentIndex(), 5);
        QTRY_VERIFY(!widget.animating());

        scroll({0, -200}, {}, Qt::ScrollBegin);
        for (int packet = 1; packet < 5; ++packet) {
            QTest::qWait(9);
            scroll({0, -200}, {}, Qt::ScrollUpdate);
        }
        scroll({}, {}, Qt::ScrollEnd);
        QCOMPARE(widget.currentIndex(), 11);
        QVERIFY(widget.animating());
        QTRY_VERIFY(!widget.animating());
        QCOMPARE(widget.visualPosition(), 11.);

        // Windows Precision Touchpad horizontal WM_MOUSEHWHEEL sends sub-120 angleDelta.x packets with NoScrollPhase.
        for (int packet = 0; packet < 4; ++packet) {
            scroll({}, {20, 0}, Qt::NoScrollPhase);
        }
        QCOMPARE(widget.currentIndex(), 10);
        QTRY_VERIFY(!widget.animating());
        QTest::qWait(220);

        // Two-finger precision touchpad scroll inside TrackDrawer scrolls smoothly per sub-120 packet.
        QVector<Track> manyTracks;
        for (int i = 0; i < 20; ++i) {
            Track t;
            t.file = QString("album/t%1.flac").arg(i);
            t.title = QString("Song %1").arg(i + 1);
            t.trackNumber = QString::number(i + 1);
            t.duration = 180;
            manyTracks.append(t);
        }
        TrackDrawer drawer(&widget, "Album", "2024", manyTracks, true);
        drawer.open();
        auto *drawerList = drawer.findChild<QListView *>();
        QVERIFY(drawerList && drawerList->verticalScrollBar());
        QCOMPARE(drawerList->verticalScrollBar()->value(), 0);
        for (int packet = 0; packet < 5; ++packet) {
            QWheelEvent wheel(QPointF(80, 80), drawerList->viewport()->mapToGlobal(QPoint(80, 80)),
                              QPoint(), QPoint(0, -18), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(drawerList->viewport(), &wheel);
        }
        QVERIFY(drawerList->verticalScrollBar()->value() > 50);
    }
    void coverStackFitsViewport() {
        HttpFixture server;
        ApiClient api(server.url());
        LibraryModel library(&api);
        library.setDemo();
        ArtworkCache cache(&api);
        CoverFlowWidget widget(&library, &cache);
        widget.resize(480, 400);
        widget.select(7, false);
        const int narrowCount = widget.visibleCoverCount();
        widget.resize(1440, 400);
        QVERIFY(widget.visibleCoverCount() > narrowCount);
        widget.resize(480, 400);
        QCOMPARE(widget.visibleCoverCount(), narrowCount);
        QCOMPARE(widget.currentIndex(), 7);

        // With room in the artwork budget, a wide viewport shows more than the
        // reference eight covers per side and fades only at the screen edge.
        HttpFixture wideServer;
        wideServer.respond = [](const QByteArray &) {
            QByteArray body = R"({"albums":[)";
            for (int i = 0; i < 50; ++i) {
                if (i > 0) body += ',';
                body += QString(R"({"id":"%1","title":"Album %1","artist":"Artist","year":"2026","artUrl":"/api/art?id=%1"})")
                    .arg(i + 1).toUtf8();
            }
            body += R"(],"total":50})";
            return HttpFixture::Response{body};
        };
        ApiClient wideApi(wideServer.url());
        LibraryModel wideLibrary(&wideApi);
        wideLibrary.reload();
        QTRY_COMPARE(wideLibrary.rowCount(), 50);
        ArtworkCache roomy(&wideApi, 32);
        CoverFlowWidget wide(&wideLibrary, &roomy);
        wide.resize(480, 400);
        wide.select(25, false);
        QCOMPARE(wide.sideSlots(), coverSideSlots);
        wide.resize(1440, 400);
        QVERIFY(wide.sideSlots() > coverSideSlots);
        QVERIFY(wide.sideSlots() <= (roomy.prefetchCapacity() - 1) / 2);
        QVERIFY(wide.visibleCoverCount() > 2 * coverSideSlots + 1);
        QCOMPARE(wide.currentIndex(), 25);

    }
    void firstNeighboursTurnAndReflectOnTheSameFloor() {
        const auto centre = projectCover(coverPose(0.), 100., {});
        const auto right = projectCover(coverPose(1.), 100., {});
        const auto left = projectCover(coverPose(-1.), 100., {});
        QVERIFY(right.face[0].x() < centre.face[1].x());
        QVERIFY(qAbs((right.face[1].x() - centre.face[1].x()) - 59.8) < 0.3);
        QVERIFY(right.face[2].y() > 97. && right.face[2].y() < 100.);
        QVERIFY(right.face[3].y() < 88.);
        QCOMPARE(right.face[2].y(), left.face[3].y());
        QCOMPARE(right.face[3].y(), left.face[2].y());
        for (const auto &card : {left, centre, right}) {
            for (const int edge : {0, 1}) {
                const auto foot = card.face[3 - edge];
                const auto reflection = card.reflection[edge];
                QCOMPARE(reflection.x(), foot.x());
                QVERIFY(reflection.y() > foot.y() && reflection.y() - foot.y() < 1.);
                const double height = card.face[3 - edge].y() - card.face[edge].y();
                const double reflectedHeight = card.reflection[3 - edge].y() - reflection.y();
                QVERIFY(qAbs(reflectedHeight / height - .5) < .001);
            }
        }
    }
    void dynamicDoesNotAddAnotherIntervalAfterSlowPaint() {
        struct SlowPaint : QObject {
            bool eventFilter(QObject *object, QEvent *event) override {
                if (event->type() == QEvent::Paint && static_cast<CoverFlowWidget *>(object)->animating()) {
                    ++frames;
                    QThread::msleep(36);
                }
                return false;
            }
            int frames = 0;
        };
        ApiClient api(QUrl("http://127.0.0.1:8080"));
        LibraryModel library(&api);
        ArtworkCache artwork(&api);
        CoverFlowWidget flow(&library, &artwork);
        library.setDemo();
        flow.resize(800, 480);
        flow.show();
        SlowPaint delay;
        flow.installEventFilter(&delay);
        flow.setFrameRate(0);
        quint64 paintsAtSettle = 0;
        connect(&flow, &CoverFlowWidget::navigationSettled, &delay, [&] { paintsAtSettle = flow.paintCount(); });
        flow.select(1);
        QTRY_VERIFY_WITH_TIMEOUT(!flow.animating(), 3000);
        QCOMPARE(flow.currentIndex(), 1);
        QVERIFY2(delay.frames >= 8, qPrintable(QString("Only %1 frames with simulated 36 ms paint").arg(delay.frames)));
        // The final settled frame is posted after navigationSettled.
        QVERIFY(paintsAtSettle > 0);
        QTRY_VERIFY(flow.paintCount() > paintsAtSettle);
        const auto paints = flow.paintCount();
        QTest::qWait(140);
        QCOMPARE(flow.paintCount(), paints);
    }

    void fullAnimationPaintsAndMonitorStopsWhenOff() {
        HttpFixture server;
        MainWindow window(server.url(), true);
        window.show();
        auto *flow = window.coverFlow();
        QCOMPARE(flow->animationMode(), AnimationMode::Full);
        auto *monitor = window.findChild<PerformanceMonitor *>();
        QVERIFY(monitor);
        QCOMPARE(monitor->mode(), MonitorMode::Off);
        monitor->setMode(MonitorMode::Detailed);
        QVERIFY(monitor->text().contains("0 FPS (idle)"));
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("test.csv");
        monitor->startRecording(path);
        flow->select(2);
        QVERIFY(flow->animating());
        QTest::qWait(180);
        const auto active = flow->takeFrameSample();
        QVERIFY(active.count > 0);
        QVERIFY(active.activeNs > 0 && active.peakNs > 0);
        QTRY_VERIFY(!flow->animating());
        QTest::qWait(1100);
        monitor->setMode(MonitorMode::Off);
        QVERIFY(!monitor->isVisible() && !monitor->recording());
        QFile report(path);
        QVERIFY(report.open(QIODevice::ReadOnly));
        const auto csv = report.readAll();
        QVERIFY(csv.contains("animation_fps,frame_count,active_animation_ms"));
        QVERIFY(csv.count('\n') >= 2);
        flow->select(1);
        QTest::qWait(120);
        QCOMPARE(flow->takeFrameSample().count, 0);
    }
    void motionTurnsFirstAndGlidesToTheRestingGeometry() {
        const auto side = coverPose(1.);
        const auto center = coverPose(0.);
        const auto incoming = animateCover(side, center, .28);
        QCOMPARE(incoming.yaw, 0.);
        QVERIFY(incoming.x > 0.);
        QVERIFY(incoming.depth > 0.);
        double lastX = side.x;
        for (int ms = 0; ms <= 420; ++ms) {
            const auto pose = animateCover(side, center, ms / 1000.);
            QVERIFY(pose.x <= lastX && pose.x >= center.x);
            QVERIFY(qAbs(pose.depth / side.depth - pose.x / side.x) < .00001);
            lastX = pose.x;
        }
        const auto settled = animateCover(side, center, coverMoveDuration);
        QCOMPARE(projectCover(settled, 100., {}).face, projectCover(center, 100., {}).face);
        QCOMPARE(projectCover(settled, 100., {}).reflection, projectCover(center, 100., {}).reflection);

        const auto departure = animateCover(center, coverPose(-1.), .12);
        const auto retarget = animateCover(departure, coverPose(-2.), 0.);
        QCOMPARE(retarget.x, departure.x);
        QCOMPARE(retarget.yaw, departure.yaw);
        QCOMPARE(retarget.depth, departure.depth);
        QCOMPARE(projectCover(retarget, 100., {}).face, projectCover(departure, 100., {}).face);
    }
    void dualRateAnimationAndStackSafeOrder() {
        // Verify normalized iTunes 10.7 side geometry: 60 deg yaw, 97% outer front
        // height (no upward stretch above centre top), ~66.8% inner edge height.
        const auto centre = projectCover(coverPose(0.), 100., {});
        const auto right = projectCover(coverPose(1.), 100., {});
        const double outerHeight = right.face[2].y() - right.face[1].y();
        const double innerHeight = right.face[3].y() - right.face[0].y();
        QVERIFY(qAbs(outerHeight - 97.0) < 0.2);
        QVERIFY(qAbs(innerHeight - 66.8) < 0.4);
        QVERIFY(right.face[1].y() > centre.face[1].y());
        QVERIFY(right.face[2].y() < centre.face[2].y());

        // Dual-rate exponential decay: rotation settles faster than spatial glide,
        // and both converge cleanly to exact centre target.
        CoverPose pose = coverPose(1.);
        const CoverPose target = coverPose(0.);
        double dtSmooth = coverAnimDtInitialSec;
        bool moving = true;
        int frames = 0;
        for (; frames < 200 && moving; ++frames) {
            dtSmooth = smoothCoverDelta(dtSmooth, 1. / 60., frames == 0);
            moving = stepCoverPose(pose, target, dtSmooth, 300.);
            if (frames == 8) {
                const double yawFrac = std::abs(pose.yaw) / std::abs(coverPose(1.).yaw);
                const double xFrac = std::abs(pose.x) / std::abs(coverPose(1.).x);
                QVERIFY2(yawFrac < xFrac, "Yaw must damp faster than horizontal glide");
            }
        }
        QVERIFY(!moving);
        QVERIFY(frames >= 15 && frames <= 80);
        QCOMPARE(pose.x, 0.);
        QCOMPARE(pose.depth, 0.);
        QCOMPARE(pose.yaw, 0.);

        // Stack-safe painter's order during a rapid multi-album jump (0 -> 5):
        // rel=+2 must draw behind rel=+1, rel=+1 must draw behind rel=0,
        // while an outgoing centre cover closer in depth stays in front until handover.
        const CoverPose sideNear = coverPose(1.);
        const CoverPose sideFar = coverPose(2.);
        const CoverPose incomingCenter{0.3, 0.25, 0.1};
        const CoverPose outgoingCenter{-0.4, 0.10, -0.3};
        QVERIFY(coverDrawsBehind(7, sideFar, 6, sideNear, 5, incomingCenter.depth));
        QVERIFY(coverDrawsBehind(6, sideNear, 5, incomingCenter, 5, incomingCenter.depth));
        QVERIFY(coverDrawsBehind(5, incomingCenter, 0, outgoingCenter, 5, incomingCenter.depth));
        const CoverPose recedingCenter{-0.8, 0.35, -0.8};
        QVERIFY(coverDrawsBehind(0, recedingCenter, 5, incomingCenter, 5, incomingCenter.depth));

        // Gentle outer-edge fade: main visible stack stays at 1.0, far outer slots fade to 0.0.
        QCOMPARE(coverEdgeFade(coverPose(0.).x), 1.0);
        QCOMPARE(coverEdgeFade(coverPose(1.).x), 1.0);
        QCOMPARE(coverEdgeFade(coverPose(5.).x), 1.0);
        QVERIFY(coverEdgeFade(coverPose(7.).x) > 0.0 && coverEdgeFade(coverPose(7.).x) < 1.0);
        QCOMPARE(coverEdgeFade(coverPose(9.).x), 0.0);

        // A wider viewport continues the same uniform stack: the reference
        // slots keep identical poses and the fade band moves to the stack end.
        for (int slot = -coverSideSlots; slot <= coverSideSlots; ++slot) {
            const auto reference = coverPose(double(slot));
            const auto wide = coverPose(double(slot), 14);
            QCOMPARE(wide.x, reference.x);
            QCOMPARE(wide.depth, reference.depth);
            QCOMPARE(wide.yaw, reference.yaw);
            QCOMPARE(coverEdgeFade(reference.x, coverSideSlots), coverEdgeFade(reference.x));
        }
        QVERIFY(qFuzzyCompare(coverPose(10., 14).x - coverPose(9., 14).x,
                              coverPose(3.).x - coverPose(2.).x));
        QCOMPARE(coverEdgeFade(coverPose(11., 14).x, 14), 1.0);
        QVERIFY(coverEdgeFade(coverPose(13., 14).x, 14) > 0.0 && coverEdgeFade(coverPose(13., 14).x, 14) < 1.0);
        QCOMPARE(coverEdgeFade(coverPose(13., 14).x, 14), coverEdgeFade(coverPose(7.).x));
        QCOMPARE(coverEdgeFade(coverPose(15., 14).x, 14), 0.0);
        QCOMPARE(coverVisibleSideSlots(1.0), coverSideSlots);
        QVERIFY(coverVisibleSideSlots(3.0) >= 13);
        QVERIFY(coverVisibleSideSlots(4.0) > coverVisibleSideSlots(3.0));

        // Fast jump far beyond the visible stacks (target row 30): a right-stack
        // inner cover must still paint over the outer cover beside it.
        const CoverPose farTarget = coverPose(double(coverActiveWindowRadius + 1));
        QVERIFY(coverDrawsBehind(12, coverPose(2.), 11, coverPose(1.), 30, farTarget.depth));
        QVERIFY(coverDrawsBehind(9, coverPose(-2.), 10, coverPose(-1.), 30, farTarget.depth));
        QVERIFY(!coverDrawsBehind(11, coverPose(1.), 12, coverPose(2.), 30, farTarget.depth));

        // Coverflow-research (9428f12) per-cover Z-buffer rules & NDC depths:
        // center transition zone uses LESS, side stacks use ALWAYS, and NDC Z
        // is strictly closer at center than side outer edge < side inner edge.
        QCOMPARE(coverDepthMode(coverPose(0.).x), CoverDepthMode::Less);
        QCOMPARE(coverDepthMode(0.5), CoverDepthMode::Less);
        QCOMPARE(coverDepthMode(-0.5), CoverDepthMode::Less);
        QCOMPARE(coverDepthMode(coverPose(1.).x), CoverDepthMode::Always);
        QCOMPARE(coverDepthMode(coverPose(-1.).x), CoverDepthMode::Always);
        QCOMPARE(coverDepthMode(coverPose(8.).x), CoverDepthMode::Always);
        const auto leftQuad = projectCover(coverPose(-1.), 100., {});
        QVERIFY(centre.leftNdcZ > 0.0 && centre.leftNdcZ < 1.0);
        QCOMPARE(centre.leftNdcZ, centre.rightNdcZ);
        QVERIFY(centre.leftNdcZ < right.rightNdcZ);
        QVERIFY(right.rightNdcZ < right.leftNdcZ);
        QCOMPARE(leftQuad.leftNdcZ, right.rightNdcZ);
        QCOMPARE(leftQuad.rightNdcZ, right.leftNdcZ);
        QVERIFY(coverDrawsOutsideIn(12, coverPose(2.), 11, coverPose(1.)));
        QVERIFY(coverDrawsOutsideIn(11, coverPose(1.), 10, coverPose(0.)));
    }
    void nearerReflectionHidesItsNeighbour() {
        HttpFixture server;
        server.respond = [](const QByteArray &) {
            return HttpFixture::Response{R"({"albums":[
                {"id":"1","title":"Far left","artUrl":"/api/art?id=1"},
                {"id":"2","title":"Near left","artUrl":"/api/art?id=2"},
                {"id":"3","title":"Centre","artUrl":"/api/art?id=3"},
                {"id":"4","title":"Near right","artUrl":"/api/art?id=4"},
                {"id":"5","title":"Far right","artUrl":"/api/art?id=5"}],"total":5})"};
        };
        ApiClient api(server.url());
        LibraryModel library(&api);
        library.reload();
        QTRY_COMPARE(library.rowCount(), 5);
        ArtworkCache cache(&api);
        for (int row = 0; row < library.rowCount(); ++row) {
            QColor color = row == 0 || row == 4 ? Qt::red : Qt::green;
            QImage cover(16, 16, QImage::Format_ARGB32_Premultiplied);
            cover.fill(color);
            QImage reflection(16, 8, QImage::Format_ARGB32_Premultiplied);
            color.setAlpha(96);
            reflection.fill(color);
            cache.insert(library.album(row)->artUrl, {cover, reflection});
        }
        CoverFlowWidget widget(&library, &cache);
        widget.resize(800, 400);
        widget.select(2, false);
        const auto frame = widget.grab().toImage();
        const auto reflectedPixel = [&frame](int x) {
            const auto scale = frame.devicePixelRatio();
            return frame.pixelColor(qRound(x * scale), qRound(300 * scale));
        };
        // Red is still visible farther out, but cannot tint the translucent green.
        QCOMPARE(reflectedPixel(710), QColor(96, 0, 0));
        QCOMPARE(reflectedPixel(545), QColor(0, 96, 0));
        QCOMPARE(reflectedPixel(630), reflectedPixel(545));
        QCOMPARE(reflectedPixel(170), reflectedPixel(255));
    }
    void glassSamplesArtworkAndPlaybackAddsNoCoverOutline() {
        HttpFixture server;
        server.respond = [](const QByteArray &) {
            return HttpFixture::Response{R"({"albums":[{"id":1,"title":"Cover","artUrl":"/api/art?id=1"}],"total":1})"};
        };
        ApiClient api(server.url());
        LibraryModel library(&api);
        library.reload();
        QTRY_COMPARE(library.rowCount(), 1);
        ArtworkCache cache(&api);
        QImage cover(16, 16, QImage::Format_ARGB32_Premultiplied);
        for (int x = 0; x < cover.width(); ++x) {
            for (int y = 0; y < cover.height(); ++y)
                cover.setPixelColor(x, y, x < 8 ? Qt::red : Qt::green);
        }
        cache.insert(library.album(0)->artUrl, {cover, {}});
        CoverFlowWidget widget(&library, &cache);
        widget.resize(800, 400);
        widget.show();
        const QRect area = widget.centreCoverRect().adjusted(-3, -3, 3, 3).intersected(widget.rect());
        const auto before = widget.grab(area).toImage();
        PlayerState playback;
        playback.state = "play";
        playback.track.file = "a/song.flac";
        playback.track.albumId = "1";
        widget.setPlayback(playback);
        QCOMPARE(widget.grab(area).toImage(), before);

        FrostedPanel panel(&widget, QColor(10, 10, 20, 155));
        panel.setGeometry(350, 30, 100, 90);
        panel.show();
        const auto center = [&] {
            const auto image = panel.grab().toImage();
            return image.pixelColor(image.width() / 2, image.height() / 2);
        };
        // A matte fill would have no saturated red or green. The source has
        // a hard split, so seeing both colours at the split also tests blur.
        QTRY_VERIFY(center().red() >= 25 && center().green() >= 25);

        FrostedMenu menu(&widget, &widget);
        menu.addAction("Menu");
        menu.popup(widget.mapToGlobal(QPoint(420, 100)));
        QVERIFY(!menu.mask().isEmpty());
        QVERIFY(!menu.mask().contains(QPoint(0, 0)));
        QVERIFY(menu.mask().contains(menu.rect().center()));
        const auto backdrop = [&] {
            const auto image = menu.grab().toImage();
            return image.pixelColor(image.width() / 2, qRound(7 * image.devicePixelRatio()));
        };
        QTRY_VERIFY(backdrop().green() > backdrop().red() + 30);
        menu.hide();
    }
    void artworkGpuOnlyAndFastWheelAxisLock() {
        QImage image(160, 160, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        QVERIFY(image.save(&buffer, "PNG"));

        const auto gpuArt = ArtworkCache::decode(png, 128, false);
        QCOMPARE(gpuArt.cover.size(), QSize(128, 128));
        QVERIFY(gpuArt.reflection.isNull());
        QVERIFY(gpuArt.motionCover.isNull());
        QVERIFY(gpuArt.motionReflection.isNull());

        HttpFixture server;
        ApiClient api(server.url());
        ArtworkCache cache(&api, 8);
        LibraryModel library(&api);
        library.setDemo();
        CoverFlowWidget widget(&library, &cache);
        widget.resize(800, 400);
        widget.show();
        // Fast vertical wheel flick (|angleDelta| >= 120) must lock the axis so
        // an interleaved horizontal packet cannot jump the cover back.
        auto sendAngle = [&widget](QPoint angle) {
            QWheelEvent event(QPointF(400, 150), QPointF(400, 150), {}, angle,
                              Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(&widget, &event);
        };
        sendAngle({0, -240});
        QCOMPARE(widget.currentIndex(), 2);
        sendAngle({240, 0});
        QCOMPARE(widget.currentIndex(), 2);
        sendAngle({0, -120});
        QCOMPARE(widget.currentIndex(), 3);
    }
#ifdef Q_OS_WIN
    void windowsSessionPersistsAndRestores() {
        QSettings().remove("windows/windowGeometry");
        QSettings().remove("windows/windowMaximized");
        QSettings().remove("windows/session");
        HttpFixture server;
        server.respond = [](const QByteArray &req) {
            if (req.startsWith("GET /api/library/albums")) {
                return HttpFixture::Response{R"({"albums":[{"id":"1","title":"One"},{"id":"2","title":"Two"},{"id":"3","title":"Three"}],"total":3})"};
            }
            return HttpFixture::Response{"{}"};
        };
        {
            MainWindow first(server.url());
            first.resize(920, 560);
            first.show();
            auto *library = first.findChild<LibraryModel *>();
            QVERIFY(library);
            QTRY_COMPARE(library->rowCount(), 3);
            first.coverFlow()->select(2, false);
            QCOMPARE(first.coverFlow()->currentIndex(), 2);
            first.close();
        }
        QSettings saved;
        QVERIFY(!saved.value("windows/windowGeometry").toByteArray().isEmpty());
        QCOMPARE(saved.value("windows/session/selectedRow").toInt(), 2);
        QCOMPARE(saved.value("windows/session/selectedAlbumId").toString(), QString("3"));
        {
            MainWindow second(server.url());
            second.show();
            auto *library = second.findChild<LibraryModel *>();
            QVERIFY(library);
            QTRY_COMPARE(library->rowCount(), 3);
            QTRY_COMPARE(second.coverFlow()->currentIndex(), 2);
        }
        QSettings().remove("windows/windowGeometry");
        QSettings().remove("windows/windowMaximized");
        QSettings().remove("windows/session");
    }
#endif
    void albumRailButtonsFillRadiusAndShowPressFeedback() {
        MainWindow window(QUrl("http://127.0.0.1:1"), true);
        window.resize(920, 560);
        window.show();
        auto *rail = window.findChild<QFrame *>("albumRail");
        auto *back = window.findChild<QToolButton *>("albumBack");
        auto *forward = window.findChild<QToolButton *>("albumForward");
        QVERIFY(rail && back && forward);
        QCOMPARE(rail->layout()->contentsMargins(), QMargins(0, 0, 0, 0));
        QCOMPARE(back->height(), 14);
        QCOMPARE(forward->height(), 14);
        const QImage idle = forward->grab().toImage();
        forward->setDown(true);
        const QImage pressed = forward->grab().toImage();
        forward->setDown(false);
        QVERIFY(idle != pressed);
    }

    void navidromeTabConnectsAndSwitchesSourceWithoutRestart() {
        HttpFixture server;
        QJsonObject connectPayload;
        QJsonObject sourcePayload;
        bool disconnected = false;
        server.respond = [&](const QByteArray &req) {
            if (req.startsWith("GET /api/navidrome/status ")) {
                return HttpFixture::Response{QJsonDocument(QJsonObject{
                    {"ok", true}, {"configured", false}, {"connected", false}, {"syncing", false},
                    {"url", ""}, {"username", ""}, {"hasPassword", false}, {"sourceMode", "all"},
                    {"albumCount", 0}, {"trackCount", 0}
                }).toJson(QJsonDocument::Compact)};
            }
            if (req.startsWith("POST /api/navidrome/connect ")) {
                connectPayload = QJsonDocument::fromJson(req.mid(req.indexOf("\r\n\r\n") + 4)).object();
                return HttpFixture::Response{QJsonDocument(QJsonObject{
                    {"ok", true}, {"configured", true}, {"connected", true}, {"syncing", false},
                    {"url", "http://127.0.0.1:4533"}, {"username", "alice"}, {"hasPassword", true},
                    {"sourceMode", "all"}, {"albumCount", 4}, {"trackCount", 42},
                    {"message", "Connected to Navidrome."}
                }).toJson(QJsonDocument::Compact)};
            }
            if (req.startsWith("POST /api/navidrome/source ")) {
                sourcePayload = QJsonDocument::fromJson(req.mid(req.indexOf("\r\n\r\n") + 4)).object();
                return HttpFixture::Response{QJsonDocument(QJsonObject{
                    {"ok", true}, {"configured", true}, {"connected", true}, {"syncing", false},
                    {"url", "http://127.0.0.1:4533"}, {"username", "alice"}, {"hasPassword", true},
                    {"sourceMode", "navidrome"}, {"albumCount", 4}, {"trackCount", 42},
                    {"message", "Showing Navidrome library."}
                }).toJson(QJsonDocument::Compact)};
            }
            if (req.startsWith("POST /api/navidrome/disconnect ")) {
                disconnected = true;
                return HttpFixture::Response{QJsonDocument(QJsonObject{
                    {"ok", true}, {"configured", false}, {"connected", false}, {"syncing", false},
                    {"url", ""}, {"username", ""}, {"hasPassword", false}, {"sourceMode", "all"},
                    {"albumCount", 0}, {"trackCount", 0}, {"message", "Disconnected from Navidrome."}
                }).toJson(QJsonDocument::Compact)};
            }
            return HttpFixture::Response{"{}"};
        };
        ApiClient api(server.url());
        SettingsDialog dialog(&api, {});
        int sourceChanges = 0;
        connect(&dialog, &SettingsDialog::librarySourceChanged, [&] { ++sourceChanges; });
        dialog.open();
        auto *tabs = dialog.findChild<QTabWidget *>();
        QVERIFY(tabs);
        QCOMPARE(tabs->tabText(2), QString("Navidrome"));
        tabs->setCurrentIndex(2);
        auto *urlEdit = dialog.findChild<QLineEdit *>("navidromeUrl");
        auto *userEdit = dialog.findChild<QLineEdit *>("navidromeUsername");
        auto *passEdit = dialog.findChild<QLineEdit *>("navidromePassword");
        auto *sourceCombo = dialog.findChild<QComboBox *>("navidromeSourceMode");
        auto *connectBtn = dialog.findChild<QPushButton *>("navidromeConnect");
        auto *disconnectBtn = dialog.findChild<QPushButton *>("navidromeDisconnect");
        QVERIFY(urlEdit && userEdit && passEdit && sourceCombo && connectBtn && disconnectBtn);
        urlEdit->setText("http://127.0.0.1:4533");
        userEdit->setText("alice");
        passEdit->setText("secret");
        connectBtn->click();
        QTRY_COMPARE(connectPayload["url"].toString(), QString("http://127.0.0.1:4533"));
        QCOMPARE(connectPayload["username"].toString(), QString("alice"));
        QCOMPARE(connectPayload["password"].toString(), QString("secret"));
        QTRY_VERIFY(sourceChanges >= 1);
        QVERIFY(passEdit->text().isEmpty());
        const int navIdx = sourceCombo->findData("navidrome");
        QVERIFY(navIdx >= 0);
        sourceCombo->setCurrentIndex(navIdx);
        emit sourceCombo->activated(navIdx);
        QTRY_COMPARE(sourcePayload["sourceMode"].toString(), QString("navidrome"));
        QTRY_VERIFY(sourceChanges >= 2);
        disconnectBtn->click();
        QTRY_VERIFY(disconnected);
        QTRY_VERIFY(sourceChanges >= 3);
    }

    void artworkTierScalesWithRamCpuAndGpu() {
        constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
        const QJsonObject atom{{"physicalMemoryBytes", 1.0 * kGiB}, {"availableMemoryBytes", 0.5 * kGiB}, {"logicalProcessors", 2}};
        QCOMPARE(recommendedArtworkTierPx(atom, true), 320);
        QCOMPARE(recommendedMicroThumbnailPx(atom, true), 64);
        QVERIFY(recommendedArtworkBudgetMiB(atom) <= 32);

        const QJsonObject mid{{"physicalMemoryBytes", 2.0 * kGiB}, {"availableMemoryBytes", 1.0 * kGiB}, {"logicalProcessors", 2}};
        QCOMPARE(recommendedArtworkTierPx(mid, true), 420);
        QCOMPARE(recommendedMicroThumbnailPx(mid, true), 64);

        const QJsonObject pi4{{"physicalMemoryBytes", 3792.0 * 1024.0 * 1024.0}, {"availableMemoryBytes", 3094.0 * 1024.0 * 1024.0}, {"logicalProcessors", 4}};
        QCOMPARE(recommendedArtworkTierPx(pi4, true), 600);
        QVERIFY(recommendedArtworkBudgetMiB(pi4) >= 90);

        const QJsonObject desktop{{"physicalMemoryBytes", 16.0 * kGiB}, {"availableMemoryBytes", 10.0 * kGiB}, {"logicalProcessors", 8}};
        QCOMPARE(recommendedArtworkTierPx(desktop, true), 600);
        QCOMPARE(recommendedMicroThumbnailPx(desktop, true), 256);
        QCOMPARE(recommendedArtworkTierPx(desktop, false), 420);
        QCOMPARE(recommendedMicroThumbnailPx(desktop, false), 64);
        QCOMPARE(recommendedArtworkBudgetMiB(desktop), 96);
#ifdef Q_OS_MACOS
        QVERIFY(systemCapabilities()["physicalMemoryBytes"].toDouble() > 0);
#endif

        QImage hiRes(800, 800, QImage::Format_RGB32);
        hiRes.fill(Qt::darkCyan);
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        QVERIFY(hiRes.save(&buffer, "PNG"));
        const auto decoded = ArtworkCache::decode(png, 600, false);
        QCOMPARE(decoded.cover.size(), QSize(600, 600));
    }

    void equalizerSettingsPresetsAndCustomCrud() {
        EqualizerSettings s;
        QCOMPARE(s.enabled, false);
        QCOMPARE(s.presetId, QString("flat"));
        QCOMPARE(s.preamp, 0.0);
        QCOMPARE(EqualizerSettings::builtInPresets().size(), 7);

        QVERIFY(s.applyPreset("bass-boost"));
        QCOMPARE(s.presetId, QString("bass-boost"));
        QCOMPARE(s.bands[0], 6.0);
        QCOMPARE(s.bands[1], 5.5);
        QCOMPARE(s.preamp, 0.0);

        s.setBand(0, 18.0);
        QCOMPARE(s.bands[0], 12.0);
        QVERIFY(s.presetId.isEmpty());
        s.setPreamp(9.0);
        QCOMPARE(s.preamp, 6.0);

        QString err;
        EqualizerPreset saved;
        QVERIFY(!s.saveCustomPreset("Bass Boost", err));
        QVERIFY(!err.isEmpty());
        QVERIFY(s.saveCustomPreset("Late Night", err, &saved));
        QVERIFY(err.isEmpty());
        QCOMPARE(saved.name, QString("Late Night"));
        QCOMPARE(s.customPresets.size(), 1);
        QCOMPARE(s.presetId, saved.id);

        // Overwrite by case-insensitive name
        s.setBand(9, -4.5);
        QVERIFY(s.saveCustomPreset("late night", err, &saved));
        QCOMPARE(s.customPresets.size(), 1);
        QCOMPARE(s.customPresets[0].bands[9], -4.5);

        const auto roundTrip = EqualizerSettings::fromJson(s.toJson());
        QCOMPARE(roundTrip.customPresets.size(), 1);
        QCOMPARE(roundTrip.presetId, saved.id);
        QCOMPARE(roundTrip.bands[9], -4.5);

        QVERIFY(s.deleteCustomPreset(saved.id));
        QCOMPARE(s.customPresets.size(), 0);
        QVERIFY(s.presetId.isEmpty());

        s.reset();
        QCOMPARE(s.presetId, QString("flat"));
        QCOMPARE(s.preamp, 0.0);
        for (double b : s.bands) QCOMPARE(b, 0.0);
    }

    void equalizerProcessorDspBypassBoostAndLimiter() {
        constexpr int sr = 48000;
        constexpr int frames = 4800; // 100 ms so smoothers settle
        constexpr double twoPi = 6.28318530717958647692;

        // 1. Bit-exact bypass when disabled
        EqualizerProcessor proc;
        std::vector<float> orig(frames * 2);
        for (int i = 0; i < frames; ++i) {
            const float sample = float(0.25 * std::sin(twoPi * 62.0 * i / sr));
            orig[i * 2] = sample;
            orig[i * 2 + 1] = -sample;
        }
        auto bypassed = orig;
        proc.processInterleaved(bypassed.data(), frames, 2, sr);
        QCOMPARE(bypassed, orig);

        // 2. +6 dB boost at 62 Hz lifts 62 Hz sine wave by ~+6 dB, leaves 4 kHz flat
        EqualizerSettings boost;
        boost.setEnabled(true);
        boost.setBand(1, 6.0); // 62 Hz peaking band
        proc.applySettings(boost);

        auto measureRms = [&](double freqHz, bool nonInterleaved) {
            proc.resetState();
            const int total = 9600;
            if (!nonInterleaved) {
                std::vector<float> buf(total * 2);
                for (int i = 0; i < total; ++i) {
                    const float s = float(0.2 * std::sin(twoPi * freqHz * i / sr));
                    buf[i * 2] = s;
                    buf[i * 2 + 1] = s;
                }
                proc.processInterleaved(buf.data(), total, 2, sr);
                double sumSq = 0.0;
                for (int i = total / 2; i < total; ++i) sumSq += double(buf[i * 2]) * double(buf[i * 2]);
                return std::sqrt(sumSq / (total / 2));
            }
            std::vector<float> left(total), right(total);
            for (int i = 0; i < total; ++i) {
                const float s = float(0.2 * std::sin(twoPi * freqHz * i / sr));
                left[i] = s;
                right[i] = s;
            }
            float *ptrs[2]{left.data(), right.data()};
            proc.processNonInterleaved(ptrs, total, 2, sr);
            double sumSq = 0.0;
            for (int i = total / 2; i < total; ++i) sumSq += double(left[i]) * double(left[i]);
            return std::sqrt(sumSq / (total / 2));
        };

        const double refRms = 0.2 / std::sqrt(2.0);
        const double lowDb = 20.0 * std::log10(measureRms(62.0, false) / refRms);
        const double lowPlanarDb = 20.0 * std::log10(measureRms(62.0, true) / refRms);
        const double highDb = 20.0 * std::log10(measureRms(4000.0, false) / refRms);
        QVERIFY2(lowDb > 5.0 && lowDb < 7.0, qPrintable(QString("Expected ~+6 dB at 62 Hz, got %1").arg(lowDb)));
        QVERIFY2(lowPlanarDb > 5.0 && lowPlanarDb < 7.0, qPrintable(QString("Expected ~+6 dB planar at 62 Hz, got %1").arg(lowPlanarDb)));
        QVERIFY2(std::abs(highDb) < 0.6, qPrintable(QString("Expected ~0 dB at 4 kHz, got %1").arg(highDb)));

        // Pure frequency response helper matches
        const auto resp = equalizerResponseDb(boost.bands, {62.0, 4000.0}, double(sr));
        QVERIFY(resp[0] > 5.5 && resp[0] < 6.5);
        QVERIFY(std::abs(resp[1]) < 0.3);

        // 3. Brick-wall limiter prevents clipping on heavy +12 dB + +6 dB preamp hot signal
        EqualizerSettings hot;
        hot.setEnabled(true);
        hot.setPreamp(6.0);
        for (int i = 0; i < kEqualizerBandCount; ++i) hot.setBand(i, 12.0);
        proc.applySettings(hot);
        proc.resetState();
        std::vector<float> hotBuf(frames * 2);
        for (int i = 0; i < frames; ++i) {
            const float s = float(0.9 * std::sin(twoPi * 1000.0 * i / sr));
            hotBuf[i * 2] = s;
            hotBuf[i * 2 + 1] = s;
        }
        proc.processInterleaved(hotBuf.data(), frames, 2, sr);
        for (float s : hotBuf) {
            QVERIFY(std::isfinite(s));
            QVERIFY(s >= -1.0f && s <= 1.0f);
        }
    }

    void equalizerSettingsDialogAndBackendIntegration() {
        // 1. Appliance unsupported message renders cleanly
        {
            HttpFixture server;
            server.respond = [](const QByteArray &request) {
                if (request.startsWith("GET /api/audio/equalizer ")) {
                    return HttpFixture::Response{R"({
                        "ok":true,"supported":false,"platform":"appliance",
                        "enabled":false,"preamp":0,"bands":[0,0,0,0,0,0,0,0,0,0],
                        "presetId":"flat","custom":[],
                        "message":"Linux MPD/ALSA hardware output stays bit-direct."
                    })"};
                }
                return HttpFixture::Response{"{}"};
            };
            ApiClient api(server.url());
            SettingsDialog dialog(&api, {}, nullptr, AnimationMode::Full, nullptr, false, 30, "Equalizer");
            dialog.open();
            auto *tabs = dialog.findChild<QTabWidget *>();
            QVERIFY(tabs);
            QCOMPARE(tabs->tabText(tabs->currentIndex()), QString("Equalizer"));
            auto *banner = dialog.findChild<QLabel *>("eqUnsupportedBanner");
            auto *toggle = dialog.findChild<QPushButton *>("eqEnableToggle");
            QVERIFY(banner && toggle);
            QTRY_VERIFY(!banner->isHidden());
            QVERIFY(banner->text().contains("bit-direct"));
            QVERIFY(!toggle->isEnabled());
        }

#ifdef PITUNES_LOCAL_BACKEND
        // 2. Standalone backend GET/POST + live UI controls
        {
            QTemporaryDir temp;
            QVERIFY(temp.isValid());
            Backend backend(temp.path(), nullptr, temp.filePath("eq.sqlite3"), true);
            ApiClient api(QUrl("http://127.0.0.1:8080"));
            api.setLocalDispatch(backend.transport());
            SettingsDialog dialog(&api, {}, nullptr, AnimationMode::Full, nullptr, false, 30, "Equalizer");
            dialog.open();
            auto *tabs = dialog.findChild<QTabWidget *>();
            QVERIFY(tabs);
            QCOMPARE(tabs->tabText(tabs->currentIndex()), QString("Equalizer"));
            auto *toggle = dialog.findChild<QPushButton *>("eqEnableToggle");
            auto *preset = dialog.findChild<QComboBox *>("eqPresetCombo");
            auto *band0 = dialog.findChild<QSlider *>("eqBandSlider0");
            auto *resetBtn = dialog.findChild<QPushButton *>("eqResetBtn");
            QVERIFY(toggle && preset && band0 && resetBtn);
            QTRY_VERIFY(toggle->isEnabled());
            QCOMPARE(toggle->isChecked(), false);

            toggle->click();
            QTRY_COMPARE(toggle->text(), QString("On"));
            const int rockIdx = preset->findData("rock");
            QVERIFY(rockIdx >= 0);
            preset->setCurrentIndex(rockIdx);
            emit preset->activated(rockIdx);
            QTRY_COMPARE(band0->value(), 10); // +5.0 dB * 2 steps/dB

            // Verify backend persisted state in memory
            bool checked = false;
            api.get("/api/audio/equalizer", [&](QJsonObject o, QString err) {
                QVERIFY(err.isEmpty());
                QCOMPARE(o["enabled"].toBool(), true);
                QCOMPARE(o["presetId"].toString(), QString("rock"));
                QCOMPARE(o["bands"].toArray().at(0).toDouble(), 5.0);
                checked = true;
            });
            QTRY_VERIFY(checked);

            resetBtn->click();
            QTRY_COMPARE(band0->value(), 0);
        }

        // 3. Settings popup menu quick Equalizer On/Off toggle updates backend immediately
        {
            QTemporaryDir temp;
            QVERIFY(temp.isValid());
            Backend backend(temp.path(), nullptr, temp.filePath("eq-menu.sqlite3"), true);
            MainWindow window(QUrl("http://127.0.0.1:8080"), false, false, backend.transport());
            window.show();
            auto *eqToggle = window.findChild<QPushButton *>("eqMenuToggle");
            QVERIFY(eqToggle);
            QCOMPARE(eqToggle->isChecked(), false);
            const auto readEqEnabled = [&backend] {
                QJsonObject eqState;
                backend.transport()(QUrl("http://127.0.0.1/api/audio/equalizer"), false, {},
                    [&](QByteArray payload, QString) { eqState = QJsonDocument::fromJson(payload).object(); });
                return eqState["enabled"].toBool();
            };
            eqToggle->click();
            QTRY_COMPARE(eqToggle->text(), QString("On"));
            QTRY_COMPARE(readEqEnabled(), true);
            eqToggle->click();
            QTRY_COMPARE(eqToggle->text(), QString("Off"));
            QTRY_COMPARE(readEqEnabled(), false);
        }
#endif
    }

    void defaultVolumeWhiteSliderAndNormalizedRankedSearch() {
#ifdef PITUNES_LOCAL_BACKEND
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString dbPath = temp.filePath("search-vol.sqlite3");
        Backend backend(temp.path(), nullptr, dbPath, true);

        // 1. Standalone backend defaults to full volume (100)
        QJsonObject state;
        backend.transport()(QUrl("http://127.0.0.1/api/player/state"), false, {},
            [&](QByteArray payload, QString) { state = QJsonDocument::fromJson(payload).object(); });
        QCOMPARE(state["status"].toObject()["volume"].toInt(), 100);

        // 2. Seed SQLite with quoted song title "'Brama Devan '" and another song so normalized/ranked search is exercised
        {
            const QString connName = "test-search-seed";
            {
                QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", connName);
                db.setDatabaseName(dbPath);
                QVERIFY(db.open());
                QSqlQuery q(db);
                QVERIFY(q.exec("INSERT INTO albums(id,folder,title,artist,year) VALUES(1,'navidrome:grp:ayusu|1987','Ayusu Nooru','Mano,Chithra',1987)"));
                QVERIFY(q.exec("INSERT INTO albums(id,folder,title,artist,year) VALUES(2,'navidrome:grp:other|1990','Subramaniapuram','James Vasanthan',1990)"));
                QVERIFY(q.exec("INSERT INTO tracks(file,album_id,title,artist,track,seconds,codec) VALUES('navidrome:t1',1,'''Brama Devan ''','Mano,Chithra',1,240,'m4a')"));
                QVERIFY(q.exec("INSERT INTO tracks(file,album_id,title,artist,track,seconds,codec) VALUES('navidrome:t2',2,'Devanin Kovil','Ilaiyaraaja',1,220,'mp3')"));
                QVERIFY(q.exec("INSERT INTO tracks(file,album_id,title,artist,track,seconds,codec) VALUES('navidrome:t3',2,'Kangal Irandal','Bellie Raj',2,210,'m4a')"));
            }
            QSqlDatabase::removeDatabase(connName);
        }

        const auto runSearch = [&backend](const QString &qStr) {
            QJsonObject out;
            QUrl url("http://127.0.0.1/api/search");
            QUrlQuery qq;
            qq.addQueryItem("limit", "120");
            qq.addQueryItem("q", qStr);
            url.setQuery(qq);
            backend.transport()(url, false, {},
                [&](QByteArray payload, QString) { out = QJsonDocument::fromJson(payload).object(); });
            return out;
        };

        // Exact normalized title match despite leading/trailing quotes & spaces
        const auto r1 = runSearch("Brama Devan");
        QCOMPARE(r1["tracks"].toArray().size(), 1);
        QCOMPARE(r1["tracks"].toArray().at(0).toObject()["title"].toString(), QString("'Brama Devan '"));

        // Space-collapsed query ("bramadevan") also finds "'Brama Devan '"
        const auto r2 = runSearch("bramadevan");
        QCOMPARE(r2["tracks"].toArray().size(), 1);
        QCOMPARE(r2["tracks"].toArray().at(0).toObject()["title"].toString(), QString("'Brama Devan '"));

        // Multi-token across album + song ("Ayusu Brama") finds the track
        const auto r3 = runSearch("Ayusu Brama");
        QCOMPARE(r3["tracks"].toArray().size(), 1);
        QCOMPARE(r3["tracks"].toArray().at(0).toObject()["title"].toString(), QString("'Brama Devan '"));

        // 3. UI: white volume slider starts at 100 and search overlay displays clickable results list from Songs mode
        MainWindow window(QUrl("http://127.0.0.1:8080"), false, false, backend.transport());
        window.resize(1280, 720);
        window.show();

        QSlider *vol = nullptr;
        for (auto *s : window.findChildren<QSlider *>()) {
            if (s->accessibleName() == "Volume level") vol = s;
        }
        QVERIFY(vol);
        QTRY_COMPARE(vol->value(), 100);
        QVERIFY(vol->property("whiteTrack").toBool());

        // Switch to Songs shelf, open search, search "Brama Devan"
        for (auto *button : window.findChildren<QToolButton *>("browseTab")) {
            if (button->accessibleName() == "Songs") QTest::mouseClick(button, Qt::LeftButton);
        }
        if (auto *popup = QApplication::activePopupWidget()) popup->hide();

        QToolButton *searchBtn = nullptr;
        for (auto *b : window.findChildren<QToolButton *>()) {
            if (b->accessibleName() == "Open search") searchBtn = b;
        }
        QVERIFY(searchBtn);
        QTest::mouseClick(searchBtn, Qt::LeftButton);
        auto *searchInput = window.findChild<QLineEdit *>();
        QVERIFY(searchInput);
        searchInput->setText("Brama Devan");
        QTest::keyClick(searchInput, Qt::Key_Return);

        auto *meta = window.findChild<QLabel *>("librarySearchMeta");
        auto *list = window.findChild<QListWidget *>("librarySearchResults");
        QVERIFY(meta);
        QVERIFY(list);
        QTRY_VERIFY(list->isVisible());
        QCOMPARE(list->count(), 1);
        QVERIFY(list->item(0)->text().contains("Brama Devan"));
        QVERIFY(meta->text().contains("1 result"));
#endif
    }

    void glShelfDynamicHardwareBudgetAndLiveGpuRender() {
#ifndef Q_OS_WIN
        // 1. Hardware-adaptive GPU texture VRAM budgets (512 MiB Pi Zero 2 W -> 1 GiB Atom/Pi 3 -> 4+ GiB Pi 4/5/PC)
        constexpr double kMiB = 1024.0 * 1024.0;
        QCOMPARE(GlShelf::recommendedTextureBudgetBytes({{"physicalMemoryBytes", 512.0 * kMiB}}), 16ll * 1024 * 1024);
        QCOMPARE(GlShelf::recommendedTextureBudgetBytes({{"physicalMemoryBytes", 1024.0 * kMiB}}), 48ll * 1024 * 1024);
        QVERIFY(GlShelf::recommendedTextureBudgetBytes({{"physicalMemoryBytes", 4096.0 * kMiB}, {"availableMemoryBytes", 3072.0 * kMiB}}) >= 48ll * 1024 * 1024);
        QVERIFY(GlShelf::recommendedTextureBudgetBytes({{"physicalMemoryBytes", 16384.0 * kMiB}, {"availableMemoryBytes", 12288.0 * kMiB}}) <= 96ll * 1024 * 1024);

        // 2. Software vs real hardware GPU classification (Pi Zero 2 W VC4, Pi 4/5 V3D, Intel Atom, QEMU virgl, Apple)
        QVERIFY(isSoftwareGraphicsRenderer("llvmpipe (LLVM 15.0.6, 128 bits)"));
        QVERIFY(isSoftwareGraphicsRenderer("softpipe"));
        QVERIFY(isSoftwareGraphicsRenderer("SwiftShader"));
        QVERIFY(isSoftwareGraphicsRenderer("Microsoft Basic Render Driver"));
        QVERIFY(!isSoftwareGraphicsRenderer("VC4 V3D 2.1"));
        QVERIFY(!isSoftwareGraphicsRenderer("V3D 4.2"));
        QVERIFY(!isSoftwareGraphicsRenderer("V3D 7.1.7"));
        QVERIFY(!isSoftwareGraphicsRenderer("Mesa DRI Intel(R) 945GME"));
        QVERIFY(!isSoftwareGraphicsRenderer("Mesa Intel(R) HD Graphics 4000"));
        QVERIFY(!isSoftwareGraphicsRenderer("virgl (Apple M4)"));
        // Legacy Intel Gen3 fixed-function GPUs (i915/945/GMA 950/3150) fall back
        // safely to QPainter while Pi VC4/V3D and modern GPUs keep GlShelf enabled.
        QVERIFY(isLegacyFixedFunctionGlRenderer("i915 (chipset: 945GME)"));
        QVERIFY(isLegacyFixedFunctionGlRenderer("Mesa DRI Intel(R) 945GME"));
        QVERIFY(isLegacyFixedFunctionGlRenderer("Intel GMA 950"));
        QVERIFY(isLegacyFixedFunctionGlRenderer("Intel GMA 3150"));
        QVERIFY(!isLegacyFixedFunctionGlRenderer("VC4 V3D 2.1"));
        QVERIFY(!isLegacyFixedFunctionGlRenderer("V3D 4.2"));
        QVERIFY(!isLegacyFixedFunctionGlRenderer("V3D 7.1.7"));
        QVERIFY(!isLegacyFixedFunctionGlRenderer("Mesa Intel(R) HD Graphics 4000"));
        QVERIFY(!isLegacyFixedFunctionGlRenderer("virgl (Apple M4)"));

        // 3. Live GPU shader initialization (or clean software fallback under headless Xvfb/llvmpipe)
        if (QGuiApplication::platformName() != "offscreen" && QGuiApplication::platformName() != "minimal") {
            MainWindow window(QUrl("http://127.0.0.1:8080"), true);
            window.resize(1024, 600);
            window.show();
            QTest::qWait(250);
            const auto caps = window.coverFlow()->renderingCapabilities();
            const QString desc = window.coverFlow()->renderingDescription();
            if (caps.value("softwareRenderer").toBool()) {
                QCOMPARE(caps.value("initialised").toBool(), false);
                QCOMPARE(caps.value("backend").toString(), QString("QPainter"));
            } else {
                QVERIFY2(caps.value("initialised").toBool(), qPrintable("Expected GlShelf GPU init, got: " + desc));
                QVERIFY2(desc.contains("OpenGL") && desc.contains("draws "), qPrintable("Unexpected GPU desc: " + desc));
                QVERIFY(caps.value("depthBuffer").toBool());
                window.coverFlow()->select(3, true);
                QTest::qWait(350);
                QVERIFY(window.coverFlow()->renderingCapabilities().value("initialised").toBool());
            }
        }
#endif
    }

    void cloudAndNasSourcesSettingsAndBackendContracts() {
#ifdef PITUNES_LOCAL_BACKEND
        // 1. Standalone CloudSources validation & safe error contracts
        QVERIFY(CloudSources::isValidIdentifier("drive-home"));
        QVERIFY(CloudSources::isValidIdentifier("nas_1"));
        QVERIFY(!CloudSources::isValidIdentifier(""));
        QVERIFY(!CloudSources::isValidIdentifier("../evil"));
        QVERIFY(!CloudSources::isValidIdentifier("-bad"));
        QVERIFY(!CloudSources::isValidIdentifier("has space"));

        QString normalized;
        QVERIFY(CloudSources::isValidRemotePath("", &normalized));
        QCOMPARE(normalized, QString(""));
        QVERIFY(CloudSources::isValidRemotePath("Music/Jazz/", &normalized));
        QCOMPARE(normalized, QString("Music/Jazz"));
        QVERIFY(!CloudSources::isValidRemotePath("/Music/Jazz/", &normalized));
        QVERIFY(!CloudSources::isValidRemotePath("../secret", &normalized));
        QVERIFY(!CloudSources::isValidRemotePath("Music/../etc", &normalized));

        QVERIFY(CloudSources::isMusicFileName("01 Track.flac"));
        QVERIFY(CloudSources::isMusicFileName("song.MP3"));
        QVERIFY(!CloudSources::isMusicFileName("cover.jpg"));
        QVERIFY(!CloudSources::isMusicFileName("notes.txt"));
        QVERIFY(CloudSources::isArtworkFileName("cover.jpg"));
        QVERIFY(CloudSources::isArtworkFileName("Folder.PNG"));
        QVERIFY(!CloudSources::isArtworkFileName("song.mp3"));

        QString parsedSid, parsedRel;
        QVERIFY(CloudSources::parseCloudRef("cloud:abc123/Albums/Track 01.mp3", parsedSid, parsedRel));
        QCOMPARE(parsedSid, QString("abc123"));
        QCOMPARE(parsedRel, QString("Albums/Track 01.mp3"));
        QVERIFY(!CloudSources::parseCloudRef("cloud:abc123/../secret.mp3", parsedSid, parsedRel));
        QVERIFY(!CloudSources::parseCloudRef("navidrome:123", parsedSid, parsedRel));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        CloudSources sources(dir.path());
        const auto listed = sources.listSources({});
        QCOMPARE(listed["ok"].toBool(), true);
        QCOMPARE(listed["localBrowserAuth"].toBool(), true);
        QCOMPARE(listed["sources"].toArray().size(), 0);
        QVERIFY(!sources.connectSmbNas({{"host", ""}})["error"].toString().isEmpty());
        QVERIFY(!sources.startOAuth({{"provider", "unknown"}})["error"].toString().isEmpty());
        QVERIFY(!sources.listRemoteContents("missing-id", {})["error"].toString().isEmpty());
        QVERIFY(!sources.removeSource("../bad", nullptr)["error"].toString().isEmpty());
#endif

        // 2. Streamlined Settings -> Sources tab UI flow (read-only direct streaming, no headless token / copy)
        HttpFixture server;
        bool fetchedSources = false;
        bool browsedRemote = false;
        QJsonObject activatePayload;
        server.respond = [&](const QByteArray &req) {
            const int sep = req.indexOf("\r\n\r\n");
            const auto body = sep >= 0 ? QJsonDocument::fromJson(req.mid(sep + 4)).object() : QJsonObject{};
            if (req.startsWith("GET /api/sources/remote-contents")) {
                browsedRemote = true;
                return HttpFixture::Response{QJsonDocument(QJsonObject{
                    {"ok", true},
                    {"id", "drive-1"},
                    {"path", ""},
                    {"musicCount", 12},
                    {"directories", QJsonArray{"FLAC", "Live"}},
                }).toJson(QJsonDocument::Compact)};
            }
            if (req.startsWith("GET /api/sources ")) {
                fetchedSources = true;
                return HttpFixture::Response{QJsonDocument(QJsonObject{
                    {"ok", true},
                    {"rcloneAvailable", true},
                    {"mountSupported", true},
                    {"localBrowserAuth", true},
                    {"sources", QJsonArray{QJsonObject{
                        {"id", "drive-1"},
                        {"provider", "drive"},
                        {"name", "My Drive"},
                        {"folder", ""},
                        {"hasFolder", false},
                        {"status", "ready"},
                        {"active", false},
                    }}},
                }).toJson(QJsonDocument::Compact)};
            }
            if (req.startsWith("POST /api/sources/activate ")) {
                activatePayload = body;
                return HttpFixture::Response{QJsonDocument(QJsonObject{
                    {"ok", true},
                    {"message", "Connecting read-only cloud music stream…"},
                }).toJson(QJsonDocument::Compact)};
            }
            return HttpFixture::Response{"{}"};
        };

        ApiClient api(server.url());
        SettingsDialog dialog(&api, {});
        dialog.open();
        auto *tabs = dialog.findChild<QTabWidget *>();
        QVERIFY(tabs);
        QCOMPARE(tabs->tabText(3), QString("Sources"));
        tabs->setCurrentIndex(3);

        auto *provider = dialog.findChild<QComboBox *>("cloudSourceProvider");
        auto *connected = dialog.findChild<QComboBox *>("cloudConnectedSources");
        auto *browseBtn = dialog.findChild<QPushButton *>("cloudBrowseFolderButton");
        auto *smbHost = dialog.findChild<QLineEdit *>("smbNasHost");
        auto *signInBtn = dialog.findChild<QPushButton *>("cloudSignInButton");
        auto *remoteDirs = dialog.findChild<QListWidget *>("cloudRemoteFolderList");
        auto *activateBtn = dialog.findChild<QPushButton *>("cloudActivateFolderButton");
        QVERIFY(provider && connected && browseBtn && smbHost && signInBtn && remoteDirs && activateBtn);
        // No headless token field and no copy-to-local checkbox in the consumer UI
        QVERIFY(!dialog.findChild<QLineEdit *>("cloudTokenInput"));
        QVERIFY(!dialog.findChild<QCheckBox *>("cloudCopyToLocalCheck"));
        QVERIFY(provider->findData("drive") >= 0);
        QVERIFY(provider->findData("onedrive") >= 0);
        QVERIFY(provider->findData("smb") >= 0);

        QTRY_VERIFY(fetchedSources);
        QTRY_COMPARE(connected->currentData().toString(), QString("drive-1"));
        QVERIFY(browseBtn->isEnabled());

        // Provider switch toggles Cloud vs SMB forms
        const int smbIdx = provider->findData("smb");
        provider->setCurrentIndex(smbIdx);
        QVERIFY(smbHost->isVisible());
        QVERIFY(!signInBtn->isVisible());

        // Browse folder and activate read-only direct streaming
        browseBtn->click();
        QTRY_VERIFY(browsedRemote);
        QTRY_COMPARE(remoteDirs->count(), 2);
        activateBtn->click();
        QTRY_COMPARE(activatePayload["id"].toString(), QString("drive-1"));
        QCOMPARE(activatePayload["folder"].toString(), QString(""));
        QVERIFY(!activatePayload.contains("copyToLocal"));

        // Single-section modal mode hides the tab bar and titles the modal after the section
        SettingsDialog singleModal(&api, {}, nullptr, AnimationMode::Full, nullptr, false, 30, "Sources");
        singleModal.open();
        QCOMPARE(singleModal.windowTitle(), QString("Sources"));
        auto *modalTabs = singleModal.findChild<QTabWidget *>();
        QVERIFY(modalTabs && modalTabs->tabBar()->isHidden());
        QCOMPARE(modalTabs->tabText(modalTabs->currentIndex()), QString("Sources"));
    }

    void touchReachesOverlayControlsAndMenusWhileStageHandlesSwipes() {
        TouchInputController::install(qApp, false);
        TouchInputController::resetForTesting();
        HttpFixture server;
        MainWindow window(server.url(), true);
        window.resize(800, 480);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *flow = window.coverFlow();
        QVERIFY(flow);
        QToolButton *settingsTab = nullptr;
        for (auto *button : window.findChildren<QToolButton *>("browseTab")) {
            if (button->accessibleName() == "Settings") settingsTab = button;
        }
        QVERIFY(settingsTab && settingsTab->isVisible());
        auto *device = QTest::createTouchDevice();

        // Direct TouchBegin sent to CoverFlowWidget over a child browse tab MUST
        // be ignored so Qt synthesizes mouse clicks on the tab instead of swallowing it.
        const QPoint tabInFlow = settingsTab->mapTo(flow, settingsTab->rect().center());
        QVERIFY(flow->childAt(tabInFlow) != nullptr);
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        QTouchEvent::TouchPoint pt(1);
        pt.setState(Qt::TouchPointPressed);
        pt.setPos(QPointF(tabInFlow));
        pt.setScreenPos(QPointF(settingsTab->mapToGlobal(settingsTab->rect().center())));
        QTouchEvent directTouch(QEvent::TouchBegin, device, Qt::NoModifier, Qt::TouchPointPressed, {pt});
        QApplication::sendEvent(flow, &directTouch);
        QVERIFY(!directTouch.isAccepted());
#endif

        // Real touch tap on Settings tab opens the Settings dropdown menu (proves
        // CoverFlowWidget ignored the touch over its child tab and Qt synthesized click).
        const QPoint tabInWindow = settingsTab->mapTo(&window, settingsTab->rect().center());
        QTest::touchEvent(&window, device).press(0, tabInWindow, &window);
        QTest::touchEvent(&window, device).release(0, tabInWindow, &window);
        QTRY_VERIFY(qobject_cast<QMenu *>(QApplication::activePopupWidget()) != nullptr);
        QApplication::activePopupWidget()->hide();
        QTest::qWait(20);

        // Real touch tap on Albums tab also opens the Albums dropdown menu.
        QToolButton *albumsTab = nullptr;
        for (auto *button : window.findChildren<QToolButton *>("browseTab")) {
            if (button->accessibleName() == "Albums") albumsTab = button;
        }
        QVERIFY(albumsTab && albumsTab->isVisible());
        const QPoint albumsInWindow = albumsTab->mapTo(&window, albumsTab->rect().center());
        QTest::touchEvent(&window, device).press(0, albumsInWindow, &window);
        QTest::touchEvent(&window, device).release(0, albumsInWindow, &window);
        QTRY_VERIFY(qobject_cast<QMenu *>(QApplication::activePopupWidget()) != nullptr);
        QApplication::activePopupWidget()->hide();
        QTest::qWait(20);

        // Real touch swipe directly on CoverFlow stage (above footer) advances cover.
        QCOMPARE(flow->currentIndex(), 0);
        const QPoint stageCenter = flow->mapTo(&window, flow->centreCoverRect().center());
        QTest::touchEvent(&window, device).press(0, stageCenter + QPoint(60, 0), &window);
        QTest::touchEvent(&window, device).move(0, stageCenter - QPoint(60, 0), &window);
        QTest::touchEvent(&window, device).release(0, stageCenter - QPoint(60, 0), &window);
        QTRY_COMPARE(flow->currentIndex(), 1);
        TouchInputController::resetForTesting();
    }

    void touchModeHidesCursorAndOpensSearchKeyboardWithin800x480() {
        TouchInputController::install(qApp, false);
        TouchInputController::resetForTesting();
        HttpFixture server;
        server.respond = [](const QByteArray &request) {
            if (request.startsWith("GET /api/search")) {
                return HttpFixture::Response{
                    "{\"albums\":[{\"id\":1,\"title\":\"Touch Album\",\"artist\":\"Artist A\"}],"
                    "\"tracks\":["
                    "{\"file\":\"t1.flac\",\"title\":\"Touch Song 1\",\"artist\":\"Artist A\",\"album\":\"Touch Album\",\"albumId\":1},"
                    "{\"file\":\"t2.flac\",\"title\":\"Touch Song 2\",\"artist\":\"Artist A\",\"album\":\"Touch Album\",\"albumId\":1},"
                    "{\"file\":\"t3.flac\",\"title\":\"Touch Song 3\",\"artist\":\"Artist A\",\"album\":\"Touch Album\",\"albumId\":1},"
                    "{\"file\":\"t4.flac\",\"title\":\"Touch Song 4\",\"artist\":\"Artist A\",\"album\":\"Touch Album\",\"albumId\":1}"
                    "]}"};
            }
            if (request.startsWith("GET /api/library/albums")) {
                return HttpFixture::Response{"{\"albums\":[{\"id\":1,\"title\":\"Touch Album\",\"artist\":\"Artist A\"}],\"total\":1}"};
            }
            return HttpFixture::Response{"{}"};
        };
        MainWindow window(server.url());
        window.resize(800, 480);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        // Touch input activates touch mode and hides mouse cursor arrow.
        auto *device = QTest::createTouchDevice();
        QToolButton *searchToggle = nullptr;
        for (auto *button : window.findChildren<QToolButton *>()) {
            if (button->accessibleName() == "Open search") searchToggle = button;
        }
        QVERIFY(searchToggle);
        const QPoint searchPos = searchToggle->mapTo(&window, searchToggle->rect().center());
        QTest::touchEvent(&window, device).press(0, searchPos, &window);
        QTest::touchEvent(&window, device).release(0, searchPos, &window);
        QTRY_VERIFY(TouchInputController::isTouchMode());
        QVERIFY(TouchInputController::isCursorHidden());
        QVERIFY(QApplication::overrideCursor() && QApplication::overrideCursor()->shape() == Qt::BlankCursor);

        // Search panel AND on-screen keyboard open automatically in touch mode.
        auto *searchPanel = window.findChild<QFrame *>("librarySearchPanel");
        auto *searchKeyboard = window.findChild<TouchKeyboard *>("searchKeyboard");
        auto *searchInput = searchPanel ? searchPanel->findChild<QLineEdit *>() : nullptr;
        auto *transportPanel = window.findChild<QFrame *>("transportPanel");
        QVERIFY(searchPanel && searchKeyboard && searchInput && transportPanel);
        QTRY_VERIFY(searchPanel->isVisible());
        QTRY_VERIFY(searchKeyboard->isVisible());

        // Tapping a key on TouchKeyboard types into search input without closing keyboard.
        QPushButton *keyT = nullptr;
        for (auto *btn : searchKeyboard->findChildren<QPushButton *>()) {
            if (btn->text() == "t") { keyT = btn; break; }
        }
        QVERIFY(keyT);
        keyT->click();
        QCOMPARE(searchInput->text(), QString("t"));
        QVERIFY(searchKeyboard->isVisible());

        // Even with search results visible on 800x480, panel + keyboard stay above footer.
        auto *results = window.findChild<QListWidget *>("librarySearchResults");
        QVERIFY(results);
        QTRY_VERIFY(results->isVisible() && results->count() >= 4);
        QVERIFY(searchPanel->geometry().bottom() <= transportPanel->geometry().top() + 2);
        QVERIFY(searchKeyboard->isVisible());

        // Genuine hardware mouse click after touch resets touch mode and restores cursor.
        TouchInputController::setTouchMode(false);
        QVERIFY(!TouchInputController::isTouchMode());
        QVERIFY(!TouchInputController::isCursorHidden());
        TouchInputController::resetForTesting();
    }

    void fullViewHidesNavigationMonitorIsInWindowAndMenusAreTouchFriendly() {
        HttpFixture server;
        MainWindow window(server.url(), true, false, {}, true);
        window.resize(800, 480);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *transport = window.findChild<QFrame *>("transportPanel");
        auto *fsTransport = window.findChild<QFrame *>("fullscreenTransport");
        auto *fullViewBtn = window.findChild<QToolButton *>("fullViewToggle");
        auto *monitor = window.findChild<PerformanceMonitor *>();
        QVERIFY(transport && fsTransport && fullViewBtn && monitor);

        // Starts in full-view mode: navigation menu hidden, floating transport + toggle visible.
        QVERIFY(window.isFullViewMode());
        QVERIFY(!transport->isVisible());
        QVERIFY(fsTransport->isVisible());
        QVERIFY(fullViewBtn->isVisible());

        // PerformanceMonitor is an in-window overlay widget (never a separate X11 top-level window).
        monitor->setMode(MonitorMode::Detailed);
        QVERIFY(monitor->isVisible());
        QVERIFY(!monitor->isWindow());
        QCOMPARE(monitor->parentWidget(), window.coverFlow());
        monitor->setMode(MonitorMode::Off);

        // Clicking full-view button shows the navigation menu again; clicking again hides it.
        fullViewBtn->click();
        QVERIFY(!window.isFullViewMode());
        QVERIFY(transport->isVisible());
        QVERIFY(!fsTransport->isVisible());

        // Dropdown menu rows have touch-friendly vertical height (>= 34 px) and fit within 800x480.
        QToolButton *albumsTab = nullptr;
        for (auto *button : window.findChildren<QToolButton *>("browseTab")) {
            if (button->accessibleName() == "Albums") albumsTab = button;
        }
        QVERIFY(albumsTab && albumsTab->isVisible());
        albumsTab->click();
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        QVERIFY(menu->sizeHint().height() <= 460);
        auto *rowBtn = menu->findChild<QPushButton *>("menuOptionRow");
        QVERIFY(rowBtn);
        QVERIFY(rowBtn->sizeHint().height() >= 34);
        menu->hide();

        fullViewBtn->click();
        QVERIFY(window.isFullViewMode());
        QVERIFY(!transport->isVisible());
    }

    void bootSplashLayoutAndMilestoneHandoffDismissesOnFirstCover() {
        const auto pi7 = BootSplash::computeLayout(800, 480);
        QCOMPARE(pi7.logoW, 336);
        QVERIFY(pi7.logoX > 0 && pi7.logoY > 0);
        QVERIFY(pi7.barY > pi7.logoY + pi7.logoH);
        QVERIFY(pi7.barX >= 0 && pi7.barX + pi7.barW <= 800);
        QVERIFY(BootSplash::progressBarShade(pi7.barH / 2, pi7.barH / 2, pi7.barW, pi7.barH, 50) == 255);
        QVERIFY(BootSplash::progressBarShade(pi7.barW - pi7.barH / 2 - 1, pi7.barH / 2, pi7.barW, pi7.barH, 50) == BootSplash::kTrackRgb);

        QImage coverImg(320, 320, QImage::Format_RGB32);
        coverImg.fill(Qt::darkMagenta);
        QByteArray png;
        QBuffer buf(&png);
        buf.open(QIODevice::WriteOnly);
        QVERIFY(coverImg.save(&buf, "PNG"));

        HttpFixture server;
        server.respond = [&](const QByteArray &request) {
            if (request.startsWith("GET /api/library/albums")) {
                return HttpFixture::Response{
                    "{\"albums\":[{\"id\":1,\"title\":\"Boot Album\",\"artist\":\"Artist\",\"artUrl\":\"/api/art?album_id=1\"}],\"total\":1}"};
            }
            if (request.startsWith("GET /api/art")) return HttpFixture::Response{png};
            return HttpFixture::Response{"{}"};
        };

        MainWindow window(server.url(), false, false, {}, true);
        window.resize(800, 480);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        // Boot splash overlay appears at startFullView launch and dismisses cleanly once first cover paints.
        QTRY_VERIFY(window.findChild<QWidget *>("bootSplashOverlay") == nullptr);
    }
};
QTEST_MAIN(NativeTests)
#include "NativeTests.moc"
