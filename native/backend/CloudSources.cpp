#include "backend/CloudSources.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>

namespace PiTunes {
namespace {

const QStringList &musicExtensions() {
    static const QStringList exts{
        "mp3", "m4a", "aac", "flac", "wav", "alac", "ogg", "opus",
        "wma", "aiff", "aif", "ape", "dsf", "dff", "ac3", "mka", "mpc", "mp4", "wv",
    };
    return exts;
}

const QStringList &artworkExtensions() {
    static const QStringList exts{"jpg", "jpeg", "png", "webp"};
    return exts;
}

QString encodeUrlPath(const QString &relativePath) {
    QStringList encoded;
    for (const auto &seg : relativePath.split('/', Qt::SkipEmptyParts)) {
        encoded.append(QString::fromLatin1(QUrl::toPercentEncoding(seg)));
    }
    return encoded.join('/');
}

QString randomHex(int bytes) {
    QByteArray buf(bytes, Qt::Uninitialized);
    for (int i = 0; i < bytes; ++i) {
        buf[i] = char(QRandomGenerator::global()->bounded(256));
    }
    return QString::fromLatin1(buf.toHex());
}

QString cleanRequired(const QString &value, const QString &label, int maxLen, bool trim, QString &err) {
    if (value.size() > maxLen || value.contains('\r') || value.contains('\n') || value.contains(QChar(0))) {
        err = "Invalid " + label + ".";
        return {};
    }
    const QString out = trim ? value.trimmed() : value;
    if (out.isEmpty()) {
        err = "Enter a valid " + label + ".";
        return {};
    }
    return out;
}

QString oneDriveAccountKey(const QString &driveId) {
    return QString::fromLatin1(
        QCryptographicHash::hash(("onedrive:" + driveId).toUtf8(), QCryptographicHash::Sha256).toHex());
}

bool selectMainOneDrive(const QString &accessToken, QString &driveId, QString &driveType, QString &err) {
    QNetworkAccessManager nam;
    QNetworkRequest req(QUrl("https://graph.microsoft.com/v1.0/me/drive?$select=id,driveType"));
    req.setRawHeader("Authorization", ("Bearer " + accessToken).toUtf8());
    req.setRawHeader("Accept", "application/json");
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    auto *reply = nam.get(req);
    QObject::connect(&timeout, &QTimer::timeout, reply, &QNetworkReply::abort);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timeout.start(15000);
    loop.exec();
    const bool ok = reply->error() == QNetworkReply::NoError;
    const QByteArray payload = reply->readAll();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    reply->deleteLater();
    if (!ok) {
        err = status == 401
            ? "OneDrive authorization expired. Sign in again."
            : "Unable to locate your main OneDrive. Check internet connectivity.";
        return false;
    }
    const auto obj = QJsonDocument::fromJson(payload).object();
    driveId = obj["id"].toString().trimmed();
    driveType = obj["driveType"].toString().trimmed();
    if (driveId.isEmpty() || driveType.isEmpty()) {
        err = "Microsoft Graph did not return a main OneDrive identifier.";
        return false;
    }
    return true;
}

bool writePrivateText(const QString &path, const QString &content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    file.write(content.toUtf8());
    if (!file.commit()) return false;
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

} // namespace

struct CloudSources::Impl {
    struct JobState {
        QString status;
        QString stage;
        QString message;
    };

    struct LocalOAuthSession {
        QString id;
        QString provider;
        QString name;
        QString confPath;
        QString status = "running";
        QString url;
        QString sourceId;
        QString error;
        bool cancelled = false;
        QPointer<QProcess> process;
    };

    struct HttpServer {
        QProcess *proc = nullptr;
        quint16 port = 0;
        QString folder;
    };

    QString configDir;
    QString remotesFile;
    mutable QMutex mutex;
    mutable QMutex serverMutex;
    QHash<QString, JobState> jobs;
    QHash<QString, HttpServer> servers;
    QHash<QString, std::shared_ptr<LocalOAuthSession>> oauthSessions;
    std::atomic<bool> shuttingDown{false};
    std::vector<std::thread> workers;

    explicit Impl(QString root) {
        if (root.isEmpty()) {
            const auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
            root = base.isEmpty() ? QDir::homePath() + "/.pitunes-native" : base;
        }
        configDir = QDir(root).filePath("cloud-config");
        remotesFile = QDir(configDir).filePath("remotes.json");
        QDir().mkpath(configDir);
    }

