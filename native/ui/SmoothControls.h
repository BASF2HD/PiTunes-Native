#pragma once

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSlider>
#include <QToolButton>
#include <functional>

namespace PiTunes {

// Antialiased capsule toggle/action button painted directly with QPainter so
// rounded pill corners stay crisp across macOS, Windows, and Linux without Qt
// stylesheet corner aliasing or dotted focus rectangles.
class SmoothPillButton : public QPushButton {
public:
    explicit SmoothPillButton(const QString &text, QWidget *parent = nullptr)
        : QPushButton(text, parent) {
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover);
        setStyleSheet("QPushButton { background: transparent; border: 0; outline: none; padding: 0; }");
    }

    void setFontPixelSize(int px) { m_fontPx = px; update(); }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing, true);

        const bool enabled = isEnabled();
        const bool checked = isCheckable() && isChecked();
        const bool hot = enabled && (underMouse() || hasFocus());
        const bool pressed = enabled && isDown();

        const QRectF pill = QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75);
        const qreal radius = pill.height() * 0.5;

        QColor fill;
        QColor border;
        QColor textColor;
        if (!enabled) {
            fill = QColor(255, 255, 255, 10);
            border = QColor(255, 255, 255, 26);
            textColor = QColor(110, 119, 136, 175);
        } else if (checked) {
            fill = pressed ? QColor(216, 224, 240) : (hot ? QColor(244, 247, 253) : QColor(232, 237, 248));
            border = QColor(255, 255, 255, 245);
            textColor = QColor(16, 20, 29);
        } else {
            fill = pressed ? QColor(255, 255, 255, 36) : (hot ? QColor(255, 255, 255, 24) : QColor(255, 255, 255, 14));
            border = hot ? QColor(255, 255, 255, 135) : QColor(255, 255, 255, 56);
            textColor = hot ? QColor(242, 244, 251) : QColor(174, 182, 198);
        }

        QPainterPath path;
        path.addRoundedRect(pill, radius, radius);
        p.fillPath(path, fill);
        p.setPen(QPen(border, 1.0));
        p.drawPath(path);

        QFont f = font();
        f.setPixelSize(m_fontPx);
        f.setWeight(QFont::DemiBold);
        p.setFont(f);
        p.setPen(textColor);
        p.drawText(rect(), Qt::AlignCenter, text());
    }

private:
    int m_fontPx = 10;
};

// Antialiased circular QToolButton replacing jagged CSS border-radius circles.
class SmoothCircleToolButton : public QToolButton {
public:
    enum class Style {
        Outlined,     // Subtle dark circle with 1px border (header search/volume, mute, heart, more)
        HoverOnly,    // Transparent at rest, smooth circle on hover/focus (repeat, shuffle, prev/next)
        FilledClose,  // Filled circular dialog close button (settings/radio close)
        FrostedClose, // Translucent frosted circular close button (media info)
    };

    explicit SmoothCircleToolButton(Style style = Style::Outlined, QWidget *parent = nullptr)
        : QToolButton(parent), m_style(style) {
        setAttribute(Qt::WA_Hover);
        setStyleSheet("QToolButton { background: transparent; border: 0; outline: none; padding: 0; }"
                      "QToolButton::menu-indicator { width: 0; }");
    }

    void setCircleStyle(Style style) { m_style = style; update(); }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform, true);

        const bool enabled = isEnabled();
        const bool hot = enabled && (underMouse() || hasFocus() || isDown() || (isCheckable() && isChecked()));
        const QRectF circle = QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75);

        QColor fill(Qt::transparent);
        QColor border(Qt::transparent);
        switch (m_style) {
        case Style::Outlined:
            fill = hot ? QColor(26, 29, 37, 235) : QColor(0, 0, 0, 0);
            border = hot ? QColor(88, 96, 112) : QColor(56, 59, 69);
            break;
        case Style::HoverOnly:
            if (hot) {
                fill = QColor(225, 232, 245, isDown() ? 58 : 34);
                border = QColor(225, 232, 245, 56);
            }
            break;
        case Style::FilledClose:
            fill = hot ? QColor(65, 74, 92) : QColor(33, 39, 52);
            break;
        case Style::FrostedClose:
            fill = hot ? QColor(225, 232, 245, 49) : QColor(10, 12, 20, 94);
            border = QColor(225, 232, 245, 58);
            break;
        }

        if (fill.alpha() > 0 || border.alpha() > 0) {
            p.setBrush(fill.alpha() > 0 ? QBrush(fill) : Qt::NoBrush);
            p.setPen(border.alpha() > 0 ? QPen(border, 1.0) : Qt::NoPen);
            p.drawEllipse(circle);
        }

        const QSize sz = iconSize();
        const QRect iconRect((width() - sz.width()) / 2, (height() - sz.height()) / 2, sz.width(), sz.height());
        icon().paint(&p, iconRect, Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled);
    }

private:
    Style m_style;
};

