#include "CoverFlowWidget.h"
#include "rendering/HardwareCapabilities.h"
#ifdef Q_OS_WIN
#include "rendering/D3dShelf.h"
#include <windows.h>
#else
#include "rendering/GlShelf.h"
#endif
#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLWidget>
#include <QPainter>
#include <QScreen>
#include <QSurfaceFormat>
#include <QTouchEvent>
#include <QWheelEvent>
#include <QWindow>
#include <QVarLengthArray>
#include <memory>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>

namespace PiTunes {
namespace {
// Stay one pixel inside sloped edges so this can occlude an earlier cover
// without changing the overlap or the rasterizer's edge coverage.
QRect opaqueInterior(const QPolygonF &quad) {
    return QRect(QPoint(qCeil(quad[0].x()) + 1, qCeil(qMax(quad[0].y(), quad[1].y())) + 1),
                 QPoint(qFloor(quad[1].x()) - 1, qFloor(qMin(quad[2].y(), quad[3].y())) - 1));
}

// Vertical-axis rotation leaves both side edges vertical. The perspective
// denominator is constant down each destination column, so compute the
// source column and vertical step once. Match the raster motion path's
// nearest sampling without approximating the projected outline.
bool drawRasterMotion(QPainter &painter, const QImage &source, const QPolygonF &quad,
                      const QTransform &projection, const QRect &viewport, QImage &scratch) {
    if (quad[0].x() != quad[3].x() || quad[1].x() != quad[2].x() ||
        (source.format() != QImage::Format_RGB32 && source.format() != QImage::Format_ARGB32_Premultiplied))
        return false;
    const QRect bounds = quad.boundingRect().toAlignedRect().intersected(viewport);
    if (bounds.isEmpty()) return true;
    if (bounds.width() > 1024 || bounds.height() > 1024) return false;
    bool invertible = false;
    const auto inverse = projection.inverted(&invertible);
    if (!invertible) return false;
    if (scratch.width() < bounds.width() || scratch.height() < bounds.height()) {
        scratch = QImage(qMax(scratch.width(), (bounds.width() + 31) & ~31),
                         qMax(scratch.height(), (bounds.height() + 31) & ~31),
                         QImage::Format_ARGB32_Premultiplied);
    }
    if (scratch.isNull()) return false;

    struct Column { int x, start, end, y, step; };
    QVarLengthArray<Column, 512> columns(bounds.width());
    const double width = quad[1].x() - quad[0].x();
    if (width <= 0.) return false;
    constexpr int fixedUnit = 1 << 16;
    for (int x = 0; x < bounds.width(); ++x) {
        const double screenX = bounds.left() + x + .5;
        const double fraction = (screenX - quad[0].x()) / width;
        if (fraction < 0. || fraction >= 1.) {
            columns[x] = {0, 0, 0, 0, 0};
            continue;
        }
        const double top = quad[0].y() + fraction * (quad[1].y() - quad[0].y());
        const double bottom = quad[3].y() + fraction * (quad[2].y() - quad[3].y());
        if (bottom - top < 1.) return false;
        const double step = source.height() * double(fixedUnit) / (bottom - top);
        columns[x] = {qBound(0, int(inverse.map(QPointF(screenX, top)).x()), source.width() - 1),
                      qCeil(top - .5) - bounds.top(), qCeil(bottom - .5) - bounds.top(),
                      qRound((bounds.top() + .5 - top) * step), qRound(step)};
    }

    const auto *input = reinterpret_cast<const QRgb *>(source.constBits());
    const int stride = source.bytesPerLine() / int(sizeof(QRgb));
    const int maxY = (source.height() - 1) * fixedUnit;
    for (int y = 0; y < bounds.height(); ++y) {
        auto *output = reinterpret_cast<QRgb *>(scratch.scanLine(y));
        for (auto &column : columns) {
            const int sample = column.y;
            column.y += column.step;
            *output++ = y >= column.start && y < column.end
                ? input[(qBound(0, sample, maxY) >> 16) * stride + column.x] : 0;
        }
    }
    painter.drawImage(bounds.topLeft(), scratch, QRect(QPoint(), bounds.size()));
    return true;
}

void drawProjected(QPainter &painter, const QImage &image, const QPolygonF &quad,
                   QImage *scratch = nullptr, const QRect &viewport = {}) {
    if (image.isNull()) return;
    if (quad[0].y() == quad[1].y() && quad[3].y() == quad[2].y()) {
        painter.drawImage(QRectF(quad[0], quad[2]), image);
        return;
    }
    const QPolygonF source({QPointF(0, 0), QPointF(image.width(), 0),
        QPointF(image.width(), image.height()), QPointF(0, image.height())});
    QTransform projection;
    if (!QTransform::quadToQuad(source, quad, projection)) return;
    if (scratch && drawRasterMotion(painter, image, quad, projection, viewport, *scratch)) return;
    painter.save();
    painter.setTransform(projection, true);
    painter.drawImage(QPointF(0, 0), image);
    painter.restore();
}

bool isSoftwareGlRenderer(const char *renderer) {
    return isSoftwareGraphicsRenderer(renderer ? QString::fromLatin1(renderer) : QString());
}

bool shouldTryGpuViewport(QJsonObject &probe) {
#ifdef Q_OS_WIN
    return false;
#else
    if (qEnvironmentVariableIsSet("PITUNES_SOFTWARE_RENDER") ||
        QCoreApplication::testAttribute(Qt::AA_UseSoftwareOpenGL)) {
        return false;
    }
    const auto platform = QGuiApplication::platformName().toLower();
    if (platform == "offscreen" || platform == "minimal" || platform == "minimalegl") return false;
    QOffscreenSurface surface;
    surface.create();
    if (!surface.isValid()) return false;
    QOpenGLContext ctx;
    if (!ctx.create() || !ctx.makeCurrent(&surface)) {
        probe["fallback"] = "Could not create a current OpenGL context";
        return false;
    }
    const auto fmt = ctx.format();
    const bool hasFbo = QOpenGLFramebufferObject::hasOpenGLFramebufferObjects();
    using GlGetStringFn = const unsigned char *(*)(unsigned int);
    constexpr unsigned int kGlRenderer = 0x1F01u;
    auto getString = reinterpret_cast<GlGetStringFn>(ctx.getProcAddress("glGetString"));
    const char *renderer = getString ? reinterpret_cast<const char *>(getString(kGlRenderer)) : nullptr;
    const auto *vendor = getString ? getString(0x1F00u) : nullptr;
    const auto *version = getString ? getString(0x1F02u) : nullptr;
    probe["adapter"] = renderer ? QString::fromLatin1(renderer) : QString("Unavailable");
    probe["graphicsVendor"] = vendor ? QString::fromLatin1(reinterpret_cast<const char *>(vendor)) : QString();
    probe["graphicsVersion"] = version ? QString::fromLatin1(reinterpret_cast<const char *>(version)) : QString();
    probe["framebufferObjects"] = hasFbo;
    probe["openGLES"] = ctx.isOpenGLES();
    const bool software = isSoftwareGlRenderer(renderer);
    const bool legacyFixedFunction = isLegacyFixedFunctionGlRenderer(renderer ? QString::fromLatin1(renderer) : QString());
    probe["softwareRenderer"] = software;
    probe["legacyFixedFunctionRenderer"] = legacyFixedFunction;
    const bool ok = fmt.majorVersion() >= 2 && hasFbo && !software;
    probe["initialised"] = ok;
    probe["backend"] = ok ? (ctx.isOpenGLES() ? "Qt OpenGL ES" : "Qt OpenGL") : "QPainter";
    if (!ok) {
        probe["fallback"] = software
            ? "Software OpenGL renderer"
            : "OpenGL 2 / framebuffer objects unavailable";
    }
    ctx.doneCurrent();
    return ok;
#endif
}

#ifdef Q_OS_WIN
class D3dViewport final : public QWidget {
public:
    D3dViewport(QWidget *parent, std::function<void()> paint)
        : QWidget(parent), m_paint(std::move(paint)) {
        setAttribute(Qt::WA_DontCreateNativeAncestors);
        setAttribute(Qt::WA_NativeWindow);
        setAttribute(Qt::WA_PaintOnScreen);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
    }
    QPaintEngine *paintEngine() const override { return nullptr; }
protected:
    void paintEvent(QPaintEvent *) override { m_paint(); }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    bool nativeEvent(const QByteArray &type, void *message, qintptr *result) override {
#else
    bool nativeEvent(const QByteArray &type, void *message, long *result) override {
#endif
        const auto *event = static_cast<MSG *>(message);
        // Keep the Direct3D surface opaque and leave its Win32 paint order
        // intact. Route native input through the underlying Qt controls.
        if (event->message == WM_NCHITTEST) {
            *result = HTTRANSPARENT;
            return true;
        }
        if (event->message == WM_MOUSEWHEEL || event->message == 0x020E /* WM_MOUSEHWHEEL */) {
            if (auto *top = window()) {
                const auto topHwnd = reinterpret_cast<HWND>(top->winId());
                if (topHwnd && topHwnd != event->hwnd) {
                    *result = SendMessageW(topHwnd, event->message, event->wParam, event->lParam);
                    return true;
                }
            }
        }
        return QWidget::nativeEvent(type, message, result);
    }
private:
    std::function<void()> m_paint;
};
#endif

class GlViewport final : public QOpenGLWidget {
public:
    GlViewport(CoverFlowWidget *owner,
               std::function<bool(QOpenGLContext *)> initCb,
               std::function<void()> paintCb,
               std::function<void()> releaseCb,
               std::function<void()> fallbackCb)
        : QOpenGLWidget(owner), m_init(std::move(initCb)), m_paint(std::move(paintCb)),
          m_release(std::move(releaseCb)), m_fallback(std::move(fallbackCb)) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setFocusPolicy(Qt::NoFocus);
        setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
        QSurfaceFormat fmt = QSurfaceFormat::defaultFormat();
        fmt.setDepthBufferSize(16);
        // Sync swaps to display vblank (DRI3 zero-copy page flip on Linux, Metal
        // VSync on macOS) and pace the next frame from frameSwapped().
        fmt.setSwapInterval(1);
        setFormat(fmt);
    }

