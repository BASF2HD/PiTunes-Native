#pragma once
#include "coverflow/CoverFlowWidget.h"
#include "networking/ApiClient.h"
#include <QDialog>
#include <QTimer>
#include <functional>
namespace PiTunes {
class PerformanceMonitor;
class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(ApiClient *api, CaptionFontSizes fonts, QWidget *parent = nullptr,
                   AnimationMode animation = AnimationMode::Full, PerformanceMonitor *monitor = nullptr,
                   bool forceReducedMotion = false, int animationFrameRate = 30,
                   const QString &initialTab = {});

signals:
    void animationModeChanged(AnimationMode mode);
    void animationFrameRateChanged(int fps);
    void captionFontSizesChanged(PiTunes::CaptionFontSizes sizes);
    void librarySourceChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
#else
    bool nativeEvent(const QByteArray &eventType, void *message, long *result) override;
#endif

private:
    Qt::Edges hitResizeEdges(const QPoint &pos) const;
    void updateResizeCursor(const QPoint &pos);
    QWidget *m_surface = nullptr;
    Qt::Edges m_activeResizeEdges{};
    QPoint m_resizePressGlobal;
    QRect m_resizeStartGeom;
    bool m_manualResize = false;
    std::function<void()> m_refreshAudio;
    QTimer m_audioDeviceDebounce;
};
}
