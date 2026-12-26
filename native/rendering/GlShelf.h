#pragma once

#include <QImage>
#include <QJsonObject>
#include <QPolygonF>
#include <QSize>
#include <QString>
#include <QVector>
#include <memory>

class QOpenGLContext;

namespace PiTunes {

class GlShelf {
public:
    struct Card {
        int art = 0;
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

    GlShelf();
    ~GlShelf();

    bool initialize(QOpenGLContext *context, const QJsonObject &systemCaps);
    bool draw(QSize viewportPixels, const QVector<Card> &cards,
              const QVector<QImage> &art, Counters &counters);
    void release();
    bool ready() const;

    static qint64 recommendedTextureBudgetBytes(const QJsonObject &systemCaps);

    QString backend, adapter, failure;
    QJsonObject capabilities;

private:
    struct Data;
    std::unique_ptr<Data> d;
};

} // namespace PiTunes
