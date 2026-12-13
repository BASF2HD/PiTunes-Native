#pragma once
#include "networking/ApiClient.h"
#include <QCache>
#include <QImage>
#include <QSet>
#include <QThreadPool>
#include <QVector>

namespace PiTunes {
struct Artwork {
    QImage cover, reflection;
    QImage motionCover, motionReflection;
    qint64 requestedAtMs = -1, transferMs = -1, decodeMs = -1;
};
class ArtworkCache : public QObject {
    Q_OBJECT
public:
    explicit ArtworkCache(ApiClient *api, int budgetMiB = 12, QObject *parent = nullptr, int thumbnailPx = 0);
    ~ArtworkCache() override;
    const Artwork *find(const QString &key) const;
    const Artwork *findPreview(const QString &key) const;
    // Only the most recent visible window can enqueue work.
    void prefetch(const QStringList &keys, bool previews = false);
    int prefetchCapacity() const;
    int displayArtworkPx() const { return m_edge; }
    int previewArtworkPx() const { return m_microEdge; }
    bool fullResolutionMotion() const { return m_edge >= 600; }
    void setBudgetMiB(int budgetMiB) { m_cache.setMaxCost(budgetMiB * 1024 * 1024); }
    void setGpuOnly(bool gpuOnly);
    int bytesUsed() const { return m_cache.totalCost(); }
    int budgetBytes() const { return m_cache.maxCost(); }
    int activeJobs() const { return m_active.size(); }
    static Artwork decode(const QByteArray &data, int size = 320, bool includeCpuExtras = true);
    void insert(const QString &key, Artwork artwork);
signals:
    void ready(QString key);
private:
    void pump();
    ApiClient *m_api;
    mutable QCache<QString, Artwork> m_cache;
    mutable QCache<QString, Artwork> m_previewCache;
    QThreadPool m_workers;
    QStringList m_desired;
    QSet<QString> m_active, m_failed, m_failedPreviews, m_missingDisplay;
    int m_microEdge = 64;
    int m_edge = 320;
    int m_maxActive = 2;
    bool m_gpuOnly = false, m_previews = false;
};
} // namespace PiTunes
