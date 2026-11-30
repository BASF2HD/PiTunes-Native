#pragma once

#include <QImage>
#include <QPolygonF>
#include <QSize>
#include <QString>
#include <QVector>
#include <memory>

class D3dShelf {
public:
    struct Card {
        int art;
        QPolygonF face, reflection;
    };
    struct Counters {
        int draws = 0;
        int textures = 0;
    };
    D3dShelf();
    ~D3dShelf();
    bool open(quintptr window, QSize pixels, bool allowEx);
    bool draw(const QVector<Card> &cards, const QVector<QImage> &art, Counters &counters);
    void close();
    QString backend, adapter, failure;
private:
    struct Data;
    std::unique_ptr<Data> d;
};
