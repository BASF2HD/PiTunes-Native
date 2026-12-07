#pragma once

#include <QImage>
#include <QJsonObject>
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
        bool overlay = false;
        float brightness = 1.f;
        bool depthTest = false;
        float leftZ = 0.5f;
        float rightZ = 0.5f;
    };
    struct Counters {
        int draws = 0;
        int textures = 0;
        qint64 textureBytes = 0;
    };
    D3dShelf();
    ~D3dShelf();
    bool open(quintptr window, QSize pixels, bool allowEx);
    bool draw(const QVector<Card> &cards, const QVector<QImage> &art, Counters &counters);
    void close();
    QString backend, adapter, failure;
    QJsonObject capabilities;
private:
    struct Data;
    std::unique_ptr<Data> d;
};