// Antialiased circular QPushButton for TrackDrawer header buttons.
class SmoothCirclePushButton : public QPushButton {
public:
    SmoothCirclePushButton(const QIcon &icon, QWidget *parent = nullptr)
        : QPushButton(icon, QString(), parent) {
        setAttribute(Qt::WA_Hover);
        setStyleSheet("QPushButton { background: transparent; border: 0; outline: none; padding: 0; }");
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform, true);

        const bool enabled = isEnabled();
        const bool hot = enabled && (underMouse() || hasFocus() || isDown());
        const QRectF circle = QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75);

        p.setBrush(hot ? QColor(52, 56, 77) : QColor(34, 36, 48));
        p.setPen(QPen(hot ? QColor(130, 138, 167) : QColor(53, 55, 72), 1.0));
        p.drawEllipse(circle);

        const QSize sz = iconSize();
        const QRect iconRect((width() - sz.width()) / 2, (height() - sz.height()) / 2, sz.width(), sz.height());
        icon().paint(&p, iconRect, Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled);
    }
};

// Antialiased horizontal or vertical slider with crisp rounded track and
// subpixel-antialiased circular white thumb (no pixelated CSS border-radius).
class SmoothSlider : public QSlider {
public:
    explicit SmoothSlider(Qt::Orientation orientation, QWidget *parent = nullptr)
        : QSlider(orientation, parent) {
        setAttribute(Qt::WA_Hover);
        setStyleSheet("QSlider { background: transparent; border: 0; outline: none; }");
    }

    std::function<void()> grooveClicked;
    QColor activeColor = QColor("#a9adba");
    QColor trackColor = QColor("#32343b");
    int thumbDiameter = 12;

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const int spanVal = qMax(1, maximum() - minimum());
        const qreal frac = qBound(0.0, qreal(value() - minimum()) / qreal(spanVal), 1.0);
        const qreal rThumb = thumbDiameter * 0.5;
        const qreal trackThick = 4.0;
        const qreal trackRad = trackThick * 0.5;

        if (orientation() == Qt::Vertical) {
            const qreal cx = width() * 0.5;
            const qreal topY = rThumb + 1.0;
            const qreal botY = height() - rThumb - 1.0;
            const qreal trackLen = qMax(1.0, botY - topY);
            const qreal thumbY = botY - frac * trackLen;

            p.setPen(Qt::NoPen);
            p.setBrush(trackColor);
            p.drawRoundedRect(QRectF(cx - trackThick * 0.5, topY, trackThick, trackLen), trackRad, trackRad);

            if (frac > 0.0) {
                p.setBrush(activeColor);
                p.drawRoundedRect(QRectF(cx - trackThick * 0.5, thumbY, trackThick, botY - thumbY), trackRad, trackRad);
            }

            p.setBrush(isEnabled() ? QColor("#ffffff") : QColor(180, 185, 198));
            p.drawEllipse(QPointF(cx, thumbY), rThumb, rThumb);
        } else {
            const qreal cy = height() * 0.5;
            const qreal leftX = rThumb + 1.0;
            const qreal rightX = width() - rThumb - 1.0;
            const qreal trackLen = qMax(1.0, rightX - leftX);
            const qreal thumbX = leftX + frac * trackLen;

            p.setPen(Qt::NoPen);
            p.setBrush(trackColor);
            p.drawRoundedRect(QRectF(leftX, cy - trackThick * 0.5, trackLen, trackThick), trackRad, trackRad);

            if (frac > 0.0) {
                p.setBrush(activeColor);
                p.drawRoundedRect(QRectF(leftX, cy - trackThick * 0.5, thumbX - leftX, trackThick), trackRad, trackRad);
            }

            p.setBrush(isEnabled() ? QColor("#ffffff") : QColor(168, 173, 186));
            p.drawEllipse(QPointF(thumbX, cy), rThumb, rThumb);
        }
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && isEnabled()) {
            setSliderDown(true);
            setValue(valueForPos(event->pos()));
            event->accept();
            return;
        }
        QSlider::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        if (isSliderDown() && (event->buttons() & Qt::LeftButton)) {
            setValue(valueForPos(event->pos()));
            event->accept();
            return;
        }
        QSlider::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && isSliderDown()) {
            setValue(valueForPos(event->pos()));
            setSliderDown(false);
            event->accept();
            return;
        }
        QSlider::mouseReleaseEvent(event);
    }

private:
    int valueForPos(const QPoint &pos) const {
        const qreal rThumb = thumbDiameter * 0.5;
        qreal frac = 0.0;
        if (orientation() == Qt::Vertical) {
            const qreal topY = rThumb + 1.0;
            const qreal botY = height() - rThumb - 1.0;
            const qreal span = botY - topY;
            frac = span > 0.0 ? qBound(0.0, (botY - pos.y()) / span, 1.0) : 0.0;
        } else {
            const qreal leftX = rThumb + 1.0;
            const qreal rightX = width() - rThumb - 1.0;
            const qreal span = rightX - leftX;
            frac = span > 0.0 ? qBound(0.0, (pos.x() - leftX) / span, 1.0) : 0.0;
        }
        return minimum() + qRound(frac * (maximum() - minimum()));
    }
};

} // namespace PiTunes
