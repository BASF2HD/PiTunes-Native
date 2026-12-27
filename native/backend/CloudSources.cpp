#include "backend/CloudSources.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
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

QStringList musicFilterArgs() {
    QStringList args;
    for (const auto &ext : musicExtensions()) {
        args << "--include" << ("*." + ext);
    }
    return args;
}

QStringList extraCopyFilterArgs() {
    return {
        "--include", "cover.*", "--include", "folder.jpg", "--include", "front.jpg",
        "--include", "*.lrc", "--include", "*.cue", "--include", "*.m3u", "--include", "*.m3u8",
    };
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

int countLocalAudioFiles(const QString &root) {
    if (!QFileInfo(root).isDir()) return 0;
    int count = 0;
    QDirIterator it(root, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        if (CloudSources::isMusicFileName(it.fileName())) ++count;
    }
    return count;
}

} // namespace

struct CloudSources::Impl {
    struct JobState {
        QString status;
        QString stage;
        int copied = 0;
        int total = -1;
        bool copyToLocal = false;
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

    QString configDir;
    QString storageDir;
    QString remotesFile;
    mutable QMutex mutex;
    QHash<QString, JobState> jobs;
    QHash<QString, QProcess *> mounts;
    QHash<QString, std::shared_ptr<LocalOAuthSession>> oauthSessions;
    std::atomic<bool> shuttingDown{false};
    std::vector<std::thread> workers;