    QJsonObject readRemotesUnlocked() const {
        QFile f(remotesFile);
        if (!f.open(QIODevice::ReadOnly)) return {};
        const auto doc = QJsonDocument::fromJson(f.readAll());
        return doc.isObject() ? doc.object() : QJsonObject{};
    }

    void writeRemotesUnlocked(const QJsonObject &remotes) const {
        writePrivateText(remotesFile, QString::fromUtf8(QJsonDocument(remotes).toJson(QJsonDocument::Indented)));
    }

    QJsonObject updateRemote(const QString &id, const QJsonObject &changes) {
        QMutexLocker lock(&mutex);
        auto remotes = readRemotesUnlocked();
        auto merged = remotes[id].toObject();
        for (auto it = changes.begin(); it != changes.end(); ++it) merged[it.key()] = it.value();
        remotes[id] = merged;
        writeRemotesUnlocked(remotes);
        return merged;
    }

    QString confPathFor(const QJsonObject &entry) const {
        const auto cid = entry["configId"].toString().isEmpty() ? entry["id"].toString() : entry["configId"].toString();
        return QDir(configDir).filePath(cid + ".conf");
    }

    bool writeRcloneConf(const QString &configId, const QMap<QString, QString> &kv) const {
        QStringList lines{"[music]"};
        for (auto it = kv.cbegin(); it != kv.cend(); ++it) {
            lines << (it.key() + " = " + it.value());
        }
        return writePrivateText(QDir(configDir).filePath(configId + ".conf"), lines.join('\n') + '\n');
    }

    bool runRcloneSync(const QStringList &args, QString &stdoutOut, QString &errOut,
                       const QByteArray &stdinData = {}, int timeoutMs = 60000) const {
        const auto bin = CloudSources::findRcloneExecutable();
        if (bin.isEmpty()) {
            errOut = "Cloud & NAS streaming component is missing. Reinstall PiTunes Native.";
            return false;
        }
        QProcess proc;
        proc.start(bin, args);
        if (!proc.waitForStarted(5000)) {
            errOut = "Could not start the cloud streaming helper.";
            return false;
        }
        if (!stdinData.isEmpty()) proc.write(stdinData);
        proc.closeWriteChannel();
        if (!proc.waitForFinished(timeoutMs)) {
            proc.kill();
            proc.waitForFinished(2000);
            errOut = "Source operation timed out. Check network connectivity.";
            return false;
        }
        stdoutOut = QString::fromUtf8(proc.readAllStandardOutput());
        const QString stderrText = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
            const auto lines = stderrText.split('\n', Qt::SkipEmptyParts);
            const auto detail = lines.isEmpty() ? QString("exit code %1").arg(proc.exitCode()) : lines.last().trimmed().left(220);
            errOut = "Source operation failed: " + detail;
            return false;
        }
        return true;
    }

    void stopHttpServer(const QString &id) {
        QProcess *existing = nullptr;
        {
            QMutexLocker lock(&serverMutex);
            if (servers.contains(id)) {
                existing = servers.take(id).proc;
            }
        }
        if (existing) {
            if (existing->state() != QProcess::NotRunning) {
                existing->terminate();
                if (!existing->waitForFinished(2000)) {
                    existing->kill();
                    existing->waitForFinished(1000);
                }
            }
            delete existing;
        }
    }

