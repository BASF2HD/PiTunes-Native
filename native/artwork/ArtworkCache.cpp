#include "ArtworkCache.h"
#include "rendering/HardwareCapabilities.h"
#include <QBuffer>
#include <QFutureWatcher>
#include <QElapsedTimer>
#include <QImageReader>
#include <QLinearGradient>
#include <QPainter>
#include <QPointer>
#include <QRegularExpression>
#include <QSvgRenderer>
#include <QUrlQuery>
#include <QtConcurrent>

namespace PiTunes {
static QByteArray compatibleSvg(const QByteArray &data) {
    // The existing backend's virtual covers use CSS rgba(), which Qt 5 SVG Tiny
    // treats as black. Express the same paint using SVG 1.1 color/opacity attrs.
    const QString source = QString::fromUtf8(data);
    static const QRegularExpression paint(QStringLiteral(
        R"svg((fill|stroke)="rgba\(\s*(\d{1,3})\s*,\s*(\d{1,3})\s*,\s*(\d{1,3})\s*,\s*([0-9.]+)\s*\)")svg"));
    QString converted; converted.reserve(source.size()); int offset = 0;
    auto matches = paint.globalMatch(source);
    while (matches.hasNext()) {
        const auto match = matches.next();
        converted += source.mid(offset, match.capturedStart() - offset);
        const QColor color(qBound(0, match.captured(2).toInt(), 255), qBound(0, match.captured(3).toInt(), 255),
                           qBound(0, match.captured(4).toInt(), 255));
        converted += match.captured(1) + "=\"" + color.name() + "\" " + match.captured(1)
            + "-opacity=\"" + QString::number(qBound(0., match.captured(5).toDouble(), 1.)) + "\"";
        offset = match.capturedEnd();
    }
    converted += source.mid(offset);
    // SVG Tiny lacks pattern fills. For the known generated placeholder only,
    // retain its gradient and omit the optional dotted texture overlay.
    if (source.contains("PiTunes STEREO")) converted.replace("fill=\"url(#p)\"", "fill=\"none\"");
    return converted.toUtf8();
}
ArtworkCache::ArtworkCache(ApiClient *api, int budgetMiB, QObject *parent, int thumbnailPx)
    : QObject(parent), m_api(api), m_cache(qBound(4, budgetMiB, 96) * 1024 * 1024),
      m_previewCache(4 * 1024 * 1024) {
    m_edge = thumbnailPx > 0 ? qBound(64, thumbnailPx, 600) : budgetMiB <= 6 ? 256 : 320;
    m_microEdge = recommendedMicroThumbnailPx(systemCapabilities());
    if (m_microEdge >= 256) m_previewCache.setMaxCost(20 * 1024 * 1024);
    m_workers.setMaxThreadCount(QThread::idealThreadCount() <= 2 ? 1 : 2);
    m_workers.setExpiryTimeout(5000);
}
ArtworkCache::~ArtworkCache() { m_workers.waitForDone(); }
void ArtworkCache::setGpuOnly(bool gpuOnly) {
    m_gpuOnly = gpuOnly;
#ifdef Q_OS_WIN
    if (m_gpuOnly) {
        const int workers = qBound(4, QThread::idealThreadCount(), 6);
        m_maxActive = workers;
        m_workers.setMaxThreadCount(workers);
        return;
    }
#endif
    if (m_gpuOnly && QThread::idealThreadCount() >= 4) {
        const int workers = qBound(2, QThread::idealThreadCount(), 4);
        m_maxActive = workers;
        m_workers.setMaxThreadCount(workers);
        return;
    }
    m_maxActive = 2;
    m_workers.setMaxThreadCount(QThread::idealThreadCount() <= 2 ? 1 : 2);
}
const Artwork *ArtworkCache::find(const QString &key) const { return m_cache.object(key); }
const Artwork *ArtworkCache::findPreview(const QString &key) const { return m_previewCache.object(key); }
int ArtworkCache::prefetchCapacity() const {
    // Four bytes per cover pixel; CPU raster also keeps a half-height reflection
    // and half-res motion copies.
    const int bytesPerPixel = m_gpuOnly ? 4 : 8;
    return qMax(1, m_cache.maxCost() / (m_edge * m_edge * bytesPerPixel));
}
void ArtworkCache::prefetch(const QStringList &keys, bool previews) {
    // A desired window must itself fit in cache, or eviction would continuously
    // refetch offscreen artwork even after navigation stopped.
    m_previews = previews;
    const int previewCapacity = m_previewCache.maxCost() / (m_microEdge * m_microEdge * 8);
    m_desired = keys.mid(0, previews ? qMin(32, previewCapacity) : prefetchCapacity());
    // Negative cache is bounded to the current window, so failures cannot grow with the library.
    const QSet<QString> desired(m_desired.begin(), m_desired.end());
    m_failed.intersect(desired);
    m_failedPreviews.intersect(desired);
    m_missingDisplay.intersect(desired);
    pump();
}
static void insertArtwork(QCache<QString, Artwork> &cache, const QString &key, Artwork artwork) {
    const auto cost = artwork.cover.sizeInBytes() + artwork.reflection.sizeInBytes() +
                      artwork.motionCover.sizeInBytes() + artwork.motionReflection.sizeInBytes();
    if (cost > 0 && cost <= cache.maxCost()) cache.insert(key, new Artwork(std::move(artwork)), int(cost));
}
void ArtworkCache::insert(const QString &key, Artwork artwork) {
    insertArtwork(m_cache, key, std::move(artwork));
}
static Artwork renderArtwork(const QImage &decoded, int edge, bool includeCpuExtras) {
    Artwork result;
    if (decoded.isNull()) return result;
    const auto sized = qMax(decoded.width(), decoded.height()) > edge
        ? decoded.scaled(edge, edge, Qt::KeepAspectRatio, Qt::SmoothTransformation) : decoded;
    result.cover = sized.convertToFormat(decoded.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied
                                                                  : QImage::Format_RGB32);
    if (!includeCpuExtras) return result;
    const auto reflected = result.cover.mirrored(false, true);
    const QRect source(0, 0, result.cover.width(), result.cover.height() / 2);
    result.reflection = QImage(source.size(), QImage::Format_RGB32);
    result.reflection.fill(Qt::black);
    QPainter painter(&result.reflection);
    // Screen the artwork against black here, once per thumbnail, instead of
    // masking and alpha-blending every projected reflection on every frame.
    painter.drawImage(QPoint(0, 0), reflected, source);
    QLinearGradient fade(0, 0, 0, result.reflection.height());
    fade.setColorAt(0, QColor(0, 0, 0, 153));
    fade.setColorAt(.40, QColor(0, 0, 0, 173));
    fade.setColorAt(.66, QColor(0, 0, 0, 193));
    fade.setColorAt(1, Qt::black);
    painter.fillRect(result.reflection.rect(), fade);
    painter.end();
    const int motionEdge = qMax(64, edge / 2);
    result.motionCover = result.cover.width() > motionEdge || result.cover.height() > motionEdge
        ? result.cover.scaled(motionEdge, motionEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation)
        : result.cover;
    result.motionReflection = result.reflection.width() > motionEdge || result.reflection.height() > motionEdge / 2
        ? result.reflection.scaled(motionEdge, qMax(1, motionEdge / 2), Qt::KeepAspectRatio, Qt::SmoothTransformation)
        : result.reflection;
    return result;
}
Artwork ArtworkCache::decode(const QByteArray &data, int size, bool includeCpuExtras) {
    if (data.isEmpty() || data.size() > 4 * 1024 * 1024) return {};
    const int edge = qBound(64, size, 600);
    QImage decoded;
    if (data.trimmed().startsWith('<')) {
        QSvgRenderer svg(compatibleSvg(data));
        if (!svg.isValid()) return {};
        decoded = QImage(edge, edge, QImage::Format_ARGB32_Premultiplied); decoded.fill(Qt::transparent);
        QPainter painter(&decoded); svg.render(&painter);
    } else {
        QBuffer buffer; buffer.setData(data); buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        const auto original = reader.size();
        if (original.isValid()) {
            if (qint64(original.width()) * original.height() > 4096 * 1024) return {};
            if (qMax(original.width(), original.height()) > edge)
                reader.setScaledSize(original.scaled(edge, edge, Qt::KeepAspectRatio));
        }
        reader.setAutoTransform(true); decoded = reader.read();
        if (decoded.isNull() || qint64(decoded.width()) * decoded.height() > 4096 * 1024) return {};
    }
    return renderArtwork(decoded, edge, includeCpuExtras);
}
void ArtworkCache::pump() {
    const int displayCapacity = prefetchCapacity();
    for (int position = 0; position < m_desired.size(); ++position) {
        const auto key = m_desired.at(position);
        if (m_active.size() >= m_maxActive) break;
        if (key.isEmpty() || m_cache.contains(key) || m_active.contains(key)) continue;
        QUrl url(key);
        const bool supportsPreview = url.path() == "/api/art";
        const bool highResolution = supportsPreview && fullResolutionMotion();
        const bool cachedDisplay = highResolution && m_previews && position < displayCapacity
            && !m_missingDisplay.contains(key) && !m_failed.contains(key);
        const bool sharpenDestination = highResolution && position == 0 && m_previewCache.contains(key);
        const bool preview = supportsPreview && m_previews && !cachedDisplay && !sharpenDestination;
        if (preview ? (m_previewCache.contains(key) || m_failedPreviews.contains(key)) : m_failed.contains(key)) continue;
        m_active.insert(key);
        QPointer<ArtworkCache> guard(this);
        const int edge = preview ? m_microEdge : m_edge;
        if (supportsPreview) {
            QUrlQuery query(url);
            query.removeAllQueryItems("size");
            query.addQueryItem("size", QString::number(edge));
            if (cachedDisplay) query.addQueryItem("cached", "1");
            else if (highResolution && !preview) query.addQueryItem("warm", "1");
            url.setQuery(query);
        }
        const auto markFailure = [this, key, cachedDisplay, preview] {
            if (!m_desired.contains(key)) return;
            if (cachedDisplay) m_missingDisplay.insert(key);
            else (preview ? m_failedPreviews : m_failed).insert(key);
        };
        QElapsedTimer request;
        request.start();
        m_api->bytes(url.toString(QUrl::FullyEncoded), [this, guard, key, request, edge, preview, supportsPreview, markFailure](QByteArray bytes, QString error) {
            if (!guard) return;
            if (!error.isEmpty() || bytes.isEmpty()) {
                m_active.remove(key);
                markFailure();
                pump();
                return;
            }
            using Decoded = QPair<Artwork, Artwork>;
            auto *watcher = new QFutureWatcher<Decoded>(this);
            connect(watcher, &QFutureWatcher<Decoded>::finished, this, [this, key, watcher, preview, markFailure] {
                auto [artwork, thumbnail] = watcher->result();
                m_active.remove(key);
                const bool stillDesired = m_desired.contains(key);
                if (artwork.cover.isNull()) {
                    markFailure();
                } else if (preview) {
                    insertArtwork(m_previewCache, key, std::move(artwork));
                } else {
                    // Keep finished decodes warm in LRU even if the user scrolled past.
                    insert(key, std::move(artwork));
                    insertArtwork(m_previewCache, key, std::move(thumbnail));
                }
                if (stillDesired) emit ready(key);
                watcher->deleteLater(); pump();
            });
            const int thumbnailEdge = supportsPreview && !preview ? m_microEdge : 0;
            const bool cpuExtras = !m_gpuOnly;
            const auto transferMs = request.elapsed();
            watcher->setFuture(QtConcurrent::run(&m_workers, [bytes = std::move(bytes), edge, cpuExtras, request, transferMs, thumbnailEdge] {
                QElapsedTimer timer;
                timer.start();
                auto artwork = decode(bytes, edge, cpuExtras);
                artwork.requestedAtMs = request.msecsSinceReference();
                artwork.transferMs = transferMs;
                artwork.decodeMs = timer.elapsed();
                auto thumbnail = thumbnailEdge ? renderArtwork(artwork.cover, thumbnailEdge, cpuExtras) : Artwork{};
                return Decoded{std::move(artwork), std::move(thumbnail)};
            }));
        });
    }
}
} // namespace PiTunes