    ~GlViewport() override {
        if (m_release && context()) {
            makeCurrent();
            m_release();
            doneCurrent();
        }
    }

protected:
    void initializeGL() override {
        auto *ctx = QOpenGLContext::currentContext();
        if (!ctx || (m_init && !m_init(ctx))) {
            QTimer::singleShot(0, this, [cb = m_fallback] { if (cb) cb(); });
        }
    }

    void paintGL() override {
        if (m_paint) m_paint();
    }

private:
    std::function<bool(QOpenGLContext *)> m_init;
    std::function<void()> m_paint;
    std::function<void()> m_release;
    std::function<void()> m_fallback;
};
}

#ifdef Q_OS_WIN
struct CoverFlowWidget::Direct3dState {
    D3dShelf renderer;
    QSize pixels;
    D3dShelf::Counters counters;
    QCache<QString, QImage> placeholders{8 * 1024 * 1024};
    QImage caption, controls;
    bool controlsDirty = true, capturing = false;
    QStringList text;
    QRect captionArea;
    std::array<int, 3> fonts{};
    qreal dpr = 0;
    bool retryEx = true;
    bool failed = false;
};
#else
struct CoverFlowWidget::OpenGlState {
    GlShelf renderer;
    GlShelf::Counters counters;
    QCache<QString, QImage> placeholders{8 * 1024 * 1024};
    QImage caption;
    QStringList text;
    QRect captionArea;
    std::array<int, 3> fonts{};
    qreal dpr = 0;
    QImage emptyOverlay;
    QString emptyText;
    QSize emptySize;
    qreal emptyDpr = 0;
    bool failed = false;
};
#endif

CoverFlowWidget::~CoverFlowWidget() = default;

QJsonObject CoverFlowWidget::renderingCapabilities() const {
    QJsonObject report = m_graphicsProbe;
#ifdef Q_OS_WIN
    if (m_direct3d) report = m_direct3d->renderer.capabilities;
#else
    if (m_openGl && !m_openGl->renderer.capabilities.isEmpty()) report = m_openGl->renderer.capabilities;
#endif
    report["stageLogicalWidth"] = width();
    report["stageLogicalHeight"] = height();
    report["stageDevicePixelRatio"] = devicePixelRatioF();
    report["displayArtworkPx"] = m_artwork->displayArtworkPx();
    report["previewArtworkPx"] = m_artwork->previewArtworkPx();
    report["fullResolutionMotion"] = m_artwork->fullResolutionMotion();
    report["description"] = renderingDescription();
    return report;
}

QString CoverFlowWidget::renderingDescription() const {
#ifdef Q_OS_WIN
    if (m_direct3d) {
        const auto &gpu = *m_direct3d;
        return QString("%1\n%2\nTextures %3 MiB · draws %4 · GPU utilisation unavailable%5")
            .arg(gpu.failed ? QString("QPainter") : gpu.renderer.backend, gpu.renderer.adapter)
            .arg(gpu.counters.textureBytes / 1048576., 0, 'f', 1).arg(gpu.counters.draws)
            .arg(gpu.renderer.failure.isEmpty() ? QString() : "\nFallback " + gpu.renderer.failure);
    }
#else
    if (m_openGl && m_glViewport && !m_openGl->failed) {
        const auto &gpu = *m_openGl;
        const QString backendLabel = gpu.renderer.backend.isEmpty()
            ? m_graphicsProbe.value("backend").toString("OpenGL GPU")
            : gpu.renderer.backend;
        const QString adapterLabel = gpu.renderer.adapter.isEmpty()
            ? m_graphicsProbe.value("adapter").toString()
            : gpu.renderer.adapter;
        return QString("%1\n%2\nTextures %3 MiB · draws %4%5")
            .arg(backendLabel, adapterLabel)
            .arg(gpu.counters.textureBytes / 1048576., 0, 'f', 1).arg(gpu.counters.draws)
            .arg(gpu.renderer.failure.isEmpty() ? QString() : "\nFallback " + gpu.renderer.failure);
    }
#endif
    return QString("%1\n%2%3").arg(m_glViewport ? QString("Qt OpenGL viewport") : QString("QPainter"),
        m_graphicsProbe.value("adapter").toString(),
        m_graphicsProbe.value("fallback").toString().isEmpty() ? QString() :
            "\nFallback " + m_graphicsProbe.value("fallback").toString());
}

CoverFlowWidget::CoverFlowWidget(LibraryModel *model, ArtworkCache *artwork, QWidget *parent)
    : QWidget(parent), m_model(model), m_artwork(artwork), m_sides(artwork->budgetBytes() * 2 / 3) {
    m_startupClock.start();
    setFocusPolicy(Qt::StrongFocus); setAttribute(Qt::WA_AcceptTouchEvents);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(240, 150); setAccessibleName("Album CoverFlow");
    m_graphicsProbe = systemCapabilities();
#ifndef Q_OS_WIN
    if (shouldTryGpuViewport(m_graphicsProbe)) {
        m_openGl = std::make_unique<OpenGlState>();
        m_artwork->setGpuOnly(true);
        m_glViewport = new GlViewport(
            this,
            [this](QOpenGLContext *ctx) {
                return m_openGl && m_openGl->renderer.initialize(ctx, m_graphicsProbe);
            },
            [this] { paintOpenGl(); },
            [this] { if (m_openGl) m_openGl->renderer.release(); },
            [this] { disableGpuViewport(); });
        connect(m_glViewport, &QOpenGLWidget::frameSwapped, this, [this] { scheduleNextFrame(); });
        m_glViewport->setGeometry(rect());
        m_glViewport->lower();
    }
#endif
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == "windows" && !qEnvironmentVariableIsSet("PITUNES_SOFTWARE_RENDER")) {
        m_direct3d = std::make_unique<Direct3dState>();
        m_artwork->setGpuOnly(true);
        qApp->installEventFilter(this);
        m_d3dViewport = new D3dViewport(this, [this] { paintDirect3d(); });
        m_d3dViewport->setGeometry(rect());
        m_d3dViewport->lower();
    }
#endif
    updateCaptionLayout();
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setSingleShot(true);
    setAnimationMode(AnimationMode::Full);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        const bool stillMoving = isVisible() && stepMotion();
        if (qRound(m_visualPosition) != m_captionRow) {
            updateCaption();
            prefetch();
        }
        if (!stillMoving) {
            settle();
            emit navigationSettled();
        } else {
            m_frameClock.start();
            m_framePending = true;
        }
        repaintMotion();
    });
    m_wheelIdle.setSingleShot(true);
    m_wheelIdle.setInterval(200);
    connect(&m_wheelIdle, &QTimer::timeout, this, [this] {
        if (m_wheelPrecisionAngle && !m_wheelMovedInGesture && std::abs(m_wheelRemainder) >= 0.30) {
            select(m_target + (m_wheelRemainder > 0. ? 1 : -1));
        }
        m_wheelRemainder = 0.;
        m_wheelAxis = 0;
        m_wheelMovedInGesture = false;
        m_wheelPrecisionAngle = false;
    });
    connect(model, &QAbstractItemModel::modelReset, this, [this] {
        m_wheelIdle.stop();
        m_target = 0;
        m_settledIndex = 0;
        m_wheelRemainder = 0.;
        m_wheelAxis = 0;
        m_wheelMovedInGesture = false;
        m_wheelPrecisionAngle = false;
        settle();
        requestRepaint();
    });
    connect(model, &QAbstractItemModel::rowsInserted, this, [this] {
        if (m_startup.libraryMs < 0) m_startup.libraryMs = m_startupClock.elapsed();
        updateCaption();
        prefetch();
        requestRepaint();
    });
    connect(model, &LibraryModel::pageResponseReceived, this, [this] {
        if (m_startup.firstResponseMs < 0) m_startup.firstResponseMs = m_startupClock.elapsed();
    });
    connect(model, &LibraryModel::pageLoaded, this, [this] { requestRepaint(); });
    connect(model, &LibraryModel::error, this, [this](const QString &) { requestRepaint(); });
    connect(artwork, &ArtworkCache::ready, this, [this](const QString &) {
        if (animating()) return;
        requestRepaint();
        emit artworkBackdropChanged();
    });
}
int CoverFlowWidget::visibleCoverCount() const {
    const auto [first, last] = visibleRows(m_visualPosition);
    const int stackSlots = sideSlots();
    int count = 0;
    for (int row = first; row <= last; ++row) {
        if (coverEdgeFade(poseAt(row).x, stackSlots) > 0.001) ++count;
    }
    return count;
}
double CoverFlowWidget::coverSize() const {
    const double fraction = m_transportInset > 0 ? .77 : .65;
    return qMax(1., qMin(width() * .46, qMin(height() * fraction,
                  height() - coverTop() - m_transportInset - m_captionHeight)));
}
QRect CoverFlowWidget::centreCoverRect() const {
    const double size = coverSize();
    return QRectF((width() - size) / 2., coverTop(), size, size).toAlignedRect();
}
QRect CoverFlowWidget::captionRect() const {
    const int desired = qMax(int(coverSize() * 1.05), m_captionPixels[0] * 12);
    const int textWidth = qMin(width() - 72, qBound(256, desired, 600));
    const int y = qMax(qRound(coverTop() + coverSize()), m_captionClearance) + 8;
    return {(width() - textWidth) / 2, y, textWidth, qMax(0, height() - m_transportInset - y)};
}
void CoverFlowWidget::setTransportInset(int pixels) {
    m_transportInset = pixels;
    updateCaptionLayout();
    prefetch();
    requestRepaint();
}
void CoverFlowWidget::setCaptionFontSizes(CaptionFontSizes sizes) {
    const auto limit = [](int pixels) { return qBound(CaptionFontSizes::minimum, pixels, CaptionFontSizes::maximum); };
    m_captionFontSizes = {limit(sizes.title), limit(sizes.artist), limit(sizes.album), sizes.autoScale};
    updateCaptionLayout();
    prefetch();
    requestRepaint();
    emit captionLayoutChanged();
    emit artworkBackdropChanged();
}
void CoverFlowWidget::updateCaptionLayout() {
    const bool fullscreen = window() && window()->isFullScreen();
    const auto active = m_captionFontSizes.autoScale
        ? CaptionFontSizes::autoForViewport(width(), height(), fullscreen)
        : m_captionFontSizes;
    m_captionPixels = {active.title, active.artist, active.album};
    const auto lineHeight = [this](int pixels, bool title) {
        QFont type = font();
        type.setWeight(title ? QFont::DemiBold : QFont::Normal);
        type.setPixelSize(pixels);
        return QFontMetrics(type).height() + 1;
    };
    const auto totalHeight = [&] {
        return lineHeight(m_captionPixels[0], true) + lineHeight(m_captionPixels[1], false)
            + lineHeight(m_captionPixels[2], false);
    };
    const int budget = qMax(35, (height() - m_transportInset) * (fullscreen && m_captionFontSizes.autoScale ? 34 : 30) / 100);
    const int requestedHeight = totalHeight();
    if (requestedHeight > budget) {
        for (auto &pixels : m_captionPixels) pixels = qMax(8, pixels * budget / requestedHeight);
    }
    m_captionHeight = qMax(55, totalHeight() + 12);
}
QPair<int, int> CoverFlowWidget::visibleRows(double position) const {
    // Cull once a cover's inner edge leaves the viewport. Fractional positions
    // let edge covers slide out naturally during navigation.
    const double halfViewport = width() / (2. * coverSize());
    const double screenReach = coverReach(halfViewport);
    const int cacheReach = (m_artwork->prefetchCapacity() - 1) / 2;
    const double reach = qMin(screenReach, double(cacheReach));
    return {qMax(0, int(std::ceil(position - reach))),
            qMin(m_model->rowCount() - 1, int(std::floor(position + reach)))};
}
int CoverFlowWidget::sideSlots() const {
    // Fill the viewport with the uniform side stack, bounded by the artwork
    // cache so every visible cover can stay resident. Never fewer than the
    // reference stack, whose slot geometry is unchanged.
    const double halfViewport = width() / (2. * coverSize());
    const int cacheReach = (m_artwork->prefetchCapacity() - 1) / 2;
    return qMax(coverSideSlots, qMin(coverVisibleSideSlots(halfViewport), cacheReach));
}
int CoverFlowWidget::activeWindowRadius() const {
    const double halfViewport = width() / (2. * coverSize());
    const int screenReach = int(std::ceil(coverReach(halfViewport)));
    const int cacheReach = (m_artwork->prefetchCapacity() - 1) / 2;
    return qMax(qMax(coverActiveWindowRadius, sideSlots() + coverFadeSlots),
                qMin(screenReach + coverFadeSlots, cacheReach));
}
void CoverFlowWidget::select(int index, bool animate) {
    index = qBound(0, index, qMax(0, m_model->rowCount() - 1));
    const bool moving = animate && !reducedMotion() && isVisible();
    if (index == m_target && (moving || !animating())) return;
    const bool changed = m_target != index;
    const int prevTarget = m_target;
    if (moving) {
        // Exact Apple iTunes 10.7 unbounded fast-scroll streaming (Coverflow-research
        // 7c370d7): keep m_settledIndex anchored until settled, preserve live poses of
        // active covers, and rebase off-screen spawn anchors from round(m_visualPosition)
        // on >64-album jumps or mid-flight direction reversals.
        const int radius = activeWindowRadius();
        const int stackSlots = sideSlots();
        const int count = m_model->rowCount();
        constexpr int maxStreamSpan = 64;
        const int currentDir = index > prevTarget ? 1 : (index < prevTarget ? -1 : 0);
        const int prevDir = prevTarget > m_settledIndex ? 1 : (prevTarget < m_settledIndex ? -1 : 0);
        const bool reversed = m_moving && currentDir != 0 && prevDir != 0 && currentDir != prevDir;
        const bool largeJump = std::abs(index - m_settledIndex) > maxStreamSpan;
        if (reversed || largeJump) {
            m_settledIndex = qBound(0, qRound(m_visualPosition), qMax(0, count - 1));
        }
        const auto spawnPose = [&](int row) {
            const int relSettled = qBound(-(maxStreamSpan + radius), row - m_settledIndex, maxStreamSpan + radius);
            return coverPose(relSettled, stackSlots);
        };
        if (!m_moving) {
            const int prevLo = qMax(0, prevTarget - radius);
            const int prevHi = qMin(count - 1, prevTarget + radius);
            for (int row = prevLo; row <= prevHi; ++row) {
                if (!m_poses.contains(row)) m_poses.insert(row, spawnPose(row));
            }
        }
        if (std::abs(index - prevTarget) <= maxStreamSpan) {
            const int spanLo = qMax(0, qMin(prevTarget, index) - radius);
            const int spanHi = qMin(count - 1, qMax(prevTarget, index) + radius);
            for (int row = spanLo; row <= spanHi; ++row) {
                if (!m_poses.contains(row)) m_poses.insert(row, spawnPose(row));
            }
        } else {
            const int lo = qMax(0, index - radius);
            const int hi = qMin(count - 1, index + radius);
            for (int row = lo; row <= hi; ++row) {
                if (!m_poses.contains(row)) m_poses.insert(row, spawnPose(row));
            }
        }
        m_target = index;
        if (!animating()) {
            m_displayFps = screenMaxFps();
            m_moving = true;
            m_firstAnimFrame = true;
            m_dtSmooth = coverAnimDtInitialSec;
            m_clock.restart();
            m_timer.start(0);
            if (m_sampleFrames) m_activeFrameWindow.start();
        }
    } else {
        m_target = index;
        settle();
        requestRepaint();
    }
    if (changed) {
        prefetch();
        emit selectionChanged(index);
    }
}
CoverPose CoverFlowWidget::poseAt(int row) const {
    if (m_moving) {
        const auto found = m_poses.constFind(row);
        if (found != m_poses.cend()) return found.value();
    }
    return coverPose(row - m_target, sideSlots());
}
bool CoverFlowWidget::stepMotion() {
    const double dtRaw = m_clock.nsecsElapsed() / 1.e9;
    m_clock.restart();
    m_dtSmooth = smoothCoverDelta(m_dtSmooth, dtRaw, m_firstAnimFrame);
    m_firstAnimFrame = false;

    const double pixels = coverSize();
    const int radius = activeWindowRadius();
    const int stackSlots = sideSlots();
    bool stillMoving = false;

    for (auto it = m_poses.begin(); it != m_poses.end();) {
        const int row = it.key();
        const int rel = row - m_target;
        const CoverPose target = coverPose(rel, stackSlots);
        const bool moved = stepCoverPose(it.value(), target, m_dtSmooth, pixels);
        const bool offWindow = std::abs(rel) > radius;
        const bool offScreenSameSide = offWindow &&
            coverEdgeFade(it.value().x, stackSlots) <= 0.001 &&
            coverEdgeFade(target.x, stackSlots) <= 0.001 &&
            it.value().x * target.x >= 0.;
        if (offScreenSameSide || (!moved && offWindow)) {
            it = m_poses.erase(it);
        } else {
            if (moved) stillMoving = true;
            ++it;
        }
    }

    const double tScaled = m_dtSmooth * coverAnimRateHz;
    const double decayVisual = std::pow(
        std::abs(m_visualPosition - m_target) <= 0.03 ? coverAnimDecayNear : coverAnimDecayFar,
        tScaled);
    m_visualPosition = m_visualPosition * decayVisual + m_target * (1.0 - decayVisual);
    if (!stillMoving) m_visualPosition = m_target;
    return stillMoving;
}
void CoverFlowWidget::settle() {
    if (m_activeFrameWindow.isValid()) {
        m_frames.activeNs += m_activeFrameWindow.nsecsElapsed();
        m_activeFrameWindow.invalidate();
    }
    m_timer.stop();
    m_moving = m_framePending = false;
    m_firstAnimFrame = true;
    m_dtSmooth = coverAnimDtInitialSec;
    m_poses.clear();
    m_settledIndex = m_target;
    m_visualPosition = m_target;
    updateCaption();
    prefetch();
    emit artworkBackdropChanged();
}
void CoverFlowWidget::setReducedMotion(bool reduced) {
    setAnimationMode(reduced ? AnimationMode::Off : AnimationMode::Full);
}
void CoverFlowWidget::setAnimationMode(AnimationMode mode) {
    m_animationMode = mode;
    setFrameRate(m_frameRate);
    if (reducedMotion() && animating()) {
        settle();
        requestRepaint();
        emit navigationSettled();
    } else {
        prefetch();
        requestRepaint();
        emit artworkBackdropChanged();
    }
}
void CoverFlowWidget::setFrameRate(int framesPerSecond) {
    if (framesPerSecond == 0 || framesPerSecond == 15 || framesPerSecond == 20 ||
        framesPerSecond == 30 || framesPerSecond == 60) {
        m_frameRate = framesPerSecond;
    } else {
        m_frameRate = 0;
    }
    m_displayFps = screenMaxFps();
}

