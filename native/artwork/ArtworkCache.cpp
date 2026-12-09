#include "ArtworkCache.h"
#include "rendering/HardwareCapabilities.h"
#include <QBuffer>
#include <QDir>
#include <QFile>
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
      m_microCache(16 * 1024 * 1024) {
    m_edge = thumbnailPx > 0 ? qBound(64, thumbnailPx, 600) : budgetMiB <= 6 ? 256 : 320;
    m_microEdge = recommendedMicroThumbnailPx(systemCapabilities());
    if (m_microEdge >= 128) m_microCache.setMaxCost(32 * 1024 * 1024);
    m_workers.setMaxThreadCount(QThread::idealThreadCount() <= 2 ? 1 : 2);
    m_workers.setExpiryTimeout(5000);
#ifdef Q_OS_WIN
    const auto localAppData = qEnvironmentVariable("LOCALAPPDATA");
    if (!localAppData.isEmpty()) {
        m_diskCacheDir = QDir(localAppData).filePath("PiTunes/art-cache");
    }
#endif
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
    m_maxActive = 2;
    m_workers.setMaxThreadCount(QThread::idealThreadCount() <= 2 ? 1 : 2);
}
const Artwork *ArtworkCache::find(const QString &key) const { return m_cache.object(key); }
const QImage *ArtworkCache::findMicro(const QString &key) const {
    if (key.isEmpty()) return nullptr;
    if (const auto *cached = m_microCache.object(key)) return cached;
    if (m_diskCacheDir.isEmpty()) return nullptr;
    const QUrl url(key);
    if (url.path() != "/api/art") return nullptr;
    const auto id = QUrlQuery(url).queryItemValue("album_id");
    if (id.isEmpty()) return nullptr;
    QString path = QDir(m_diskCacheDir).filePath(QString("%1/%2.jpg").arg(m_microEdge).arg(id));
    if (m_microEdge != 64 && !QFile::exists(path)) {
        path = QDir(m_diskCacheDir).filePath("64/" + id + ".jpg");
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return nullptr;
    QImage micro;
    if (!micro.loadFromData(file.read(128 * 1024))) return nullptr;
    micro = micro.convertToFormat(QImage::Format_RGB32);
    const int bytes = int(micro.sizeInBytes());
    if (bytes <= 0 || bytes > m_microCache.maxCost()) return nullptr;
    m_microCache.insert(key, new QImage(micro), bytes);
    return m_microCache.object(key);
}
int ArtworkCache::prefetchCapacity() const {
    // Four bytes per cover pixel; CPU raster also keeps a half-height reflection
    // and half-res motion copies.
    const int bytesPerPixel = m_gpuOnly ? 4 : 8;
    return qMax(1, m_cache.maxCost() / (m_edge * m_edge * bytesPerPixel));
}
void ArtworkCache::prefetch(const QStringList &keys) {
    // A desired window must itself fit in cache, or eviction would continuously
    // refetch offscreen artwork even after navigation stopped.
    m_desired = keys.mid(0, prefetchCapacity());
    // Negative cache is bounded to the current window, so failures cannot grow with the library.
    m_failed.intersect(QSet<QString>(m_desired.begin(), m_desired.end()));
    pump();
}
void ArtworkCache::insert(const QString &key, Artwork artwork) {
    const auto cost = artwork.cover.sizeInBytes() + artwork.reflection.sizeInBytes() +
                      artwork.motionCover.sizeInBytes() + artwork.motionReflection.sizeInBytes();
    if (cost > 0 && cost <= m_cache.maxCost()) m_cache.insert(key, new Artwork(std::move(artwork)), int(cost));
}
Artwork ArtworkCache::decode(const QByteArray &data, int size, bool includeCpuExtras) {
    Artwork result;
    if (data.isEmpty() || data.size() > 4 * 1024 * 1024) return result;
    const int edge = qBound(64, size, 600);
    QImage decoded;
    if (data.trimmed().startsWith('<')) {
        QSvgRenderer svg(compatibleSvg(data));
        if (!svg.isValid()) return result;
        decoded = QImage(edge, edge, QImage::Format_ARGB32_Premultiplied); decoded.fill(Qt::transparent);
        QPainter painter(&decoded); svg.render(&painter);
    } else {
        QBuffer buffer; buffer.setData(data); buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        const auto original = reader.size();
        // Reject corrupt/oversized inputs before plugins allocate a full decoded bitmap.
        if (!original.isValid() || qint64(original.width()) * original.height() > 4096 * 1024) return result;
        reader.setScaledSize(original.scaled(edge, edge, Qt::KeepAspectRatio));
        reader.setAutoTransform(true); decoded = reader.read();
    }
    if (decoded.isNull()) return result;
    result.cover = decoded.scaled(edge, edge, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                           .convertToFormat(decoded.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied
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
void ArtworkCache::pump() {
    for (const auto &key : m_desired) {
        if (m_active.size() >= m_maxActive) break;
        if (key.isEmpty() || m_cache.contains(key) || m_active.contains(key) || m_failed.contains(key)) continue;
        m_active.insert(key);
        QPointer<ArtworkCache> guard(this);
        QUrl url(key);
        if (url.path() == "/api/art") {
            QUrlQuery query(url); query.removeAllQueryItems("size"); query.addQueryItem("size", QString::number(m_edge)); url.setQuery(query);
        }
        QElapsedTimer request;
        request.start();
        m_api->bytes(url.toString(QUrl::FullyEncoded), [this, guard, key, request](QByteArray bytes, QString error) {
            if (!guard) return;
            const bool desired = m_desired.contains(key);
            if (!error.isEmpty() || bytes.isEmpty()) {
                m_active.remove(key);
                if (desired) m_failed.insert(key);
                pump();
                return;
            }
            auto *watcher = new QFutureWatcher<Artwork>(this);
            connect(watcher, &QFutureWatcher<Artwork>::finished, this, [this, key, watcher] {
                auto artwork = watcher->result();
                m_active.remove(key);
                const bool stillDesired = m_desired.contains(key);
                if (artwork.cover.isNull()) {
                    if (stillDesired) m_failed.insert(key);
                } else {
                    // Keep finished decodes warm in LRU even if the user scrolled past.
                    insert(key, std::move(artwork));
                }
                if (stillDesired) emit ready(key);
                watcher->deleteLater(); pump();
            });
            const int edge = m_edge;
            const bool cpuExtras = !m_gpuOnly;
            const auto transferMs = request.elapsed();
            watcher->setFuture(QtConcurrent::run(&m_workers, [bytes = std::move(bytes), edge, cpuExtras, request, transferMs] {
                QElapsedTimer timer;
                timer.start();
                auto artwork = decode(bytes, edge, cpuExtras);
                artwork.requestedAtMs = request.msecsSinceReference();
                artwork.transferMs = transferMs;
                artwork.decodeMs = timer.elapsed();
                return artwork;
            }));
        });
    }
}
} // namespace PiTunes