    explicit Impl(QString root) {
        if (root.isEmpty()) {
            const auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
            root = base.isEmpty() ? QDir::homePath() + "/.pitunes-native" : base;
        }
        configDir = QDir(root).filePath("cloud-config");
        storageDir = QDir(root).filePath("cloud-sources");
        remotesFile = QDir(configDir).filePath("remotes.json");
        QDir().mkpath(configDir);
        QDir().mkpath(storageDir);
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
            errOut = "rclone is not installed. Install rclone (macOS: brew install rclone · Windows: winget install Rclone.Rclone) to connect cloud & SMB sources.";
            return false;
        }
        QProcess proc;
        proc.start(bin, args);
        if (!proc.waitForStarted(5000)) {
            errOut = "Could not start rclone.";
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

    void unmountRemote(const QString &id, const QString &localPath) {
        QProcess *existing = nullptr;
        {
            QMutexLocker lock(&mutex);
            existing = mounts.take(id);
        }
        if (existing) {
            if (existing->state() != QProcess::NotRunning) {
                existing->terminate();
                if (!existing->waitForFinished(3000)) {
                    existing->kill();
                    existing->waitForFinished(1500);
                }
            }
            existing->deleteLater();
        }
        if (!localPath.isEmpty() && QFileInfo(localPath).isDir()) {
#ifdef Q_OS_MACOS
            QProcess::execute("/sbin/umount", {localPath});
#elif defined(Q_OS_LINUX)
            if (QProcess::execute("fusermount3", {"-u", localPath}) != 0) {
                QProcess::execute("fusermount", {"-u", localPath});
            }
#endif
        }
    }

    bool mountRemoteBlocking(const QJsonObject &entry, const QString &folder, QString &errOut) {
        const auto bin = CloudSources::findRcloneExecutable();
        if (bin.isEmpty()) {
            errOut = "rclone is not installed.";
            return false;
        }
        const auto id = entry["id"].toString();
        const auto localPath = entry["localPath"].toString();
        unmountRemote(id, localPath);
        QDir().mkpath(localPath);

        const QString conf = confPathFor(entry);
        QStringList args;
#ifdef Q_OS_MACOS
        // rclone nfsmount uses macOS's built-in kernel NFS client — zero macFUSE required!
        args << "--config" << conf << "nfsmount" << ("music:" + folder) << localPath
             << "--read-only" << "--vfs-cache-mode" << "minimal" << "--dir-cache-time" << "5m";
#else
        args << "--config" << conf << "mount" << ("music:" + folder) << localPath
             << "--read-only" << "--vfs-cache-mode" << "minimal" << "--dir-cache-time" << "5m";
#endif
        auto *proc = new QProcess();
        proc->setProcessChannelMode(QProcess::SeparateChannels);
        proc->start(bin, args);
        if (!proc->waitForStarted(5000)) {
            errOut = "Could not start rclone mount.";
            proc->deleteLater();
            return false;
        }
        {
            QMutexLocker lock(&mutex);
            mounts.insert(id, proc);
        }

        // Wait up to 10 s for the remote folder to become readable (or fail early).
        for (int i = 0; i < 40 && !shuttingDown.load(); ++i) {
            if (proc->waitForFinished(250)) {
                const QString stderrText = QString::fromUtf8(proc->readAllStandardError()).trimmed();
                const auto lines = stderrText.split('\n', Qt::SkipEmptyParts);
                const QString detail = lines.isEmpty() ? QString("exit %1").arg(proc->exitCode()) : lines.last().trimmed().left(200);
                {
                    QMutexLocker lock(&mutex);
                    if (mounts.value(id) == proc) mounts.remove(id);
                }
                proc->deleteLater();
                errOut = QString("Unable to mount remote source (%1). Enable \"Copy music to local storage\" to import instead.").arg(detail);
                return false;
            }
            const auto entries = QDir(localPath).entryList(QDir::NoDotAndDotDot | QDir::AllEntries);
            if (!entries.isEmpty()) return true;
        }
        return proc->state() == QProcess::Running;
    }

    QJsonObject publicEntry(const QJsonObject &entry, const QString &activeFolder) const {
        const auto id = entry["id"].toString();
        const auto localPath = entry["localPath"].toString();
        JobState job;
        bool hasJob = false;
        bool mounted = false;
        {
            QMutexLocker lock(&mutex);
            if (jobs.contains(id)) { job = jobs.value(id); hasJob = true; }
            if (auto *p = mounts.value(id, nullptr)) mounted = (p->state() == QProcess::Running);
        }
        const auto progress = entry["progress"].toObject();
        const bool active = !activeFolder.isEmpty() && !localPath.isEmpty() &&
            QDir::cleanPath(activeFolder) == QDir::cleanPath(localPath);
        QJsonObject out{
            {"id", id},
            {"name", entry["name"].toString(id)},
            {"provider", entry["provider"].toString()},
            {"folder", entry["folder"].toString()},
            {"hasFolder", entry.contains("folder") && !entry["folder"].isNull()},
            {"copyToLocal", entry["copyToLocal"].toBool(false)},
            {"localPath", localPath},
            {"status", hasJob && !job.status.isEmpty() ? job.status : entry["status"].toString("ready")},
            {"stage", hasJob ? job.stage : QString()},
            {"copied", hasJob ? job.copied : progress["copied"].toInt(0)},
            {"mounted", mounted},
            {"active", active},
            {"error", hasJob && !job.message.isEmpty() ? job.message : entry["error"].toString()},
        };
        if (hasJob && job.total >= 0) out["total"] = job.total;
        else if (progress.contains("total")) out["total"] = progress["total"].toInt();
        return out;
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
        const auto localPath = QDir(storageDir).filePath(id);
        QDir().mkpath(localPath);
        QJsonObject stored = record;
        stored["id"] = id;
        stored["localPath"] = localPath;
        stored["status"] = "ready";
        stored["error"] = "";
        return updateRemote(id, stored);
    }

    bool mountSupported() const {
        if (CloudSources::findRcloneExecutable().isEmpty()) return false;
#ifdef Q_OS_MACOS
        return true; // rclone nfsmount uses macOS built-in NFS client
#elif defined(Q_OS_WIN)
        // WinFsp enables rclone mount on Windows; users without WinFsp can use Copy mode
        return QFileInfo::exists("C:/Program Files (x86)/WinFsp/bin/winfsp-x64.dll") ||
               QFileInfo::exists("C:/Program Files/WinFsp/bin/winfsp-x64.dll") ||
               QFileInfo::exists("C:/Program Files (x86)/WinFsp/bin/winfsp-x86.dll");
#else
        return QFileInfo::exists("/dev/fuse");
#endif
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
    QList<QPair<QString, QString>> activeMounts;
    {
        QMutexLocker lock(&d->mutex);
        const auto remotes = d->readRemotesUnlocked();
        for (auto it = d->mounts.begin(); it != d->mounts.end(); ++it) {
            activeMounts.append({it.key(), remotes[it.key()].toObject()["localPath"].toString()});
        }
    }
    for (const auto &pair : activeMounts) {
        d->unmountRemote(pair.first, pair.second);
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

QString CloudSources::findRcloneExecutable() {
    if (const auto fromPath = QStandardPaths::findExecutable("rclone"); !fromPath.isEmpty()) return fromPath;
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList candidates;
#ifdef Q_OS_WIN
    candidates << (appDir + "/rclone.exe")
               << "C:/Program Files/rclone/rclone.exe"
               << (qEnvironmentVariable("LOCALAPPDATA") + "/Microsoft/WinGet/Links/rclone.exe");
#elif defined(Q_OS_MACOS)
    candidates << (appDir + "/rclone")
               << "/opt/homebrew/bin/rclone"
               << "/usr/local/bin/rclone";
#else
    candidates << (appDir + "/rclone") << "/usr/bin/rclone" << "/usr/local/bin/rclone";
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
    const auto tokenRaw = body["token"].toString().trimmed();
    const auto mode = body["mode"].toString().trimmed().toLower();

    // Direct rclone authorize token paste mode
    if (mode == "token" || !tokenRaw.isEmpty()) {
        QString err;
        cleanRequired(tokenRaw, "authorization token", 16384, true, err);
        if (!err.isEmpty()) return {{"error", err}};
        const auto doc = QJsonDocument::fromJson(tokenRaw.toUtf8());
        if (!doc.isObject() || doc.object()["access_token"].toString().isEmpty()) {
            return {{"error", "Paste the JSON token printed by rclone authorize (starting with {\"access_token\": ...})."}};
        }
        const auto compactToken = QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
        QMap<QString, QString> cfg{{"type", provider}, {"token", compactToken}};
        QJsonObject record{{"name", name}, {"provider", provider}};
        if (provider == "drive") {
            cfg["scope"] = "drive.readonly";
        } else {
            QString driveId, driveType;
            if (!selectMainOneDrive(doc.object()["access_token"].toString(), driveId, driveType, err)) {
                return {{"error", err}};
            }
            cfg["drive_id"] = driveId;
            cfg["drive_type"] = driveType;
            cfg["access_scopes"] = "Files.Read offline_access";
            record["accountKey"] = oneDriveAccountKey(driveId);
            record["mainDriveVerified"] = true;
        }
        const auto entry = d->registerSource(record, cfg);
        return {{"ok", true}, {"source", d->publicEntry(entry, {})}, {"message", "Connected to " + label + "."}};
    }

    // Local browser OAuth via rclone (desktop macOS / Windows)
    const auto bin = findRcloneExecutable();
    if (bin.isEmpty()) {
        return {{"error", "rclone is not installed. Install rclone (macOS: brew install rclone · Windows: winget install Rclone.Rclone) to sign in to " + label + "."}};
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
    QStringList args{
        "--config", sess->confPath, "config", "create", "music", provider,
        "config_is_local=true", "config_auth_no_browser=false", "--no-output",
    };
    if (provider == "drive") {
        args << "scope=drive.readonly";
    } else {
        args << "access_scopes=Files.Read offline_access"
             << "auth_url=https://login.microsoftonline.com/common/oauth2/v2.0/authorize?prompt=select_account";
    }

    {
        QMutexLocker lock(&d->mutex);
        d->oauthSessions.insert(sess->id, sess);
    }

    auto recent = std::make_shared<QString>();
    connect(proc, &QProcess::readyReadStandardError, this, [this, sess, proc, recent] {
        *recent = (*recent + QString::fromUtf8(proc->readAllStandardError())).right(4096);
        static const QRegularExpression urlRe("http://127\\.0\\.0\\.1:53682/auth\\?state=[A-Za-z0-9_-]+");
        const auto m = urlRe.match(*recent);
        if (m.hasMatch()) {
            QMutexLocker lock(&d->mutex);
            sess->url = m.captured(0);
        }
    });

    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, sess, proc](int exitCode, QProcess::ExitStatus exitStatus) {
        proc->deleteLater();
        bool cancelled = false;
        {
            QMutexLocker lock(&d->mutex);
            cancelled = sess->cancelled;
        }
        if (cancelled || exitStatus != QProcess::NormalExit || exitCode != 0) {
            QFile::remove(sess->confPath);
            QMutexLocker lock(&d->mutex);
            sess->status = cancelled ? "cancelled" : "failed";
            if (!cancelled && sess->error.isEmpty()) sess->error = "Cloud sign-in did not complete.";
            return;
        }
        QFile f(sess->confPath);
        const QString text = f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
        f.close();
        static const QRegularExpression tokenRe("(?m)^token\\s*=\\s*(.+)$");
        const auto match = tokenRe.match(text);
        if (!match.hasMatch()) {
            QFile::remove(sess->confPath);
            QMutexLocker lock(&d->mutex);
            sess->status = "failed";
            sess->error = "No authorization token was saved.";
            return;
        }
        const QString tokenStr = match.captured(1).trimmed();
        const auto tokenObj = QJsonDocument::fromJson(tokenStr.toUtf8()).object();
        QMap<QString, QString> cfg{{"type", sess->provider}, {"token", tokenStr}};
        QJsonObject record{{"name", sess->name}, {"provider", sess->provider}};
        if (sess->provider == "drive") {
            cfg["scope"] = "drive.readonly";
        } else {
            QString driveId, driveType, err;
            if (!selectMainOneDrive(tokenObj["access_token"].toString(), driveId, driveType, err)) {
                QFile::remove(sess->confPath);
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
        QFile::remove(sess->confPath);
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
        {"error", sess->error},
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

QJsonObject CloudSources::activateSource(const QJsonObject &body, std::function<void(QString)> onReady) {
    const auto id = body["id"].toString().trimmed();
    if (!isValidIdentifier(id)) return {{"error", "Invalid source identifier."}};
    QString folder;
    if (!isValidRemotePath(body["folder"].toString(), &folder)) return {{"error", "Invalid remote folder path."}};
    const bool copyToLocal = body["copyToLocal"].toBool(false);

    QJsonObject entry;
    {
        QMutexLocker lock(&d->mutex);
        entry = d->readRemotesUnlocked()[id].toObject();
        if (entry.isEmpty() || entry["removed"].toBool()) return {{"error", "Unknown music source."}};
        if (d->jobs.value(id).status == "running") return {{"error", "This music source is already syncing."}};
        d->jobs.insert(id, {"running", copyToLocal ? "counting" : "mounting", 0, -1, copyToLocal, {}});
    }

    entry = d->updateRemote(id, {
        {"folder", folder},
        {"copyToLocal", copyToLocal},
        {"status", "running"},
        {"error", ""},
    });

    auto *self = this;
    d->workers.emplace_back([this, self, entry, id, folder, copyToLocal, onReady = std::move(onReady)]() {
        const auto localPath = entry["localPath"].toString();
        QString err;
        if (!copyToLocal) {
            if (!d->mountRemoteBlocking(entry, folder, err)) {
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
            if (onReady && !d->shuttingDown.load()) {
                QMetaObject::invokeMethod(self, [onReady, localPath] { onReady(localPath); }, Qt::QueuedConnection);
            }
            return;
        }

        d->unmountRemote(id, localPath);
        QDir().mkpath(localPath);
        QString sizeRaw;
        QStringList sizeArgs{"--config", d->confPathFor(entry), "size", "music:" + folder, "--json", "--ignore-case"};
        sizeArgs << musicFilterArgs();
        if (!d->runRcloneSync(sizeArgs, sizeRaw, err, {}, 600000)) {
            {
                QMutexLocker lock(&d->mutex);
                d->jobs[id].status = "failed";
                d->jobs[id].message = err;
            }
            d->updateRemote(id, {{"status", "failed"}, {"error", err}});
            return;
        }
        const int total = QJsonDocument::fromJson(sizeRaw.toUtf8()).object()["count"].toInt(0);
        if (total <= 0) {
            const QString noneErr = "No audio files were found in the selected folder.";
            {
                QMutexLocker lock(&d->mutex);
                d->jobs[id].status = "failed";
                d->jobs[id].message = noneErr;
            }
            d->updateRemote(id, {{"status", "failed"}, {"error", noneErr}});
            return;
        }
        {
            QMutexLocker lock(&d->mutex);
            d->jobs[id].total = total;
            d->jobs[id].stage = "copying";
        }
        QString copyOut;
        QStringList copyArgs{"--config", d->confPathFor(entry), "copy", "music:" + folder, localPath,
                             "--transfers", "3", "--ignore-case"};
        copyArgs << musicFilterArgs() << extraCopyFilterArgs();
        if (!d->runRcloneSync(copyArgs, copyOut, err, {}, 24 * 3600 * 1000)) {
            {
                QMutexLocker lock(&d->mutex);
                d->jobs[id].status = "failed";
                d->jobs[id].message = err;
            }
            d->updateRemote(id, {{"status", "failed"}, {"error", err}});
            return;
        }
        const int copied = countLocalAudioFiles(localPath);
        {
            QMutexLocker lock(&d->mutex);
            d->jobs[id].copied = copied;
            d->jobs[id].stage = "indexing";
            d->jobs[id].status = "complete";
        }
        d->updateRemote(id, {
            {"status", "complete"},
            {"progress", QJsonObject{{"total", total}, {"copied", copied}}},
            {"error", ""},
        });
        if (onReady && !d->shuttingDown.load()) {
            QMetaObject::invokeMethod(self, [onReady, localPath] { onReady(localPath); }, Qt::QueuedConnection);
        }
    });

    return {
        {"ok", true},
        {"id", id},
        {"status", "running"},
        {"message", copyToLocal ? "Importing music from source…" : "Mounting remote music source for direct streaming…"},
    };
}

QJsonObject CloudSources::removeSource(const QString &sourceId, const QString &activeFolder,
                                       std::function<void()> onRestoreLocal) {
    if (!isValidIdentifier(sourceId)) return {{"error", "Invalid source identifier."}};
    QJsonObject entry;
    {
        QMutexLocker lock(&d->mutex);
        entry = d->readRemotesUnlocked()[sourceId].toObject();
        if (entry.isEmpty()) return {{"error", "Unknown music source."}};
        if (d->jobs.value(sourceId).status == "running") {
            return {{"error", "Wait for the current sync to finish before removing this source."}};
        }
    }
    const auto localPath = entry["localPath"].toString();
    d->unmountRemote(sourceId, localPath);
    d->updateRemote(sourceId, {{"removed", true}, {"status", "removed"}});
    QFile::remove(d->confPathFor(entry));
    const bool wasActive = !activeFolder.isEmpty() && !localPath.isEmpty() &&
        QDir::cleanPath(activeFolder) == QDir::cleanPath(localPath);
    if (wasActive && onRestoreLocal) onRestoreLocal();
    return {{"ok", true}, {"removed", true}, {"message", "Music source removed."}};
}

void CloudSources::restoreActiveMount(const QString &activeFolder) {
    if (activeFolder.isEmpty() || !d->mountSupported()) return;
    QJsonObject remotes;
    {
        QMutexLocker lock(&d->mutex);
        remotes = d->readRemotesUnlocked();
    }
    const QString normActive = QDir::cleanPath(activeFolder);
    for (auto it = remotes.begin(); it != remotes.end(); ++it) {
        const auto entry = it.value().toObject();
        if (entry["removed"].toBool() || entry["copyToLocal"].toBool(false) || !entry.contains("folder")) continue;
        const auto localPath = entry["localPath"].toString();
        if (!localPath.isEmpty() && QDir::cleanPath(localPath) == normActive) {
            QString err;
            d->mountRemoteBlocking(entry, entry["folder"].toString(), err);
            break;
        }
    }
}

} // namespace PiTunes