int CoverFlowWidget::screenMaxFps() const {
    const auto *win = window();
    const auto *scr = (win && win->windowHandle()) ? win->windowHandle()->screen() : QGuiApplication::primaryScreen();
    const double hz = scr ? scr->refreshRate() : 60.0;
    return hz > 1.0 ? qBound(30, qRound(hz), 120) : 60;
}

void CoverFlowWidget::scheduleNextFrame() {
    if (!m_framePending) return;
    m_framePending = false;
    const int fps = m_frameRate ? m_frameRate : m_displayFps;
    const qint64 remaining = 1'000'000'000 / fps - m_frameClock.nsecsElapsed();
    if (m_glViewport && !m_frameRate && remaining <= 4'000'000) {
        // Avoid Linux timer slack pushing a VSynced frame past the next vblank.
        m_timer.start(0);
        return;
    }
    m_timer.start(remaining > 0 ? int((remaining + 500'000) / 1'000'000) : 0);
}

void CoverFlowWidget::requestRepaint() {
#ifdef Q_OS_WIN
    if (m_d3dViewport) { m_d3dViewport->update(); return; }
#endif
    if (m_glViewport && m_glViewport->isVisible()) m_glViewport->update();
    else update();
}

void CoverFlowWidget::disableGpuViewport() {
    if (!m_glViewport) return;
#ifndef Q_OS_WIN
    if (m_openGl) m_openGl->failed = true;
    m_artwork->setGpuOnly(false);
#endif
    m_glViewport->hide();
    m_glViewport->deleteLater();
    m_glViewport = nullptr;
    update();
}

void CoverFlowWidget::setFrameSampling(bool enabled) {
    m_sampleFrames = enabled;
    m_frames = {};
    m_activeFrameWindow.invalidate();
    if (enabled && animating()) m_activeFrameWindow.start();
}
FrameSample CoverFlowWidget::takeFrameSample() {
    if (m_activeFrameWindow.isValid()) {
        m_frames.activeNs += m_activeFrameWindow.nsecsElapsed();
        m_activeFrameWindow.restart();
    }
    const auto sample = m_frames;
    m_frames = {};
    return sample;
}
void CoverFlowWidget::setPlayback(const PlayerState &state) {
    const bool active = (state.state == "play" || state.state == "pause") && !state.track.file.isEmpty();
    QStringList caption;
    if (active) {
        const auto &track = state.track;
        if (state.source == "radio") {
            const QString title = track.title.isEmpty() ? QString("Internet radio") : track.title;
            const QString artist = track.artist.isEmpty() ? QString("Internet radio") : track.artist;
            QString detail = track.album;
            if (detail.isEmpty() || detail == artist) {
                QStringList parts;
                if (!track.codec.isEmpty() && track.codec.compare("unknown", Qt::CaseInsensitive) != 0) parts << track.codec;
                if (track.bitRate > 0) parts << QString("%1 kbps").arg(qRound(track.bitRate));
                detail = parts.join(" · ");
            }
            caption << title << artist;
            if (!detail.isEmpty() && detail != artist) caption << detail;
        } else {
            caption << (track.title.isEmpty() ? QString("Unknown song") : track.title)
                    << (track.artist.isEmpty() ? QString("Unknown artist") : track.artist)
                    << (track.album.isEmpty() ? QString("Unknown album") : albumWithYear(track.album, track.year));
        }
    }
    if (caption == m_playingCaption && state.track.albumId == m_captionPlayback.track.albumId &&
        state.track.file == m_captionPlayback.track.file && state.source == m_captionPlayback.source) return;
    m_playingCaption = caption;
    m_captionPlayback = state;
    updateCaption();
    requestRepaint();
}
void CoverFlowWidget::updateCaption() {
    const int previousRow = m_captionRow;
    const bool previousPlayback = m_captionShowsPlayback;
    m_captionRow = qRound(m_visualPosition);
    const auto *album = m_model->album(m_captionRow);
    const auto *entry = m_model->entry(m_captionRow);
    m_captionShowsPlayback = !m_playingCaption.isEmpty() && (!entry || entry->matchesPlayback(m_captionPlayback));
    QStringList caption;
    if (m_captionShowsPlayback) caption = m_playingCaption;
    else if (album) {
        auto title = albumWithYear(album->title, album->year);
        QString subtitle = album->artist;
        const int separator = title.lastIndexOf(" | ");
        if (separator >= 0 && title.mid(separator + 3).toInt() > 0) {
            if (!subtitle.isEmpty()) subtitle += " | ";
            subtitle += title.mid(separator + 3);
            title.truncate(separator);
        }
        caption << title;
        if (!subtitle.isEmpty()) caption << subtitle;
        if (entry && entry->kind == CoverEntry::TrackCover && !entry->track.album.isEmpty())
            caption << albumWithYear(entry->track.album, entry->track.year);
    }
    const bool textChanged = caption != m_caption;
    if (textChanged) {
        m_caption = caption;
        setAccessibleDescription(caption.join('\n'));
    }
    if (textChanged || previousRow != m_captionRow || previousPlayback != m_captionShowsPlayback) emit captionChanged();
}
void CoverFlowWidget::setCaptionClearance(int lowerEdge) {
    if (lowerEdge == m_captionClearance) return;
    m_captionClearance = lowerEdge;
    requestRepaint();
}
void CoverFlowWidget::prefetch() {
    QStringList keys;
    QSet<QString> seen;
    const auto append = [&](int row) {
        const auto *album = m_model->album(row);
        if (album && !album->artUrl.isEmpty() && !seen.contains(album->artUrl)) {
            seen.insert(album->artUrl);
            keys.append(album->artUrl);
        }
    };
    const int center = qRound(m_visualPosition);
    const auto [first, last] = visibleRows(center);
    const int reach = qMax(center - first, last - center);
    if (animating()) {
        const int direction = m_target >= center ? 1 : -1;
        append(m_target);
        append(center);
        for (int step = 1; step <= qMax(reach, coverSideSlots); ++step) {
            append(m_target + direction * step);
            append(center + direction * step);
            append(m_target - direction * step);
            append(center - direction * step);
        }
    } else {
        append(center);
        for (int step = 1; step <= reach; ++step) {
            append(center + step);
            append(center - step);
        }
    }
    // Always request display-quality artwork throughout scrolling and when stationary.
    m_artwork->prefetch(keys, false);
}
void CoverFlowWidget::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    updateCaptionLayout();
    if (m_glViewport) m_glViewport->setGeometry(rect());
#ifdef Q_OS_WIN
    if (m_d3dViewport) m_d3dViewport->setGeometry(rect());
#endif
    prefetch();
    requestRepaint();
    emit captionLayoutChanged();
}
void CoverFlowWidget::paintEvent(QPaintEvent *) {
#ifdef Q_OS_WIN
    if (m_d3dViewport) {
        if (!m_direct3d->capturing) {
            m_direct3d->controlsDirty = true;
            m_d3dViewport->update();
        }
        return;
    }
#endif
    if (m_glViewport && m_glViewport->isVisible()) return;
    QPainter painter(this);
    paintScene(painter);
}
void CoverFlowWidget::paintScene(QPainter &painter) {
    ++m_paints;
    QElapsedTimer drawTime;
    if (m_sampleFrames && m_framePending) drawTime.start();
    painter.fillRect(rect(), Qt::black);
    const bool smooth = !animating() || m_glViewport != nullptr;
    painter.setRenderHint(QPainter::Antialiasing, smooth);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
    if (m_model->rowCount() == 0) {
        m_hits.clear();
        painter.setPen(QColor("#a8a8b4"));
        painter.drawText(rect(), Qt::AlignCenter, m_model->loading() ? "Loading library…" : "No albums · choose a source in Settings");
        scheduleNextFrame();
        return;
    }
    const double size = coverSize();
    const double top = coverTop();
    paintCovers(painter, size, top, &m_hits, drawTime.isValid() ? &m_frames : nullptr);
    if (m_startup.firstPaintMs < 0) {
        const int centre = qRound(m_visualPosition);
        const auto *album = m_model->album(centre);
        const auto *art = album ? m_artwork->find(album->artUrl) : nullptr;
        if (art && !art->cover.isNull() &&
            std::any_of(m_hits.cbegin(), m_hits.cend(), [centre](const auto &hit) { return hit.first == centre; })) {
            m_startup.firstPaintMs = m_startupClock.elapsed();
            if (art->requestedAtMs >= m_startupClock.msecsSinceReference())
                m_startup.artworkRequestMs = art->requestedAtMs - m_startupClock.msecsSinceReference();
            m_startup.transferMs = art->transferMs;
            m_startup.decodeMs = art->decodeMs;
            QTimer::singleShot(0, this, &CoverFlowWidget::firstCoverPainted);
        }
    }
    paintCaption(painter);
    painter.end();
    if (drawTime.isValid()) {
        const auto ns = drawTime.nsecsElapsed();
        ++m_frames.count;
        m_frames.totalNs += ns;
        m_frames.peakNs = qMax(m_frames.peakNs, ns);
    }
    scheduleNextFrame();
}
void CoverFlowWidget::paintCaption(QPainter &painter) {
    const auto &caption = m_caption;
    const auto textArea = captionRect();
    painter.setClipRect(textArea);
    const int textWidth = textArea.width();
    QFont font = painter.font();
#ifdef Q_OS_WIN
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(QFont::PreferAntialias);
#endif
    int lineTop = textArea.y();
    for (int i = 0; i < caption.size(); ++i) {
        font.setPixelSize(m_captionPixels[i]);
        font.setWeight(i == 0 ? QFont::DemiBold : QFont::Normal);
        painter.setFont(font);
        const auto metrics = painter.fontMetrics();
        const int lineHeight = metrics.height() + 1;
        const QRect line(textArea.x(), lineTop, textWidth, lineHeight);
        const auto text = metrics.elidedText(caption[i], i == 0 && m_captionShowsPlayback ? Qt::ElideRight : Qt::ElideMiddle, textWidth);
        painter.setPen(Qt::black);
        painter.drawText(line.translated(0, 1), Qt::AlignCenter, text);
        painter.setPen(i == 0 ? Qt::white : QColor("#c2c2cf"));
        painter.drawText(line, Qt::AlignCenter, text);
        lineTop += lineHeight;
    }
}

#ifndef Q_OS_WIN
void CoverFlowWidget::paintOpenGl() {
    if (!m_glViewport || !m_openGl || m_openGl->failed) return;
    auto &gpu = *m_openGl;
    if (!gpu.renderer.ready()) {
        QTimer::singleShot(0, this, [this] { disableGpuViewport(); });
        return;
    }
    ++m_paints;
    QElapsedTimer drawTime;
    if (m_sampleFrames && m_framePending) drawTime.start();

    const qreal dpr = devicePixelRatioF();
    const QSize pixels(qMax(1, qRound(width() * dpr)), qMax(1, qRound(height() * dpr)));
    QVector<GlShelf::Card> cards;
    QVector<QImage> images;

    if (m_model->rowCount() == 0) {
        m_hits.clear();
        const QString msg = m_model->loading()
            ? QString("Loading library…")
            : QString("No albums · choose a source in Settings");
        if (gpu.emptyText != msg || gpu.emptySize != size() || gpu.emptyDpr != dpr) {
            gpu.emptyText = msg;
            gpu.emptySize = size();
            gpu.emptyDpr = dpr;
            gpu.emptyOverlay = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
            gpu.emptyOverlay.setDevicePixelRatio(dpr);
            gpu.emptyOverlay.fill(Qt::transparent);
            QPainter p(&gpu.emptyOverlay);
            p.setRenderHint(QPainter::TextAntialiasing);
            p.setPen(QColor("#a8a8b4"));
            p.drawText(rect(), Qt::AlignCenter, msg);
        }
        if (!gpu.emptyOverlay.isNull()) {
            const QRectF target(0, 0, pixels.width(), pixels.height());
            QPolygonF quad(QVector<QPointF>{target.topLeft(), target.topRight(), target.bottomRight(), target.bottomLeft()});
            cards.append({int(images.size()), quad, {}, true});
            images.append(gpu.emptyOverlay);
        }
        if (!gpu.renderer.draw(pixels, cards, images, gpu.counters)) {
            QTimer::singleShot(0, this, [this] { disableGpuViewport(); });
            return;
        }
        return;
    }

    QSet<int> rows;
    const auto range = visibleRows(m_visualPosition);
    for (int row = range.first; row <= range.second; ++row) rows.insert(row);
    for (auto it = m_poses.cbegin(); it != m_poses.cend(); ++it) rows.insert(it.key());
    struct OrderedRow {
        int row;
        CoverPose pose;
        double edgeFade;
    };
    QVector<OrderedRow> ordered;
    ordered.reserve(rows.size());
    const int stackSlots = sideSlots();
    for (int row : rows) {
        const auto pose = poseAt(row);
        const double edgeFade = coverEdgeFade(pose.x, stackSlots);
        if (edgeFade <= 0.001) continue;
        ordered.append({row, pose, edgeFade});
    }
    const bool hasDepth = gpu.renderer.capabilities.value("depthBuffer").toBool();
    const double centerDepth = poseAt(m_target).depth;
    std::sort(ordered.begin(), ordered.end(), [this, hasDepth, centerDepth](const OrderedRow &a, const OrderedRow &b) {
        return hasDepth
            ? coverDrawsOutsideIn(a.row, a.pose, b.row, b.pose)
            : coverDrawsBehind(a.row, a.pose, b.row, b.pose, m_target, centerDepth);
    });

    m_hits.clear();
    QTransform scale;
    scale.scale(dpr, dpr);
    for (const auto &entry : ordered) {
        const int row = entry.row;
        const auto *album = m_model->album(row);
        if (!album) continue;
        auto quads = projectCover(entry.pose, coverSize(), {width() * 0.5, coverTop()});
        if (!quads.face.boundingRect().intersects(QRectF(rect())) &&
            !quads.reflection.boundingRect().intersects(QRectF(rect()))) continue;
        m_hits.append({row, quads.face});

        const auto *art = m_artwork->find(album->artUrl);
        QImage image;
        if (art && !art->cover.isNull()) image = art->cover;
        else if (const auto *preview = m_artwork->findPreview(album->artUrl)) image = preview->cover;
        else {
            const auto key = album->artUrl + album->title;
            if (const auto *cached = gpu.placeholders.object(key)) image = *cached;
            else {
                QImage placeholder(320, 320, QImage::Format_RGB32);
                placeholder.fill(QColor::fromHsv((row * 37 + 210) % 360, 65, 42));
                QPainter text(&placeholder);
                text.setPen(Qt::white);
                text.drawText(placeholder.rect().adjusted(8, 8, -8, -8),
                              Qt::AlignCenter | Qt::TextWordWrap, album->title);
                text.end();
                image = placeholder;
                gpu.placeholders.insert(key, new QImage(placeholder), int(placeholder.sizeInBytes()));
            }
        }
        if (art && m_startup.firstPaintMs < 0 && row == qRound(m_visualPosition)) {
            m_startup.firstPaintMs = m_startupClock.elapsed();
            if (art->requestedAtMs >= m_startupClock.msecsSinceReference())
                m_startup.artworkRequestMs = art->requestedAtMs - m_startupClock.msecsSinceReference();
            m_startup.transferMs = art->transferMs;
            m_startup.decodeMs = art->decodeMs;
            QTimer::singleShot(0, this, &CoverFlowWidget::firstCoverPainted);
        }
        const bool depthTest = coverDepthMode(entry.pose.x) == CoverDepthMode::Less;
        cards.append({int(images.size()), scale.map(quads.face), scale.map(quads.reflection), false,
                      float(entry.edgeFade), depthTest, float(quads.leftNdcZ), float(quads.rightNdcZ)});
        images.append(image);
    }

    const auto area = captionRect();
    if (!area.isEmpty() && !m_caption.isEmpty()) {
        if (gpu.text != m_caption || gpu.fonts != m_captionPixels || gpu.captionArea != area || gpu.dpr != dpr) {
            gpu.text = m_caption;
            gpu.fonts = m_captionPixels;
            gpu.captionArea = area;
            gpu.dpr = dpr;
            gpu.caption = QImage(qMax(1, qRound(area.width() * dpr)),
                                 qMax(1, qRound(area.height() * dpr)),
                                 QImage::Format_ARGB32_Premultiplied);
            gpu.caption.setDevicePixelRatio(dpr);
            gpu.caption.fill(Qt::transparent);
            QPainter caption(&gpu.caption);
            caption.setRenderHint(QPainter::TextAntialiasing);
            caption.translate(-area.topLeft());
            paintCaption(caption);
        }
        if (!gpu.caption.isNull()) {
            const QRectF target(area.x() * dpr, area.y() * dpr, area.width() * dpr, area.height() * dpr);
            QPolygonF quad(QVector<QPointF>{target.topLeft(), target.topRight(), target.bottomRight(), target.bottomLeft()});
            cards.append({int(images.size()), quad, {}, true});
            images.append(gpu.caption);
        }
    }

    if (!gpu.renderer.draw(pixels, cards, images, gpu.counters)) {
        QTimer::singleShot(0, this, [this] { disableGpuViewport(); });
        return;
    }

    if (drawTime.isValid()) {
        const auto ns = drawTime.nsecsElapsed();
        ++m_frames.count;
        m_frames.totalNs += ns;
        m_frames.peakNs = qMax(m_frames.peakNs, ns);
    }
}
#endif

#ifdef Q_OS_WIN
void CoverFlowWidget::paintDirect3d() {
    if (!m_d3dViewport || !isVisible()) return;
    auto &gpu = *m_direct3d;
    QElapsedTimer drawTime;
    drawTime.start();
    const qreal dpr = devicePixelRatioF();
    const QSize pixels = size() * dpr;
    if (gpu.pixels != pixels) {
        gpu.renderer.close();
        gpu.pixels = pixels;
        gpu.controlsDirty = true;
    }
    bool opened = !gpu.renderer.backend.isEmpty() || gpu.renderer.open(m_d3dViewport->winId(), pixels, gpu.retryEx);
    const auto fail = [this, &gpu] {
        gpu.failed = true;
        m_artwork->setGpuOnly(false);
        m_d3dViewport->hide();
        m_d3dViewport->deleteLater();
        m_d3dViewport = nullptr;
        requestRepaint();
    };
    if (!opened) { fail(); return; }

    QVector<D3dShelf::Card> cards;
    QVector<QImage> images;
    QSet<int> rows;
    const auto range = visibleRows(m_visualPosition);
    for (int row = range.first; row <= range.second; ++row) rows.insert(row);
    for (auto it = m_poses.cbegin(); it != m_poses.cend(); ++it) rows.insert(it.key());
    struct OrderedRow {
        int row;
        CoverPose pose;
        double edgeFade;
    };
    QVector<OrderedRow> ordered;
    ordered.reserve(rows.size());
    const int stackSlots = sideSlots();
    for (int row : rows) {
        const auto pose = poseAt(row);
        const double edgeFade = coverEdgeFade(pose.x, stackSlots);
        if (edgeFade <= 0.001) continue;
        ordered.append({row, pose, edgeFade});
    }
    const bool hasDepth = gpu.renderer.capabilities.value("depthBuffer").toBool();
    const double centerDepth = poseAt(m_target).depth;
    std::sort(ordered.begin(), ordered.end(), [this, hasDepth, centerDepth](const OrderedRow &a, const OrderedRow &b) {
        return hasDepth
            ? coverDrawsOutsideIn(a.row, a.pose, b.row, b.pose)
            : coverDrawsBehind(a.row, a.pose, b.row, b.pose, m_target, centerDepth);
    });
    m_hits.clear();
    for (const auto &entry : ordered) {
        const int row = entry.row;
        const auto *album = m_model->album(row);
        if (!album) continue;
        auto quads = projectCover(entry.pose, coverSize(), {width() * .5, coverTop()});
        if (!quads.face.boundingRect().intersects(QRectF(rect())) &&
            !quads.reflection.boundingRect().intersects(QRectF(rect()))) continue;
        m_hits.append({row, quads.face});
        const auto *art = m_artwork->find(album->artUrl);
        QImage image;
        if (art && !art->cover.isNull()) image = art->cover;
        else if (const auto *preview = m_artwork->findPreview(album->artUrl)) image = preview->cover;
        else {
            const auto key = album->artUrl + album->title;
            if (const auto *cached = gpu.placeholders.object(key)) image = *cached;
            else {
                QImage placeholder(320, 320, QImage::Format_RGB32);
                placeholder.fill(QColor::fromHsv((row * 37 + 210) % 360, 65, 42));
                QPainter text(&placeholder);
                text.setPen(Qt::white);
                text.drawText(placeholder.rect().adjusted(8, 8, -8, -8),
                    Qt::AlignCenter | Qt::TextWordWrap, album->title);
                text.end();
                image = placeholder;
                gpu.placeholders.insert(key, new QImage(placeholder), int(placeholder.sizeInBytes()));
            }
        }
        if (art && m_startup.firstPaintMs < 0 && row == qRound(m_visualPosition)) {
            m_startup.firstPaintMs = m_startupClock.elapsed();
            m_startup.transferMs = art->transferMs;
            m_startup.decodeMs = art->decodeMs;
            QTimer::singleShot(0, this, &CoverFlowWidget::firstCoverPainted);
        }
        QTransform scale;
        scale.scale(dpr, dpr);
        const bool depthTest = coverDepthMode(entry.pose.x) == CoverDepthMode::Less;
        cards.append({int(images.size()), scale.map(quads.face), scale.map(quads.reflection), false,
                      float(entry.edgeFade), depthTest, float(quads.leftNdcZ), float(quads.rightNdcZ)});
        images.append(image);
    }
    const int coverCards = cards.size();
    const auto area = captionRect();
    if (gpu.text != m_caption || gpu.fonts != m_captionPixels || gpu.captionArea != area || gpu.dpr != dpr) {
        gpu.text = m_caption;
        gpu.fonts = m_captionPixels;
        gpu.captionArea = area;
        gpu.dpr = dpr;
        gpu.caption = QImage(area.size() * dpr, QImage::Format_ARGB32_Premultiplied);
        gpu.caption.setDevicePixelRatio(dpr);
        gpu.caption.fill(Qt::transparent);
        QPainter caption(&gpu.caption);
        caption.setRenderHint(QPainter::TextAntialiasing);
        caption.translate(-area.topLeft());
        paintCaption(caption);
    }
    if (!gpu.caption.isNull()) {
        const QRectF target(area.x() * dpr, area.y() * dpr, area.width() * dpr, area.height() * dpr);
        QPolygonF quad(QVector<QPointF>{target.topLeft(), target.topRight(), target.bottomRight(), target.bottomLeft()});
        cards.append({images.size(), quad, {}, true});
        images.append(gpu.caption);
    }
    // Keep Qt controls in its raster backing store. Composite their cached
    // device-resolution alpha image above the D3D covers, avoiding native
    // sibling HWND painting and preserving Qt's ordinary text/icon rendering.
    if (gpu.controlsDirty || gpu.controls.size() != pixels) {
        gpu.controlsDirty = false;
        gpu.controls = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
        gpu.controls.setDevicePixelRatio(dpr);
        gpu.controls.fill(Qt::transparent);
        gpu.capturing = true;
        QPainter controls(&gpu.controls);
        controls.setRenderHint(QPainter::Antialiasing, true);
        controls.setRenderHint(QPainter::TextAntialiasing, true);
        controls.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const auto widgets = findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly);
        for (auto *widget : widgets) {
            if (widget == m_d3dViewport || !widget->isVisible()) continue;
            widget->render(&controls, widget->pos(), QRegion(),
                QWidget::DrawWindowBackground | QWidget::DrawChildren);
        }
        controls.end();
        gpu.capturing = false;
    }
    if (!gpu.controls.isNull()) {
        const QRectF target{QPointF(), QSizeF(pixels)};
        QPolygonF quad(QVector<QPointF>{target.topLeft(), target.topRight(), target.bottomRight(), target.bottomLeft()});
        cards.append({images.size(), quad, {}, true});
        images.append(gpu.controls);
    }
    // A wide viewport shows more covers. Keep the frame inside the GPU texture
    // budget by omitting the outermost, first-painted covers rather than
    // abandoning Direct3D for the software renderer.
    const auto textureBudget = qint64(gpu.renderer.capabilities.value("textureBudgetBytes").toDouble());
    if (textureBudget > 0) {
        const auto powerOfTwo = [](int value) { int n = 1; while (n < value) n *= 2; return n; };
        QHash<qint64, qint64> needed;
        QHash<qint64, int> uses;
        for (const auto &card : cards) {
            const auto &source = images.at(card.art);
            const int pad = card.overlay ? 0 : 2;
            const qint64 w = powerOfTwo(source.width() + pad);
            const qint64 h = powerOfTwo(source.height() + pad);
            needed.insert(source.cacheKey(), card.overlay ? (w * h * 4) : (w * h * 16 / 3));
            ++uses[source.cacheKey()];
        }
        qint64 total = 0;
        for (const auto bytes : qAsConst(needed)) total += bytes;
        int drop = 0;
        while (total > textureBudget && drop < coverCards) {
            const auto key = images.at(cards.at(drop++).art).cacheKey();
            if (--uses[key] == 0) total -= needed.take(key);
        }
        if (drop > 0) cards.remove(0, drop);
    }
    if (!gpu.renderer.draw(cards, images, gpu.counters)) {
        const auto reason = gpu.renderer.failure;
        if (gpu.retryEx) {
            gpu.retryEx = false;
            gpu.renderer.close();
            requestRepaint();
        } else fail();
        gpu.renderer.failure = reason;
        return;
    }
    ++m_paints;
    if (m_sampleFrames && m_framePending) {
        const auto ns = drawTime.nsecsElapsed();
        ++m_frames.count;
        m_frames.totalNs += ns;
        m_frames.peakNs = qMax(m_frames.peakNs, ns);
    }
    scheduleNextFrame();
}
#endif

void CoverFlowWidget::repaintMotion() {
#ifdef Q_OS_WIN
    if (m_d3dViewport) { m_d3dViewport->update(); return; }
#endif
    if (m_glViewport && m_glViewport->isVisible()) {
        m_glViewport->update();
        return;
    }
    const int reflectionBottom = qCeil(coverTop() + coverSize() * 1.505) + 2;
    const QRect picture(0, 0, width(), qMin(height(), reflectionBottom));
    update(QRegion(picture) | captionRect());
}

const CoverFlowWidget::SideTexture *CoverFlowWidget::sideTexture(const QString &key, const Artwork &art,
                                                               const CoverPose &pose, double size, double dpr) const {
    if (m_glViewport) return nullptr;
    auto side = coverPose(pose.yaw < 0 ? -1. : 1.);
    if (pose.depth != side.depth || pose.yaw != side.yaw) return nullptr;
    if (size != m_sideSize || dpr != m_sideDpr) {
        m_sides.clear();
        m_sideSize = size;
        m_sideDpr = dpr;
    }
    const auto cacheKey = key + (pose.yaw < 0 ? 'L' : 'R') + QString::number(qRound(pose.x * 1000.));
    if (const auto *cached = m_sides.object(cacheKey)) {
        if (cached->coverKey == art.cover.cacheKey()) return cached;
    }
    if (animating()) return nullptr;
    side.x = pose.x;
    const auto polygons = projectCover(side, size, {});
    auto texture = std::make_unique<SideTexture>();
    texture->coverKey = art.cover.cacheKey();
    const auto project = [dpr](const QImage &source, QPolygonF quad, QPoint &position) {
        if (source.isNull()) return QImage();
        const auto bounds = quad.boundingRect().toAlignedRect();
        position = bounds.topLeft();
        const QSize pixels(qCeil(bounds.width() * dpr), qCeil(bounds.height() * dpr));
        if (qint64(pixels.width()) * pixels.height() > 500000) return QImage();
        QImage image(pixels, QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(dpr);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        quad.translate(-position);
        drawProjected(painter, source, quad);
        return image;
    };
    texture->face = project(art.cover, polygons.face, texture->offset);
    texture->reflection = project(art.reflection, polygons.reflection, texture->reflectionOffset);
    const auto bytes = texture->face.sizeInBytes() + texture->reflection.sizeInBytes();
    if (texture->face.isNull() || texture->reflection.isNull() || bytes > m_sides.maxCost() / 2) return nullptr;
    m_sides.insert(cacheKey, texture.release(), int(bytes));
    return m_sides.object(cacheKey);
}

void CoverFlowWidget::paintArtworkBackdrop(QPainter &painter) const {
    if (m_model->rowCount() == 0) return;
    painter.save();
    painter.setClipRect(rect(), Qt::IntersectClip);
    paintCovers(painter, coverSize(), coverTop());
    painter.restore();
}
void CoverFlowWidget::paintCovers(QPainter &painter, double size, double top,
                                  QVector<QPair<int, QPolygonF>> *hits, FrameSample *sample) const {
    const bool normalTarget = hits != nullptr;
    const bool smooth = !(normalTarget && animating()) || m_artwork->fullResolutionMotion();
    painter.setRenderHint(QPainter::Antialiasing, smooth);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
    if (hits) hits->clear();
    const auto [first, last] = visibleRows(m_visualPosition);
    const QPointF origin(width() / 2., top);
    struct Card {
        int row;
        CoverPose pose;
        CoverQuads quads;
        const Album *album;
        const Artwork *art;
        double edgeFade;
    };
    QVarLengthArray<Card, 48> cards;
    const int stackSlots = sideSlots();
    const auto addCard = [&](int row) {
        const auto *album = m_model->album(row);
        if (!album) return;
        const auto pose = poseAt(row);
        const double edgeFade = coverEdgeFade(pose.x, stackSlots);
        if (edgeFade <= 0.001) return;
        auto quads = projectCover(pose, size, origin);
        if (!quads.face.boundingRect().intersects(QRectF(rect())) &&
            !quads.reflection.boundingRect().intersects(QRectF(rect()))) return;
        const auto *art = m_artwork->find(album->artUrl);
        if (!art) art = m_artwork->findPreview(album->artUrl);
        cards.append({row, pose, std::move(quads), album, art, edgeFade});
    };
    for (int row = first; row <= last; ++row) addCard(row);
    for (auto it = m_poses.cbegin(); it != m_poses.cend(); ++it) {
        if (it.key() < first || it.key() > last) addCard(it.key());
    }
    std::sort(cards.begin(), cards.end(), [](const Card &a, const Card &b) {
        return coverDrawsOutsideIn(a.row, a.pose, b.row, b.pose);
    });

    // Mask neighbouring reflections back to front. Paint covers in a separate
    // pass so a sloping reflection never cuts through an adjacent cover face.
    // Within each pass, apply the exact iTunes 10.7 per-cover depth rule
    // (Coverflow-research 9428f12): ALWAYS on side stacks, LESS in the center
    // transition zone via a 1D pixel-column Z-buffer.
    painter.setPen(Qt::NoPen);
    painter.setBrush(Qt::black);
    const auto cached = [&](const Card &card) {
        return normalTarget && card.art
            ? sideTexture(card.album->artUrl, *card.art, card.pose, size, devicePixelRatioF()) : nullptr;
    };
    const bool clipOverlaps = normalTarget && animating();
    const int stageWidth = qMax(0, width());
    const int stageHeight = qMax(0, height());
    const auto paintLayer = [&](bool reflected) {
        QRegion blocked;
        QVarLengthArray<QRegion, 48> clips(clipOverlaps ? cards.size() : 0);
        for (int index = clips.size() - 1; index >= 0; --index) {
            const auto &card = cards[index];
            const auto &poly = reflected ? card.quads.reflection : card.quads.face;
            clips[index] = QRegion(poly.boundingRect().toAlignedRect().intersected(rect())).subtracted(blocked);
            const bool opaque = card.edgeFade >= 0.999 &&
                coverDepthMode(card.pose.x) == CoverDepthMode::Always &&
                (reflected || !card.art || !card.art->cover.hasAlphaChannel());
            if (opaque) blocked += opaqueInterior(poly);
        }
        QVarLengthArray<float, 2048> zBuffer(stageWidth);
        std::fill(zBuffer.begin(), zBuffer.end(), std::numeric_limits<float>::infinity());
        for (int index = 0; index < cards.size(); ++index) {
            const auto &card = cards[index];
            const auto &poly = reflected ? card.quads.reflection : card.quads.face;
            if (clipOverlaps && clips[index].isEmpty()) continue;
            const double x0 = poly[0].x();
            const double x1 = poly[1].x();
            const double wSpan = x1 - x0;
            if (wSpan < 0.5 || stageWidth <= 0) continue;
            const int leftPx = qMax(0, qFloor(x0));
            const int rightPx = qMin(stageWidth - 1, qCeil(x1));
            if (rightPx < leftPx) continue;
            const bool useLess = coverDepthMode(card.pose.x) == CoverDepthMode::Less;
            const double z0 = card.quads.leftNdcZ;
            const double z1 = card.quads.rightNdcZ;
            QVarLengthArray<QPair<int, int>, 8> zSpans;
            int spanStart = -1;
            for (int px = leftPx; px <= rightPx; ++px) {
                const double s = std::clamp((px + 0.5 - x0) / wSpan, 0.0, 1.0);
                const float z = float(z0 + s * (z1 - z0));
                const bool passes = !useLess || z < zBuffer[px];
                if (passes) {
                    zBuffer[px] = z;
                    if (spanStart < 0) spanStart = px;
                } else if (spanStart >= 0) {
                    zSpans.append({spanStart, px - 1});
                    spanStart = -1;
                }
            }
            if (spanStart >= 0) zSpans.append({spanStart, rightPx});
            if (zSpans.isEmpty()) continue;
            const bool zClipped = zSpans.size() > 1 || zSpans[0].first > leftPx || zSpans[0].second < rightPx;
            const bool overlapClipped = clipOverlaps &&
                clips[index] != QRegion(poly.boundingRect().toAlignedRect().intersected(rect()));
            const bool clipped = overlapClipped || zClipped;
            QRegion effectiveClip;
            if (clipped) {
                if (zClipped) {
                    for (const auto &span : zSpans) {
                        effectiveClip += QRect(span.first, 0, span.second - span.first + 1, stageHeight);
                    }
                    effectiveClip = overlapClipped
                        ? effectiveClip.intersected(clips[index])
                        : effectiveClip.intersected(poly.boundingRect().toAlignedRect().intersected(rect()));
                    if (effectiveClip.isEmpty()) continue;
                } else {
                    effectiveClip = clips[index];
                }
            }
            const bool faded = card.edgeFade < 0.999;
            if (clipped || faded) {
                painter.save();
                if (clipped) painter.setClipRegion(effectiveClip, Qt::IntersectClip);
                if (faded) painter.setOpacity(painter.opacity() * card.edgeFade);
            }
            const auto *image = card.art
                ? (reflected ? &card.art->reflection : &card.art->cover)
                : nullptr;
            if (reflected && image && image->hasAlphaChannel()) {
                painter.setBrush(Qt::black);
                painter.setPen(Qt::NoPen);
                painter.drawPolygon(poly);
            }
            if (const auto *side = cached(card)) {
                painter.drawImage(origin + (reflected ? side->reflectionOffset : side->offset),
                                  reflected ? side->reflection : side->face);
            } else if (image && !image->isNull()) {
                auto *scratch = normalTarget && animating() && !m_glViewport && devicePixelRatioF() == 1.
                    ? &m_motionProjection : nullptr;
                drawProjected(painter, *image, poly, scratch, clipped ? effectiveClip.boundingRect() : rect());
            } else {
                painter.setBrush(reflected ? Qt::black : QColor::fromHsv((card.row * 37 + 210) % 360, 65, 42));
                painter.setPen(Qt::NoPen);
                painter.drawPolygon(poly);
                if (!reflected) {
                    painter.setPen(QColor("#d8d8df"));
                    painter.drawText(poly.boundingRect().adjusted(8, 8, -8, -8),
                                     Qt::AlignCenter | Qt::TextWordWrap, card.album->title);
                }
            }
            if (clipped || faded) painter.restore();
        }
    };
    QElapsedTimer layers;
    if (sample) layers.start();
    paintLayer(true);
    if (sample) sample->reflectionNs += layers.nsecsElapsed();
    const auto beforeFaces = sample ? layers.nsecsElapsed() : 0;
    paintLayer(false);
    if (sample) sample->faceNs += layers.nsecsElapsed() - beforeFaces;
    if (hits) {
        for (const auto &card : cards) hits->append({card.row, card.quads.face});
    }
}
void CoverFlowWidget::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Left) select(m_target - 1);
    else if (e->key() == Qt::Key_Right) select(m_target + 1);
    else if (e->key() == Qt::Key_Home) select(0);
    else if (e->key() == Qt::Key_End) select(m_model->rowCount() - 1);
    else if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) emit activated(m_target);
    else QWidget::keyPressEvent(e);
}
void CoverFlowWidget::wheelEvent(QWheelEvent *e) {
    if (e->phase() == Qt::ScrollBegin) {
        m_wheelRemainder = 0.;
        m_wheelAxis = 0;
        m_wheelMovedInGesture = false;
        m_wheelPrecisionAngle = false;
    } else if (e->phase() == Qt::ScrollEnd) {
        if (!m_wheelMovedInGesture && std::abs(m_wheelRemainder) >= 0.30) {
            select(m_target + (m_wheelRemainder > 0. ? 1 : -1));
        }
        m_wheelRemainder = 0.;
        m_wheelAxis = 0;
        m_wheelMovedInGesture = false;
        m_wheelPrecisionAngle = false;
        if (e->pixelDelta().isNull()) {
            e->accept();
            return;
        }
    }
    const bool pixelScroll = !e->pixelDelta().isNull();
    const auto delta = pixelScroll ? e->pixelDelta() : e->angleDelta();
    const int axis = std::abs(delta.y()) >= std::abs(delta.x()) ? 2 : 1;
    const int rawDominant = axis == 2 ? delta.y() : delta.x();
    if (!pixelScroll && rawDominant != 0 && std::abs(rawDominant) < 120) {
        m_wheelPrecisionAngle = true;
    }
    // Lock gesture axis on the first non-zero packet regardless of magnitude
    // so fast flicks (|angleDelta| >= 120) cannot oscillate between interleaved
    // WM_MOUSEHWHEEL and WM_MOUSEWHEEL packets.
    if (!m_wheelAxis && rawDominant != 0) {
        m_wheelAxis = axis;
    }
    const int activeAxis = m_wheelAxis ? m_wheelAxis : axis;
    const int dominant = activeAxis == 2 ? delta.y() : delta.x();
    // NaviGlassPlayer accumulates whole-cover steps from clamped wheel
    // packets. Precision touchpads on Windows send sub-120 angleDelta packets,
    // and Qt 5 already normalizes WM_MOUSEHWHEEL sign into angleDelta().x().
    const double step = pixelScroll
        ? qBound(-1.2, -dominant * .018, 1.2)
        : (m_wheelPrecisionAngle ? qBound(-1.2, -dominant / 60., 1.2) : -dominant / 120.);
    m_wheelRemainder += step;
    const int steps = int(m_wheelRemainder + std::copysign(1.e-9, m_wheelRemainder));
    m_wheelRemainder -= steps;
    if (steps != 0) {
        m_wheelMovedInGesture = true;
        select(m_target + steps);
    }
    if (dominant != 0) m_wheelIdle.start();
    e->accept();
}
void CoverFlowWidget::mousePressEvent(QMouseEvent *e) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    m_press = e->position();
#else
    m_press = e->localPos();