    // Pure userspace localhost HTTP streaming server (zero kernel NFS/FUSE/WinFsp mounts).
    quint16 ensureHttpServer(const QJsonObject &entry, const QString &folder, QString &errOut) {
        const auto id = entry["id"].toString();
        QMutexLocker lock(&serverMutex);
        if (servers.contains(id)) {
            const auto &cur = servers[id];
            if (cur.proc && cur.proc->state() == QProcess::Running && cur.folder == folder && cur.port != 0) {
                return cur.port;
            }
            QProcess *old = servers.take(id).proc;
            if (old) {
                if (old->state() != QProcess::NotRunning) {
                    old->terminate();
                    if (!old->waitForFinished(1500)) {
                        old->kill();
                        old->waitForFinished(1000);
                    }
                }
                delete old;
            }
        }

        const auto bin = CloudSources::findRcloneExecutable();
        if (bin.isEmpty()) {
            errOut = "Cloud & NAS streaming component is missing. Reinstall PiTunes Native.";
            return 0;
        }

        QTcpServer probePort;
        if (!probePort.listen(QHostAddress::LocalHost, 0)) {
            errOut = "Could not reserve a local streaming port.";
            return 0;
        }
        const quint16 port = probePort.serverPort();
        probePort.close();

        const QString conf = confPathFor(entry);
        const QStringList args{
            "--config", conf,
            "serve", "http", "music:" + folder,
            "--addr", QString("127.0.0.1:%1").arg(port),
            "--read-only",
            "--vfs-cache-mode", "minimal",
            "--dir-cache-time", "5m",
            "--no-modtime",
        };
        auto *proc = new QProcess();
        proc->setProcessChannelMode(QProcess::MergedChannels);
        proc->start(bin, args);
        if (!proc->waitForStarted(5000)) {
            errOut = "Could not start the read-only cloud streaming helper.";
            delete proc;
            return 0;
        }

        // Wait up to 6 s in fast 40 ms increments for localhost HTTP socket readiness (typically ~50 ms).
        for (int i = 0; i < 150 && !shuttingDown.load(); ++i) {
            if (proc->waitForFinished(40)) {
                const QString outText = QString::fromUtf8(proc->readAllStandardOutput()).trimmed();
                const auto lines = outText.split('\n', Qt::SkipEmptyParts);
                const QString detail = lines.isEmpty() ? QString("exit %1").arg(proc->exitCode()) : lines.last().trimmed().left(180);
                delete proc;
                errOut = QString("Unable to stream remote folder (%1).").arg(detail);
                return 0;
            }
            QTcpSocket sock;
            sock.connectToHost(QHostAddress::LocalHost, port);
            if (sock.waitForConnected(40)) {
                sock.disconnectFromHost();
                servers.insert(id, {proc, port, folder});
                return port;
            }
        }
        if (proc->state() == QProcess::Running) {
            servers.insert(id, {proc, port, folder});
            return port;
        }
        delete proc;
        errOut = "Timed out starting the read-only cloud music stream.";
        return 0;
    }

    QJsonObject publicEntry(const QJsonObject &entry, const QString &activeFolder) const {
        Q_UNUSED(activeFolder);
        const auto id = entry["id"].toString();
        JobState job;
        bool hasJob = false;
        bool serving = false;
        {
            QMutexLocker lock(&mutex);
            if (jobs.contains(id)) { job = jobs.value(id); hasJob = true; }
        }
        {
            QMutexLocker lock(&serverMutex);
            if (servers.contains(id)) {
                const auto &srv = servers[id];
                serving = srv.proc && srv.proc->state() == QProcess::Running;
            }
        }
        const bool hasFolder = entry.contains("folder") && !entry["folder"].isNull();
        const QString effectiveStatus = hasJob && !job.status.isEmpty() ? job.status : entry["status"].toString("ready");
        return {
            {"id", id},
            {"name", entry["name"].toString(id)},
            {"provider", entry["provider"].toString()},
            {"folder", entry["folder"].toString()},
            {"hasFolder", hasFolder},
            {"status", effectiveStatus},
            {"stage", hasJob ? job.stage : QString()},
            {"mounted", serving},
            {"active", hasFolder && effectiveStatus == "complete"},
            {"error", hasJob && !job.message.isEmpty() ? job.message : entry["error"].toString()},
        };
    }

    QJsonObject registerSource(const QJsonObject &record, const QMap<QString, QString> &config) {
        const auto accountKey = record["accountKey"].toString();
        if (!accountKey.isEmpty()) {
            QMutexLocker lock(&mutex);
            const auto remotes = readRemotesUnlocked();
            for (auto it = remotes.begin(); it != remotes.end(); ++it) {
                const auto existing = it.value().toObject();
                if (!existing["removed"].toBool() && existing["accountKey"].toString() == accountKey) {
                    const auto cid = existing["configId"].toString().isEmpty()
                        ? existing["id"].toString() : existing["configId"].toString();
                    writeRcloneConf(cid, config);
                    lock.unlock();
                    return updateRemote(existing["id"].toString(), {{"name", record["name"].toString(existing["name"].toString())}, {"error", ""}});
                }
            }
        }
        const auto id = randomHex(12);
        writeRcloneConf(id, config);
        QJsonObject stored = record;
        stored["id"] = id;
        stored["status"] = "ready";
        stored["error"] = "";
        return updateRemote(id, stored);
    }

