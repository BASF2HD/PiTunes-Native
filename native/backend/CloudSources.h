#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <functional>
#include <memory>

namespace PiTunes {

class CloudSources : public QObject {
    Q_OBJECT
public:
    explicit CloudSources(QString dataRoot = {}, QObject *parent = nullptr);
    ~CloudSources() override;

    static bool isValidIdentifier(const QString &id);
    static bool isValidRemotePath(const QString &path, QString *normalized = nullptr);
    static bool isMusicFileName(const QString &name);
    static QString findRcloneExecutable();

    QJsonObject listSources(const QString &activeFolder) const;
    QJsonObject connectSmbNas(const QJsonObject &body);
    QJsonObject startOAuth(const QJsonObject &body);
    QJsonObject oauthStatus(const QString &oauthId) const;
    QJsonObject cancelOAuth(const QString &oauthId);
    QJsonObject listRemoteContents(const QString &sourceId, const QString &path) const;
    QJsonObject activateSource(const QJsonObject &body, std::function<void(QString)> onReady);
    QJsonObject removeSource(const QString &sourceId, const QString &activeFolder,
                             std::function<void()> onRestoreLocal);
    void restoreActiveMount(const QString &activeFolder);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace PiTunes
