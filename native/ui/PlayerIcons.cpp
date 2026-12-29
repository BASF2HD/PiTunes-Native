#include "PlayerIcons.h"
#include <QGuiApplication>
#include <QHash>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>

namespace PiTunes {
namespace {
void drawIconVector(QPainter &painter, PlayerIcon icon, const QColor &color, const QRectF &target) {
    if (target.width() <= 0. || target.height() <= 0.) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const qreal side = qMin(target.width(), target.height());
    painter.translate(target.x() + (target.width() - side) * 0.5,
                      target.y() + (target.height() - side) * 0.5);
    painter.scale(side / 24.0, side / 24.0);
    const QPen line(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    const auto stroke = [&](std::initializer_list<QPointF> points) {
        painter.setPen(line);
        painter.setBrush(Qt::NoBrush);
        painter.drawPolyline(QPolygonF(points));
    };
    const auto fill = [&](std::initializer_list<QPointF> points) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawPolygon(QPolygonF(points));
    };
    const auto circle = [&](QPointF at, double radius, bool solid) {
        painter.setPen(solid ? QPen(Qt::NoPen) : line);
        painter.setBrush(solid ? QBrush(color) : QBrush(Qt::NoBrush));
        painter.drawEllipse(at, radius, radius);
    };
    switch (icon) {
    case PlayerIcon::Fullscreen:
        stroke({{3, 9}, {3, 3}, {9, 3}}); stroke({{15, 3}, {21, 3}, {21, 9}});
        stroke({{21, 15}, {21, 21}, {15, 21}}); stroke({{9, 21}, {3, 21}, {3, 15}});
        break;
    case PlayerIcon::Repeat:
    case PlayerIcon::RepeatOne:
        stroke({{3, 10}, {3, 8}, {5, 6}, {20, 6}});
        stroke({{17, 3}, {20, 6}, {17, 9}});
        stroke({{21, 14}, {21, 16}, {19, 18}, {4, 18}});
        stroke({{7, 15}, {4, 18}, {7, 21}});
        if (icon == PlayerIcon::RepeatOne) stroke({{10.5, 11.}, {12., 10.}, {12., 14.}});
        break;
    case PlayerIcon::Shuffle:
        stroke({{3, 6}, {7, 6}, {9, 8}});
        stroke({{14, 15}, {17, 18}, {21, 18}});
        stroke({{3, 18}, {7, 18}, {17, 6}, {21, 6}});
        stroke({{18, 3}, {21, 6}, {18, 9}});
        stroke({{18, 15}, {21, 18}, {18, 21}});
        break;
    case PlayerIcon::Search:
        circle({10.5, 10.5}, 6., false);
        stroke({{15, 15}, {20, 20}});
        break;
    case PlayerIcon::Mute:
    case PlayerIcon::Volume:
        fill({{3, 9}, {7, 9}, {12, 5}, {12, 19}, {7, 15}, {3, 15}});
        if (icon == PlayerIcon::Volume) {
            painter.setPen(line);
            painter.setBrush(Qt::NoBrush);
            painter.drawArc(QRectF(8, 7, 10, 10), -49 * 16, 98 * 16);
            painter.drawArc(QRectF(4, 4, 17, 16), -52 * 16, 104 * 16);
        } else {
            stroke({{16, 10}, {20, 14}});
            stroke({{20, 10}, {16, 14}});
        }
        break;
    case PlayerIcon::Previous:
        fill({{17, 5}, {8, 12}, {17, 19}});
        fill({{5, 5}, {7, 5}, {7, 19}, {5, 19}});
        break;
    case PlayerIcon::Next:
        fill({{7, 5}, {16, 12}, {7, 19}});
        fill({{17, 5}, {19, 5}, {19, 19}, {17, 19}});
        break;
    case PlayerIcon::Play: fill({{8, 4}, {20, 12}, {8, 20}}); break;
    case PlayerIcon::Pause:
        fill({{6, 5}, {10, 5}, {10, 19}, {6, 19}});
        fill({{14, 5}, {18, 5}, {18, 19}, {14, 19}});
        break;
    case PlayerIcon::Left: fill({{16, 4}, {5, 12}, {16, 20}}); break;
    case PlayerIcon::Right: fill({{8, 4}, {19, 12}, {8, 20}}); break;
    case PlayerIcon::Drawer:
        for (int y : {7, 12, 17}) stroke({{4., double(y)}, {20., double(y)}});
        break;
    case PlayerIcon::Albums:
        painter.setPen(line);
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(3., 3., 18., 18.), 2., 2.);
        stroke({{7., 7.}, {7., 17.}});
        stroke({{11., 7.}, {11., 17.}});
        stroke({{15., 7.}, {17., 17.}});
        break;
    case PlayerIcon::Songs:
        stroke({{8, 17}, {8, 6}, {20, 4}, {20, 15}});
        circle({5.8, 17.6}, 2.4, false);
        circle({17.8, 15.6}, 2.4, false);
        break;
    case PlayerIcon::Artists: {
        circle({12, 7.5}, 3.3, true);
        QPainterPath shoulders;
        shoulders.moveTo(4.5, 20);
        shoulders.quadTo(4.5, 13, 12, 13);
        shoulders.quadTo(19.5, 13, 19.5, 20);
        painter.fillPath(shoulders, color);
        break;
    }
    case PlayerIcon::Playlist:
        stroke({{3, 6}, {14, 6}});
        stroke({{3, 11}, {13, 11}});
        stroke({{3, 16}, {11, 16}});
        stroke({{20, 15}, {20, 6}});
        circle({17.5, 16.1}, 2.4, false);
        break;
    case PlayerIcon::More:
        for (int y : {5, 12, 19}) circle({12., double(y)}, 1.7, true);
        break;
    case PlayerIcon::Settings: {
        circle({12, 12}, 5.7, false);
        for (int i = 0; i < 8; ++i) {
            painter.save();
            painter.translate(12, 12);
            painter.rotate(i * 45.);
            painter.fillRect(QRectF(-1.3, -9.4, 2.6, 3.4), color);
            painter.restore();
        }
        break;
    }
    case PlayerIcon::Favourite:
    case PlayerIcon::FavouriteFilled: {
        QPainterPath heart;
        heart.moveTo(12, 20);
        heart.cubicTo(9, 17.1, 4, 13.9, 4, 8.9);
        heart.cubicTo(4, 4.9, 9.2, 4, 12, 7.5);
        heart.cubicTo(14.8, 4, 20, 4.9, 20, 8.9);
        heart.cubicTo(20, 13.9, 15, 17.1, 12, 20);
        painter.setPen(line);
        painter.setBrush(icon == PlayerIcon::FavouriteFilled ? QBrush(color) : Qt::NoBrush);
        painter.drawPath(heart);
        break;
    }
    case PlayerIcon::Close:
        stroke({{6, 6}, {18, 18}});
        stroke({{18, 6}, {6, 18}});
        break;
    case PlayerIcon::Stop: painter.fillRect(QRectF(6, 6, 12, 12), color); break;
    case PlayerIcon::SaveDisk: {
        QPainterPath disk;
        disk.moveTo(4, 4);
        disk.lineTo(16.5, 4);
        disk.lineTo(20, 7.5);
        disk.lineTo(20, 20);
        disk.lineTo(4, 20);
        disk.closeSubpath();
        painter.setPen(line);
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(disk);
        stroke({{7.5, 4}, {7.5, 9.5}, {15, 9.5}, {15, 4}});
        stroke({{7, 20}, {7, 13.5}, {17, 13.5}, {17, 20}});
        break;
    }
    case PlayerIcon::Calendar: {
        painter.setPen(line);
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(3.5, 5.5, 17., 15.), 2., 2.);
        stroke({{3.5, 10.}, {20.5, 10.}});
        stroke({{8., 3.}, {8., 7.}});
        stroke({{16., 3.}, {16., 7.}});
        for (double x : {7.5, 12., 16.5}) {
            circle({x, 14.}, 1., true);
            circle({x, 17.5}, 1., true);
        }
        break;
    }
    case PlayerIcon::Equalizer: {
        const struct { double x; double y; } sliders[]{{6., 15.}, {12., 9.}, {18., 13.}};
        for (const auto &s : sliders) {
            stroke({{s.x, 4.}, {s.x, s.y - 2.6}});
            stroke({{s.x, s.y + 2.6}, {s.x, 20.}});
            circle({s.x, s.y}, 2.1, false);
        }
        break;
    }
    case PlayerIcon::Font: {
        stroke({{5., 19.}, {12., 4.5}, {19., 19.}});
        stroke({{7.8, 13.8}, {16.2, 13.8}});
        break;
    }
    case PlayerIcon::Folder: {
        QPainterPath path;
        path.moveTo(3.5, 7.);
        path.lineTo(9.2, 7.);
        path.lineTo(11., 9.2);
        path.lineTo(20.5, 9.2);
        path.lineTo(20.5, 19.);
        path.lineTo(3.5, 19.);
        path.closeSubpath();
        painter.setPen(line);
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
        break;
    }
    case PlayerIcon::Server: {
        painter.setPen(line);
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(4., 4.5, 16., 6.), 1.8, 1.8);
        painter.drawRoundedRect(QRectF(4., 13.5, 16., 6.), 1.8, 1.8);
        circle({7.5, 7.5}, 0.9, true);
        circle({7.5, 16.5}, 0.9, true);
        stroke({{11.5, 7.5}, {16.8, 7.5}});
        stroke({{11.5, 16.5}, {16.8, 16.5}});
        break;
    }
    case PlayerIcon::Cloud: {
        QPainterPath path;
        path.moveTo(7.2, 18.);
        path.lineTo(17.4, 18.);
        path.cubicTo(19.9, 18., 21., 16.2, 21., 14.3);
        path.cubicTo(21., 12.4, 19.6, 10.9, 17.7, 10.7);
        path.cubicTo(17.1, 7.6, 14.6, 5.5, 11.5, 5.5);
        path.cubicTo(8.3, 5.5, 5.8, 7.9, 5.6, 11.);
        path.cubicTo(3.9, 11.5, 3., 12.9, 3., 14.6);
        path.cubicTo(3., 16.5, 4.7, 18., 7.2, 18.);
        painter.setPen(line);
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
        break;
    }
    case PlayerIcon::Wifi: {
        painter.setPen(line);
        painter.setBrush(Qt::NoBrush);
        painter.drawArc(QRectF(3.5, 6., 17., 17.), 45 * 16, 90 * 16);
        painter.drawArc(QRectF(6.8, 9.5, 10.4, 10.4), 45 * 16, 90 * 16);
        painter.drawArc(QRectF(9.8, 12.8, 4.4, 4.4), 45 * 16, 90 * 16);
        circle({12., 18.2}, 1.1, true);
        break;
    }
    case PlayerIcon::GroupAlbum:
        circle({12., 12.}, 8.5, false);
        circle({12., 12.}, 2.5, false);
        break;
    case PlayerIcon::ListOrder:
        stroke({{8., 6.}, {20., 6.}});
        stroke({{8., 12.}, {20., 12.}});
        stroke({{8., 18.}, {20., 18.}});
        circle({4., 6.}, 1.0, true);
        circle({4., 12.}, 1.0, true);
        circle({4., 18.}, 1.0, true);
        break;
    case PlayerIcon::SortDesc:
        stroke({{3.5, 16.}, {7., 19.5}, {10.5, 16.}});
        stroke({{7., 19.5}, {7., 4.5}});
        stroke({{11.5, 5.}, {20.5, 5.}});
        stroke({{11.5, 9.}, {18., 9.}});
        stroke({{11.5, 13.}, {15.5, 13.}});
        break;
    case PlayerIcon::SortAsc:
        stroke({{3.5, 8.}, {7., 4.5}, {10.5, 8.}});
        stroke({{7., 4.5}, {7., 19.5}});
        stroke({{11.5, 11.}, {15.5, 11.}});
        stroke({{11.5, 15.}, {18., 15.}});
        stroke({{11.5, 19.}, {20.5, 19.}});
        break;
    case PlayerIcon::SortAlpha:
        stroke({{3.5, 16.}, {7., 19.5}, {10.5, 16.}});
        stroke({{7., 19.5}, {7., 4.5}});
        stroke({{14.5, 10.5}, {17.5, 4.5}, {20.5, 10.5}});
        stroke({{15.5, 8.5}, {19.5, 8.5}});
        stroke({{14.5, 14.}, {20.5, 14.}, {14.5, 19.5}, {20.5, 19.5}});
        break;
    case PlayerIcon::Check:
        stroke({{5., 12.5}, {9.8, 17.3}, {19., 7.}});
        break;
    case PlayerIcon::ExitFullscreen:
        stroke({{9., 4.}, {9., 9.}, {4., 9.}});
        stroke({{15., 4.}, {15., 9.}, {20., 9.}});
        stroke({{9., 20.}, {9., 15.}, {4., 15.}});
        stroke({{15., 20.}, {15., 15.}, {20., 15.}});
        break;
    }
    painter.restore();
}