#endif
    m_dragging = false;
    setFocus();
}
void CoverFlowWidget::mouseMoveEvent(QMouseEvent *e) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPointF pos = e->position();
#else
    const QPointF pos = e->localPos();
#endif
    if ((e->buttons() & Qt::LeftButton) && (pos - m_press).manhattanLength() > 18) m_dragging = true;
}
void CoverFlowWidget::mouseReleaseEvent(QMouseEvent *e) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPointF pos = e->position();
#else
    const QPointF pos = e->localPos();
#endif
    if (m_dragging) select(m_target + (pos.x() < m_press.x() ? 1 : -1));
    else for (auto it = m_hits.crbegin(); it != m_hits.crend(); ++it) {
        if (!it->second.containsPoint(pos, Qt::OddEvenFill)) continue;
        if (it->first != m_target) select(it->first);
        else if (const auto *entry = m_model->entry(m_target); entry && entry->kind != CoverEntry::StationCover)
            emit activated(m_target);
        break;
    }
}
void CoverFlowWidget::mouseDoubleClickEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPointF pos = e->position();
#else
    const QPointF pos = e->localPos();
#endif
    for (auto it = m_hits.crbegin(); it != m_hits.crend(); ++it) {
        if (!it->second.containsPoint(pos, Qt::OddEvenFill)) continue;
        const auto *entry = m_model->entry(it->first);
        if (entry && entry->kind == CoverEntry::StationCover) {
            select(it->first);
            emit activated(it->first);
        }
        break;
    }
    e->accept();
}
bool CoverFlowWidget::eventFilter(QObject *object, QEvent *event) {
#ifdef Q_OS_WIN
    if (m_d3dViewport && !m_direct3d->capturing &&
        (event->type() == QEvent::Paint || event->type() == QEvent::Show ||
         event->type() == QEvent::Hide || event->type() == QEvent::Move ||
         event->type() == QEvent::Resize)) {
        auto *widget = qobject_cast<QWidget *>(object);
        if (widget && widget != m_d3dViewport && isAncestorOf(widget)) {
            m_direct3d->controlsDirty = true;
            m_d3dViewport->update();
        }
    }
#endif
    return QWidget::eventFilter(object, event);
}

