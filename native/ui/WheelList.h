#pragma once

#include <QListView>
#include <QScrollBar>
#include <QScroller>
#include <QWheelEvent>

namespace PiTunes {
class WheelList : public QListView {
public:
    using QListView::QListView;

protected:
    void wheelEvent(QWheelEvent *event) override {
        // A native wheel gesture owns the list. Stop a previous touchscreen
        // fling before it can overwrite the scroll position between packets.
        if (QScroller::hasScroller(viewport())) QScroller::scroller(viewport())->stop();
        auto *bar = verticalScrollBar();
        if (!bar) {
            event->accept();
            return;
        }
        if (!event->pixelDelta().isNull()) {
            m_angleRemainder = 0.0;
            bar->setValue(bar->value() - event->pixelDelta().y());
            event->accept();
            return;
        }
        if (event->phase() == Qt::ScrollBegin || event->phase() == Qt::ScrollEnd) {
            m_angleRemainder = 0.0;
        }
        const int dy = event->angleDelta().y();
        if (dy != 0) {
            if ((dy > 0 && m_angleRemainder > 0.0) || (dy < 0 && m_angleRemainder < 0.0)) {
                m_angleRemainder = 0.0;
            }
            const double pixelsPerNotch = qMax(72.0, bar->singleStep() > 1 ? bar->singleStep() * 3.0 : 96.0);
            m_angleRemainder += -dy * (pixelsPerNotch / 120.0);
            const int step = int(m_angleRemainder);
            if (step != 0) {
                m_angleRemainder -= step;
                bar->setValue(bar->value() + step);
            }
        }
        // Keep the whole gesture in the list, including momentum at either end.
        event->accept();
    }

private:
    double m_angleRemainder = 0.0;
};
}