class PlayerIconEngine final : public QIconEngine {
public:
    PlayerIconEngine(PlayerIcon icon, bool active) : m_icon(icon), m_active(active) {}
    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State) override {
        drawIconVector(*painter, m_icon, colorFor(mode), QRectF(rect));
    }
    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override {
        const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
        const QSize physical(qMax(1, qRound(size.width() * dpr)), qMax(1, qRound(size.height() * dpr)));
        QPixmap pm(physical);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter painter(&pm);
        paint(&painter, QRect(QPoint(0, 0), size), mode, state);
        return pm;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state, qreal scale) override {
        const qreal dpr = scale > 0.0 ? scale : (qApp ? qApp->devicePixelRatio() : 1.0);
        const QSize physical(qMax(1, size.width()), qMax(1, size.height()));
        QPixmap pm(physical);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter painter(&pm);
        paint(&painter, QRect(QPoint(0, 0), QSize(qMax(1, qRound(physical.width() / dpr)),
                                                  qMax(1, qRound(physical.height() / dpr)))),
              mode, state);
        return pm;
    }
#endif
    void virtual_hook(int id, void *data) override {
        if (id == QIconEngine::IsNullHook) {
            *static_cast<bool *>(data) = false;
            return;
        }
        QIconEngine::virtual_hook(id, data);
    }
    QIconEngine *clone() const override { return new PlayerIconEngine(m_icon, m_active); }
private:
    QColor colorFor(QIcon::Mode mode) const {
        if (mode == QIcon::Disabled) return QColor("#565962");
        if (!m_active) return QColor("#999daa");
        return m_icon == PlayerIcon::FavouriteFilled ? QColor(Qt::white) : QColor("#f2f4fb");
    }
    PlayerIcon m_icon;
    bool m_active;
};
}

QIcon playerIcon(PlayerIcon icon, bool active) {
    static QHash<int, QIcon> icons;
    const int key = 2 * int(icon) + (active ? 1 : 0);
    if (const auto found = icons.constFind(key); found != icons.cend()) return *found;
    QIcon result(new PlayerIconEngine(icon, active));
    icons.insert(key, result);
    return result;
}
} // namespace PiTunes
