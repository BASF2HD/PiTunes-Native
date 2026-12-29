#pragma once
#include "artwork/ArtworkCache.h"
#include "coverflow/CoverFlowGeometry.h"
#include "models/LibraryModel.h"
#include <QElapsedTimer>
#include <QPolygonF>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include <array>

class QOpenGLWidget;

namespace PiTunes {
// Preserve the persisted Off value. Legacy value 1 now maps to Full.
enum class AnimationMode { Full = 0, Off = 2 };

struct CoverStartup {
    qint64 firstResponseMs = -1, libraryMs = -1, artworkRequestMs = -1;
    qint64 transferMs = -1, decodeMs = -1, firstPaintMs = -1;
};

struct FrameSample {
    int count = 0;
    qint64 totalNs = 0;
    qint64 peakNs = 0;
    qint64 activeNs = 0;
    qint64 faceNs = 0, reflectionNs = 0;
};

class CoverFlowWidget : public QWidget {
    Q_OBJECT
public:
    CoverFlowWidget(LibraryModel *model, ArtworkCache *artwork, QWidget *parent = nullptr);
    ~CoverFlowWidget() override;
    QString renderingDescription() const;
    QJsonObject renderingCapabilities() const;
    int currentIndex() const { return m_target; }
    double visualPosition() const { return m_visualPosition; }
    void select(int index, bool animate = true);
    void setReducedMotion(bool reduced);
    void setAnimationMode(AnimationMode mode);
    void setFrameRate(int framesPerSecond);
    int frameRate() const { return m_frameRate; }
    AnimationMode animationMode() const { return m_animationMode; }
    bool reducedMotion() const { return m_animationMode == AnimationMode::Off; }
    void setFrameSampling(bool enabled);
    FrameSample takeFrameSample();
    CoverStartup startupTiming() const { return m_startup; }
    bool animating() const { return m_moving; }
    int visibleCoverCount() const;
    int sideSlots() const;
    quint64 paintCount() const { return m_paints; }
    QRect centreCoverRect() const;
    QRect captionRect() const;
    int captionBandHeight() const { return m_captionHeight; }
    int captionAlbumIndex() const { return m_captionRow; }
    bool captionShowsPlayback() const { return m_captionShowsPlayback; }
    void setTransportInset(int pixels);
    CaptionFontSizes captionFontSizes() const { return m_captionFontSizes; }
    void setCaptionFontSizes(CaptionFontSizes sizes);
    void paintArtworkBackdrop(QPainter &painter) const;
    void setPlayback(const PlayerState &state);
    void setCaptionClearance(int lowerEdge);
signals:
    void selectionChanged(int index);
    void navigationSettled();
    void artworkBackdropChanged();
    void captionLayoutChanged();
    void captionChanged();
    void activated(int index);
    void firstCoverPainted();
protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    bool event(QEvent *) override;
    bool eventFilter(QObject *, QEvent *) override;
private:
    void prefetch();
    bool stepMotion();
    void settle();
    int activeWindowRadius() const;
    CoverPose poseAt(int row) const;
    void updateCaption();
    void updateCaptionLayout();
    void paintCovers(QPainter &painter, double size, double top,
                     QVector<QPair<int, QPolygonF>> *hits = nullptr, FrameSample *sample = nullptr) const;
    void paintScene(QPainter &painter);
    void paintCaption(QPainter &painter);
#ifdef Q_OS_WIN
    void paintDirect3d();
    QWidget *m_d3dViewport = nullptr;
    struct Direct3dState;
    std::unique_ptr<Direct3dState> m_direct3d;
#else
    void paintOpenGl();
    struct OpenGlState;
    std::unique_ptr<OpenGlState> m_openGl;
#endif
    int screenMaxFps() const;
    void scheduleNextFrame();
    void requestRepaint();
    void disableGpuViewport();
    double coverSize() const;
    double coverTop() const { return height() * .012; }
    QPair<int, int> visibleRows(double position) const;
    LibraryModel *m_model;
    ArtworkCache *m_artwork;
    QTimer m_timer;
    QTimer m_wheelIdle;
    QElapsedTimer m_clock, m_frameClock, m_activeFrameWindow, m_startupClock;
    bool m_moving = false, m_framePending = false;
    CoverStartup m_startup;
    QHash<int, CoverPose> m_poses;
    double m_visualPosition = 0.;
    double m_dtSmooth = coverAnimDtInitialSec;
    bool m_firstAnimFrame = true;
    double m_wheelRemainder = 0;
    bool m_wheelMovedInGesture = false;
    bool m_wheelPrecisionAngle = false;
    int m_target = 0;
    int m_settledIndex = 0;
    int m_captionRow = -1;
    AnimationMode m_animationMode = AnimationMode::Full;
    bool m_dragging = false, m_touchActive = false, m_sampleFrames = false;
    FrameSample m_frames;
    int m_wheelAxis = 0;
    QPointF m_press;
    QVector<QPair<int, QPolygonF>> m_hits;
    struct SideTexture {
        QPoint offset;
        QImage face, reflection;
        QPoint reflectionOffset;
        qint64 coverKey = 0;
    };
    mutable QCache<QString, SideTexture> m_sides;
    mutable QImage m_motionProjection;
    mutable double m_sideSize = 0., m_sideDpr = 0.;
    const SideTexture *sideTexture(const QString &key, const Artwork &art,
                                   const CoverPose &pose, double size, double dpr) const;
    void repaintMotion();
    QJsonObject m_graphicsProbe;
    QOpenGLWidget *m_glViewport = nullptr;
    int m_frameRate = 0;
    int m_displayFps = 60;
    PlayerState m_captionPlayback;
    QStringList m_playingCaption;
    QStringList m_caption;
    bool m_captionShowsPlayback = false;
    int m_captionClearance = 0;
    int m_transportInset = 0;
    CaptionFontSizes m_captionFontSizes;
    std::array<int, 3> m_captionPixels{};
    int m_captionHeight = 0;
    quint64 m_paints = 0;
};
} // namespace PiTunes
