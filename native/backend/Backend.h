#pragma once

#include "audio/Equalizer.h"
#include "backend/CloudSources.h"
#include "networking/ApiClient.h"
#include <QHash>
#include <QJsonArray>
#include <QPair>
#include <QSet>
#include <QVector>
#include <QThreadPool>
#include <QTimer>
#include <QElapsedTimer>
#include <atomic>
#include <memory>

class QTemporaryDir;

namespace PiTunes {
struct NavidromeSyncState;
class Backend : public QObject {
    Q_OBJECT
public:
    explicit Backend(QString initialFolder = {}, QObject *parent = nullptr,
                     QString indexPath = {}, bool silentOutput = false);
    ~Backend() override;
    ApiClient::LocalDispatch transport();

signals:
    void libraryChanged();
    void radioUpdated();

private:
    struct Data;
    std::unique_ptr<Data> m_data;
    QString m_folder;
    QString m_index;
    QString m_artCache;
    int m_artDisplayEdge = 320;
    int m_artMicroEdge = 64;
    std::shared_ptr<std::atomic<bool>> m_artWarmCancel;
    QThreadPool m_artWarmer;
    std::shared_ptr<NavidromeSyncState> m_navSync;
    std::atomic<quint64> m_navPlayGen{0};
    QString m_navUrl;
    QString m_navUser;
    QString m_navPass;
    QString m_navSourceMode = "all";
    QString m_navError;
    QString m_navServerVersion;
    std::shared_ptr<QTemporaryDir> m_navTempAudio;
    bool m_navConnected = false;
    bool m_navSyncing = false;
    qint64 m_navLastSync = 0;
    QElapsedTimer m_navFavSyncClock;
    bool m_navFavSyncActive = false;
    QVector<QPair<QUrl, ApiClient::BytesCallback>> m_navFavPendingReads;
    QHash<QString, bool> m_navPendingFavMutations;
    int m_navPendingFavPushCount = 0;
    bool m_scanning = false;
    QTimer m_finishPlayback;
#ifdef Q_OS_MACOS
    QTimer m_prepareExpiry;
    void prepareNavidromeTrack(const QJsonObject &candidate);
    void clearPreparedTrack();
#endif
    QNetworkAccessManager m_radioNetwork;
    QElapsedTimer m_radioConnectTime;
    std::shared_ptr<std::atomic<bool>> m_radioEnrichCancel;
    QSet<QString> m_attemptedRadioFavicons;
    bool m_enrichingRadio = false;
    EqualizerSettings m_eqSettings;
    std::unique_ptr<CloudSources> m_cloudSources;
    QJsonObject equalizerPayload(const QString &message = {}) const;
    void scan();
    void warmArtCache();
    void enrichRadioFavicons();
    void loadNavidromeConfig();
    void saveNavidromeConfig();
    QJsonObject navidromeStatus() const;
    void startNavidromeSync();
    void syncNavidromeFavouritesAsync(const QUrl &url, ApiClient::BytesCallback callback, bool force);
    void dispatch(const QUrl &url, bool mutation, const QByteArray &body, ApiClient::BytesCallback callback);
    QJsonObject query(const QUrl &url);
    QJsonObject mutate(const QString &path, const QJsonObject &body);
    QJsonObject status() const;
    void play(int position, bool startPaused = false);
    void downloadNavidromeTrack(const QUrl &streamUrl, const QString &extension, double duration, bool startPaused);
    void advanceTrack(bool manual);
    void playLocalFile(const QString &file, double fallbackDuration, bool startPaused);
    void stop();
    void startOutput(double seconds, bool startPaused = false);
};
}