    bool mountSupported() const {
        return !CloudSources::findRcloneExecutable().isEmpty();
    }
};

CloudSources::CloudSources(QString dataRoot, QObject *parent)
    : QObject(parent), d(std::make_unique<Impl>(std::move(dataRoot))) {}

CloudSources::~CloudSources() {
    d->shuttingDown.store(true);
    {
        QMutexLocker lock(&d->mutex);
        for (auto &sess : d->oauthSessions) {
            if (sess && sess->process && sess->process->state() != QProcess::NotRunning) {
                sess->cancelled = true;
                sess->process->kill();
            }
        }
    }
    for (auto &t : d->workers) {
        if (t.joinable()) t.join();
    }
    QStringList ids;
    {
        QMutexLocker lock(&d->serverMutex);
        ids = d->servers.keys();
    }
    for (const auto &id : ids) {
        d->stopHttpServer(id);
    }
}

bool CloudSources::isValidIdentifier(const QString &id) {
    static const QRegularExpression re("^[A-Za-z0-9][A-Za-z0-9_-]{0,99}$");
    return re.match(id).hasMatch();
}

bool CloudSources::isValidRemotePath(const QString &path, QString *normalized) {
    if (path.size() > 2048 || path.startsWith('/') || path.contains('\r') || path.contains('\n') || path.contains(QChar(0))) {
        return false;
    }
    const auto parts = path.split('/', Qt::SkipEmptyParts);
    if (parts.contains("..")) return false;
    if (normalized) *normalized = parts.join('/');
    return true;
}

bool CloudSources::isMusicFileName(const QString &name) {
    const int dot = name.lastIndexOf('.');
    if (dot <= 0 || dot + 1 >= name.size()) return false;
    return musicExtensions().contains(name.mid(dot + 1).toLower());
}

bool CloudSources::isArtworkFileName(const QString &name) {
    const int dot = name.lastIndexOf('.');
    if (dot <= 0 || dot + 1 >= name.size()) return false;
    return artworkExtensions().contains(name.mid(dot + 1).toLower());
}

bool CloudSources::parseCloudRef(const QString &cloudRef, QString &sourceId, QString &relativePath) {
    if (!cloudRef.startsWith("cloud:")) return false;
    const QString rest = cloudRef.mid(6);
    const int slash = rest.indexOf('/');
    if (slash <= 0) return false;
    const QString sid = rest.left(slash);
    const QString rel = rest.mid(slash + 1);
    QString cleanRel;
    if (!isValidIdentifier(sid) || !isValidRemotePath(rel, &cleanRel) || cleanRel.isEmpty()) return false;
    sourceId = sid;
    relativePath = cleanRel;
    return true;
}

QString CloudSources::findRcloneExecutable() {
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList bundledFirst;
#ifdef Q_OS_WIN
    bundledFirst << (appDir + "/rclone.exe");
#else
    bundledFirst << (appDir + "/rclone");
#endif
    for (const auto &c : bundledFirst) {
        if (QFileInfo(c).isExecutable()) return c;
    }
    if (const auto fromPath = QStandardPaths::findExecutable("rclone"); !fromPath.isEmpty()) return fromPath;
    QStringList candidates;
#ifdef Q_OS_WIN
    candidates << "C:/Program Files/rclone/rclone.exe"
               << (qEnvironmentVariable("LOCALAPPDATA") + "/Microsoft/WinGet/Links/rclone.exe");
#elif defined(Q_OS_MACOS)
    candidates << "/opt/homebrew/bin/rclone"
               << "/usr/local/bin/rclone";
#else
    candidates << "/usr/bin/rclone" << "/usr/local/bin/rclone";
#endif
    for (const auto &c : candidates) {
        if (QFileInfo(c).isExecutable()) return c;
    }
    return {};
}

QJsonObject CloudSources::listSources(const QString &activeFolder) const {
    QJsonObject remotes;
    {
        QMutexLocker lock(&d->mutex);
        remotes = d->readRemotesUnlocked();
    }
    QVector<QJsonObject> list;
    for (auto it = remotes.begin(); it != remotes.end(); ++it) {
        const auto obj = it.value().toObject();
        if (!obj["removed"].toBool()) list.append(d->publicEntry(obj, activeFolder));
    }
    std::sort(list.begin(), list.end(), [](const QJsonObject &a, const QJsonObject &b) {
        const auto pa = a["provider"].toString(), pb = b["provider"].toString();
        if (pa != pb) return pa < pb;
        return a["name"].toString().toLower() < b["name"].toString().toLower();
    });
    QJsonArray arr;
    for (const auto &item : list) arr.append(item);
    return {
        {"ok", true},
        {"rcloneAvailable", !findRcloneExecutable().isEmpty()},
        {"mountSupported", d->mountSupported()},
        {"localBrowserAuth", true},
        {"sources", arr},
    };
}

QJsonObject CloudSources::connectSmbNas(const QJsonObject &body) {
    QString err;
    const auto host = cleanRequired(body["host"].toString(), "NAS host or IP address", 255, true, err);
    if (!err.isEmpty()) return {{"error", err}};
    static const QRegularExpression hostRe("^[A-Za-z0-9._:\\[\\]-]{1,255}$");
    if (!hostRe.match(host).hasMatch()) return {{"error", "Enter a valid NAS hostname or IP address."}};
    const auto user = cleanRequired(body["user"].toString(), "NAS username", 128, true, err);
    if (!err.isEmpty()) return {{"error", err}};
    const auto password = cleanRequired(body["password"].toString(), "NAS password", 512, false, err);
    if (!err.isEmpty()) return {{"error", err}};
    const auto domain = body["domain"].toString().trimmed();
    if (domain.size() > 128 || domain.contains('\r') || domain.contains('\n')) {
        return {{"error", "Invalid NAS domain."}};
    }
    const auto name = body["name"].toString().trimmed().isEmpty() ? QString("NAS (%1)").arg(host) : body["name"].toString().trimmed();

    QString obscured;
    if (!d->runRcloneSync({"obscure", "-"}, obscured, err, (password + "\n").toUtf8(), 15000)) {
        return {{"error", err}};
    }
    QMap<QString, QString> cfg{{"type", "smb"}, {"host", host}, {"user", user}, {"pass", obscured.trimmed()}};
    if (!domain.isEmpty()) cfg["domain"] = domain;

    // Probe connection before saving so bad host/password fails cleanly.
    const auto probeId = "probe-" + randomHex(6);
    d->writeRcloneConf(probeId, cfg);
    const auto probePath = QDir(d->configDir).filePath(probeId + ".conf");
    QString probeOut;
    const bool probed = d->runRcloneSync({"--config", probePath, "lsjson", "music:", "--dirs-only"}, probeOut, err, {}, 25000);
    QFile::remove(probePath);
    if (!probed) return {{"error", err}};

    const auto entry = d->registerSource({{"name", name}, {"provider", "smb"}, {"host", host}}, cfg);
    return {{"ok", true}, {"source", d->publicEntry(entry, {})}, {"message", QString("Connected to NAS \"%1\".").arg(name)}};
}

QJsonObject CloudSources::startOAuth(const QJsonObject &body) {
    const auto provider = body["provider"].toString().trimmed().toLower();
    if (provider != "drive" && provider != "onedrive") {
        return {{"error", "Select Google Drive or OneDrive."}};
    }
    const auto label = provider == "onedrive" ? QString("OneDrive") : QString("Google Drive");
    const auto name = body["name"].toString().trimmed().isEmpty() ? label : body["name"].toString().trimmed();

    // Browser OAuth sign-in (normal Google / Microsoft account login)
    const auto bin = findRcloneExecutable();
    if (bin.isEmpty()) {
        return {{"error", "Cloud streaming component is missing. Reinstall PiTunes Native to sign in to " + label + "."}};
    }
    {
        QMutexLocker lock(&d->mutex);
        for (const auto &sess : d->oauthSessions) {
            if (sess && sess->status == "running") {
                return {{"error", "Complete or cancel the current cloud sign-in first."}};
            }
        }
    }

    auto sess = std::make_shared<Impl::LocalOAuthSession>();
    sess->id = randomHex(12);
    sess->provider = provider;
    sess->name = name;
    sess->confPath = QDir(d->configDir).filePath("oauth-" + sess->id + ".conf");

    auto *proc = new QProcess(this);
    sess->process = proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    if (provider == "drive") {
        env.insert("RCLONE_DRIVE_SCOPE", "drive.readonly");
    } else {
        env.insert("RCLONE_ONEDRIVE_ACCESS_SCOPES", "Files.Read offline_access");
        env.insert("RCLONE_ONEDRIVE_AUTH_URL",
                   "https://login.microsoftonline.com/common/oauth2/v2.0/authorize?prompt=select_account");
    }
    proc->setProcessEnvironment(env);
    QStringList args{
        "--config", sess->confPath, "authorize", provider, "--auth-no-open-browser",
    };

    {
        QMutexLocker lock(&d->mutex);
        d->oauthSessions.insert(sess->id, sess);
    }

    auto recentErr = std::make_shared<QString>();
    auto capturedOut = std::make_shared<QString>();
    connect(proc, &QProcess::readyReadStandardOutput, this, [proc, capturedOut] {
        *capturedOut += QString::fromUtf8(proc->readAllStandardOutput());
    });
    connect(proc, &QProcess::readyReadStandardError, this, [this, sess, proc, recentErr] {
        *recentErr = (*recentErr + QString::fromUtf8(proc->readAllStandardError())).right(4096);
        static const QRegularExpression urlRe("http://127\\.0\\.0\\.1:53682/auth\\?state=[A-Za-z0-9_-]+");
        const auto m = urlRe.match(*recentErr);
        if (m.hasMatch()) {
            QMutexLocker lock(&d->mutex);
            sess->url = m.captured(0);
        }
    });

    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, sess, proc, capturedOut, recentErr](int exitCode, QProcess::ExitStatus exitStatus) {
        *capturedOut += QString::fromUtf8(proc->readAllStandardOutput());
        *recentErr = (*recentErr + QString::fromUtf8(proc->readAllStandardError())).right(4096);
        proc->deleteLater();
        QFile::remove(sess->confPath);
        bool cancelled = false;
        {
            QMutexLocker lock(&d->mutex);
            cancelled = sess->cancelled;
        }
        if (cancelled || exitStatus != QProcess::NormalExit || exitCode != 0) {
            const auto errLines = recentErr->trimmed().split('\n', Qt::SkipEmptyParts);
            QMutexLocker lock(&d->mutex);
            sess->status = cancelled ? "cancelled" : "failed";
            if (!cancelled && sess->error.isEmpty()) {
                sess->error = errLines.isEmpty()
                    ? QString("Cloud sign-in did not complete.")
                    : errLines.last().trimmed().left(180);
            }
            return;
        }
        QJsonObject tokenObj;
        QString tokenStr;
        for (const auto &rawLine : capturedOut->split('\n', Qt::SkipEmptyParts)) {
            const QString line = rawLine.trimmed();
            if (!line.startsWith('{') || !line.endsWith('}')) continue;
            const auto doc = QJsonDocument::fromJson(line.toUtf8());
            if (doc.isObject() && !doc.object()["access_token"].toString().isEmpty()) {
                tokenObj = doc.object();
                tokenStr = QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
                break;
            }
        }
        if (tokenStr.isEmpty()) {
            QMutexLocker lock(&d->mutex);
            sess->status = "failed";
            sess->error = "No authorization token was received from sign-in.";
            return;
        }
        QMap<QString, QString> cfg{{"type", sess->provider}, {"token", tokenStr}};
        QJsonObject record{{"name", sess->name}, {"provider", sess->provider}};
        if (sess->provider == "drive") {
            cfg["scope"] = "drive.readonly";
        } else {
            QString driveId, driveType, err;
            if (!selectMainOneDrive(tokenObj["access_token"].toString(), driveId, driveType, err)) {
                QMutexLocker lock(&d->mutex);
                sess->status = "failed";
                sess->error = err;
                return;
            }
            cfg["drive_id"] = driveId;
            cfg["drive_type"] = driveType;
            cfg["access_scopes"] = "Files.Read offline_access";
            record["accountKey"] = oneDriveAccountKey(driveId);
            record["mainDriveVerified"] = true;
        }
        const auto entry = d->registerSource(record, cfg);
        QMutexLocker lock(&d->mutex);
        sess->sourceId = entry["id"].toString();
        sess->status = "complete";
        sess->url.clear();
    });

    proc->start(bin, args);
    QTimer::singleShot(600000, this, [this, sess] {
        QMutexLocker lock(&d->mutex);
        if (sess->status == "running" && sess->process && sess->process->state() != QProcess::NotRunning) {
            sess->cancelled = true;
            sess->process->kill();
        }
    });

    return {{"ok", true}, {"local", true}, {"id", sess->id}, {"message", "Complete sign-in in your browser…"}};
}

