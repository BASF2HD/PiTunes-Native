#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUrl>
#include <functional>
#include <memory>

namespace PiTunes {

class CloudSources : public QObject {
    Q_OBJECT
public:
    struct ActivatedFolder {
        QString sourceId;
        QString sourceName;
        QString folder;
        QJsonArray files;
    };

    explicit CloudSources(QString dataRoot = {}, QObject *parent = nullptr);
    ~CloudSources() override;

    static bool isValidIdentifier(const QString &id);
    static bool isValidRemotePath(const QString &path, QString *normalized = nullptr);
    static bool isMusicFileName(const QString &name);
    static bool isArtworkFileName(const QString &name);
    static QString findRcloneExecutable();

    QJsonObject listSources(const QString &activeFolder) const;
    QJsonObject connectSmbNas(const QJsonObject &body);
    QJsonObject startOAuth(const QJsonObject &body);
    QJsonObject oauthStatus(const QString &oauthId) const;
    QJsonObject cancelOAuth(const QString &oauthId);
    QJsonObject listRemoteContents(const QString &sourceId, const QString &path) const;
    QJsonObject activateSource(const QJsonObject &body, std::function<void(ActivatedFolder)> onReady);
    QJsonObject removeSource(const QString &sourceId, std::function<void(QString)> onRemoved);
    QUrl streamUrlForRef(const QString &cloudRef, QString &errOut);
    static bool parseCloudRef(const QString &cloudRef, QString &sourceId, QString &relativePath);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace PiTunes