bool CoverFlowWidget::event(QEvent *e) {
    if (e->type() == QEvent::TouchBegin || e->type() == QEvent::TouchUpdate ||
        e->type() == QEvent::TouchEnd || e->type() == QEvent::TouchCancel) {
        if (e->type() == QEvent::TouchCancel) {
            if (!m_touchActive) {
                e->ignore();
                return false;
            }
            m_touchActive = false;
            e->accept();
            return true;
        }
        const auto *touch = static_cast<QTouchEvent *>(e);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const bool hasPoint = !touch->points().isEmpty();
        const QPointF point = hasPoint ? touch->points().first().position() : QPointF();
#else
        const bool hasPoint = !touch->touchPoints().isEmpty();
        const QPointF point = hasPoint ? touch->touchPoints().first().pos() : QPointF();
#endif
        if (e->type() == QEvent::TouchBegin) {
            QWidget *hit = hasPoint ? childAt(point.toPoint()) : nullptr;
            const bool onChildOverlay = hit != nullptr && hit != m_glViewport
#ifdef Q_OS_WIN
                && hit != m_d3dViewport
#endif
                ;
            if (!hasPoint || onChildOverlay) {
                // Let Qt synthesize mouse events for child controls (footer,
                // browse tabs, search panel, keyboard, track drawer, info panel).
                m_touchActive = false;
                e->ignore();
                return false;
            }
            m_touchActive = true;
            m_press = point;
            e->accept();
            return true;
        }
        if (!m_touchActive) {
            e->ignore();
            return false;
        }
        if (e->type() == QEvent::TouchEnd) {
            m_touchActive = false;
            if (hasPoint) {
                const double dx = point.x() - m_press.x();
                if (std::abs(dx) > 24) select(m_target + (dx < 0 ? 1 : -1));
                else { // Use the same hit-test as a mouse click, without synthesized duplicate playback.
                    for (auto it = m_hits.crbegin(); it != m_hits.crend(); ++it) {
                        if (!it->second.containsPoint(point, Qt::OddEvenFill)) continue;
                        if (it->first == m_target) emit activated(m_target); else select(it->first);
                        break;
                    }
                }
            }
        }
        e->accept();
        return true;
    }
    return QWidget::event(e);
}
} // namespace PiTunes