QJsonObject CloudSources::oauthStatus(const QString &oauthId) const {
    if (!isValidIdentifier(oauthId)) return {{"error", "Invalid sign-in session."}};
    QMutexLocker lock(&d->mutex);
    const auto sess = d->oauthSessions.value(oauthId);
    if (!sess) return {{"error", "Unknown sign-in session."}};
    return {
        {"ok", true},
        {"id", sess->id},
        {"status", sess->status},
        {"url", sess->url},
        {"sourceId", sess->sourceId},
        {"message", sess->error},
    };
}

QJsonObject CloudSources::cancelOAuth(const QString &oauthId) {
    if (!isValidIdentifier(oauthId)) return {{"error", "Invalid sign-in session."}};
    QPointer<QProcess> proc;
    {
        QMutexLocker lock(&d->mutex);
        auto sess = d->oauthSessions.value(oauthId);
        if (!sess) return {{"error", "Unknown sign-in session."}};
        sess->cancelled = true;
        sess->status = "cancelled";
        proc = sess->process;
    }
    if (proc && proc->state() != QProcess::NotRunning) proc->terminate();
    return {{"ok", true}, {"status", "cancelled"}};
}

QJsonObject CloudSources::listRemoteContents(const QString &sourceId, const QString &path) const {
    if (!isValidIdentifier(sourceId)) return {{"error", "Invalid source identifier."}};
    QString folder;
    if (!isValidRemotePath(path, &folder)) return {{"error", "Invalid remote folder path."}};
    QJsonObject entry;
    {
        QMutexLocker lock(&d->mutex);
        entry = d->readRemotesUnlocked()[sourceId].toObject();
    }
    if (entry.isEmpty() || entry["removed"].toBool()) return {{"error", "Unknown music source."}};

    QString raw, err;
    if (!d->runRcloneSync({"--config", d->confPathFor(entry), "lsjson", "music:" + folder,
                           "--no-modtime", "--no-mimetype"}, raw, err, {}, 60000)) {
        return {{"error", err}};
    }
    const auto items = QJsonDocument::fromJson(raw.toUtf8()).array();
    QStringList dirs;
    QJsonArray music;
    int musicCount = 0;
    for (const auto &v : items) {
        const auto obj = v.toObject();
        const auto name = obj["Name"].toString();
        if (name.isEmpty()) continue;
        if (obj["IsDir"].toBool()) {
            dirs.append(name);
        } else if (isMusicFileName(name)) {
            ++musicCount;
            if (music.size() < 50) music.append(QJsonObject{{"name", name}, {"size", obj["Size"].toDouble()}});
        }
    }
    std::sort(dirs.begin(), dirs.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    QJsonArray dirArr;
    for (const auto &dir : dirs) dirArr.append(dir);
    return {
        {"ok", true},
        {"id", sourceId},
        {"path", folder},
        {"directories", dirArr},
        {"musicCount", musicCount},
        {"music", music},
    };
}

QJsonObject CloudSources::activateSource(const QJsonObject &body, std::function<void(ActivatedFolder)> onReady) {
    const auto id = body["id"].toString().trimmed();
    if (!isValidIdentifier(id)) return {{"error", "Invalid source identifier."}};
    QString folder;
    if (!isValidRemotePath(body["folder"].toString(), &folder)) return {{"error", "Invalid remote folder path."}};

    QJsonObject entry;
    {
        QMutexLocker lock(&d->mutex);
        entry = d->readRemotesUnlocked()[id].toObject();
        if (entry.isEmpty() || entry["removed"].toBool()) return {{"error", "Unknown music source."}};
        if (d->jobs.value(id).status == "running") return {{"error", "This music source is already connecting."}};
        d->jobs.insert(id, {"running", "scanning", {}});
    }

    entry = d->updateRemote(id, {
        {"folder", folder},
        {"status", "running"},
        {"error", ""},
    });

    auto *self = this;
    d->workers.emplace_back([this, self, entry, id, folder, onReady = std::move(onReady)]() {
        QString err;
        // 1. Fast recursive listing of audio & cover art files in the chosen folder.
        QString raw;
        if (!d->runRcloneSync({"--config", d->confPathFor(entry), "lsjson", "-R", "--files-only",
                               "--no-modtime", "--no-mimetype", "music:" + folder},
                              raw, err, {}, 300000)) {
            {
                QMutexLocker lock(&d->mutex);
                d->jobs[id].status = "failed";
                d->jobs[id].message = err;
            }
            d->updateRemote(id, {{"status", "failed"}, {"error", err}});
            return;
        }
        const auto allItems = QJsonDocument::fromJson(raw.toUtf8()).array();
        QJsonArray relevant;
        int audioCount = 0;
        for (const auto &v : allItems) {
            const auto obj = v.toObject();
            if (obj["IsDir"].toBool()) continue;
            const auto relPath = obj["Path"].toString();
            const auto name = obj["Name"].toString();
            if (relPath.isEmpty() || name.isEmpty()) continue;
            if (isMusicFileName(name)) {
                ++audioCount;
                relevant.append(QJsonObject{{"path", relPath}, {"name", name}, {"kind", "audio"}});
            } else if (isArtworkFileName(name)) {
                relevant.append(QJsonObject{{"path", relPath}, {"name", name}, {"kind", "art"}});
            }
        }
        if (audioCount == 0) {
            const QString noneErr = "No audio files were found in the selected folder.";
            {
                QMutexLocker lock(&d->mutex);
                d->jobs[id].status = "failed";
                d->jobs[id].message = noneErr;
            }
            d->updateRemote(id, {{"status", "failed"}, {"error", noneErr}});
            return;
        }

        // 2. Start read-only localhost HTTP stream server (zero kernel mounts / zero drivers).
        if (d->ensureHttpServer(entry, folder, err) == 0) {
            {
                QMutexLocker lock(&d->mutex);
                d->jobs[id].status = "failed";
                d->jobs[id].message = err;
            }
            d->updateRemote(id, {{"status", "failed"}, {"error", err}});
            return;
        }

        {
            QMutexLocker lock(&d->mutex);
            d->jobs[id].stage = "indexing";
            d->jobs[id].status = "complete";
        }
        d->updateRemote(id, {{"status", "complete"}, {"error", ""}});
        ActivatedFolder payload{id, entry["name"].toString(id), folder, relevant};
        if (onReady && !d->shuttingDown.load()) {
            QMetaObject::invokeMethod(self, [onReady, payload = std::move(payload)]() mutable {
                onReady(std::move(payload));
            }, Qt::QueuedConnection);
        }
    });

    return {
        {"ok", true},
        {"id", id},
        {"status", "running"},
        {"message", "Indexing read-only cloud music stream…"},
    };
}

QJsonObject CloudSources::removeSource(const QString &sourceId, std::function<void(QString)> onRemoved) {
    if (!isValidIdentifier(sourceId)) return {{"error", "Invalid source identifier."}};
    QJsonObject entry;
    {
        QMutexLocker lock(&d->mutex);
        entry = d->readRemotesUnlocked()[sourceId].toObject();
        if (entry.isEmpty()) return {{"error", "Unknown music source."}};
        if (d->jobs.value(sourceId).status == "running") {
            return {{"error", "Wait for the current indexing to finish before removing this source."}};
        }
    }
    d->stopHttpServer(sourceId);
    d->updateRemote(sourceId, {{"removed", true}, {"status", "removed"}});
    QFile::remove(d->confPathFor(entry));
    if (onRemoved) onRemoved(sourceId);
    return {{"ok", true}, {"removed", true}, {"id", sourceId}, {"message", "Music source removed."}};
}

QUrl CloudSources::streamUrlForRef(const QString &cloudRef, QString &errOut) {
    QString sid, relPath;
    if (!parseCloudRef(cloudRef, sid, relPath)) {
        errOut = "Invalid cloud media reference.";
        return {};
    }
    QJsonObject entry;
    {
        QMutexLocker lock(&d->mutex);
        entry = d->readRemotesUnlocked()[sid].toObject();
    }
    if (entry.isEmpty() || entry["removed"].toBool() || !entry.contains("folder")) {
        errOut = "This cloud music source is no longer connected.";
        return {};
    }
    const quint16 port = d->ensureHttpServer(entry, entry["folder"].toString(), errOut);
    if (port == 0) return {};
    return QUrl(QString("http://127.0.0.1:%1/%2").arg(port).arg(encodeUrlPath(relPath)));
}

} // namespace PiTunes
