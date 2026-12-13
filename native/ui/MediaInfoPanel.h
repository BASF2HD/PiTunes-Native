#pragma once

#include "FrostedSurface.h"
#include "models/Domain.h"

class QGridLayout;
class QLabel;

namespace PiTunes {
class MediaInfoPanel : public FrostedPanel {
    Q_OBJECT
public:
    MediaInfoPanel(CoverFlowWidget *stage, const QString &eyebrow, const QString &title);
    void setTrack(const Track &track, int row);
    void setAlbum(const Album &album, const QVector<Track> *tracks = nullptr);
    void setPlayback(const PlayerState &state);

signals:
    void dismissRequested();

protected:
    void keyPressEvent(QKeyEvent *event) override;

private:
    void setRows(const QVector<QPair<QString, QString>> &rows);
    QGridLayout *m_fields;
    QLabel *m_nowPlaying;
    bool m_albumDetails = false;
};
} // namespace PiTunes
