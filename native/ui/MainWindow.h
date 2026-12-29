#pragma once
#include "coverflow/CoverFlowWidget.h"
#include <QLabel>
#include <QHash>
#include <QLineEdit>
#include <QMainWindow>
#include <QPointer>
#include <QPushButton>
#include <QSlider>
#include <QToolButton>
#include <QQueue>
#include <QSet>

class QHBoxLayout;
class QJsonArray;
class QListWidget;
class QMenu;
namespace PiTunes {
class TrackDrawer;
class PerformanceMonitor;
class MediaInfoPanel;
class TouchKeyboard;
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QUrl api, bool demo = false, bool reduced = false,
                        ApiClient::LocalDispatch local = {}, bool startFullView = false);
    void reloadStandaloneLibrary();
    void reloadRadioIfVisible();
    CoverFlowWidget *coverFlow() const { return m_flow; }
    bool isFullViewMode() const { return m_fullViewMode; }
    void setFullViewMode(bool enabled);
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
private:
    void refreshPlayer();
    void applyPlayerState(const QJsonObject &object);
    void command(const QString &path, const QJsonObject &body = {});
    void sendNextCommand();
    void showAlbum(int row, bool play = false);
    bool playShelfTrack(const Track &track);
    void showAlbumTracks(Album album, bool play);
    void showTracks(const QString &title, const QVector<Track> &tracks, const QString &albumId = {}, const QString &year = {});
    void closeTrackDrawer();
    void showCollection(QString title, QString path, QString key, QString filterPrefix, QString sort = {});
    void buildBrowseMenus(QHBoxLayout *navigation, QWidget *root);
    void applyAnimationMode(AnimationMode mode);
    void openBrowseMenu(QToolButton *button);
    void requestBrowseMenuCount(QMenu *menu, QLabel *label);
    void selectBrowseTab(const QString &name);
    void browseArtistShelf();
    void browsePlaylistShelf();
    void browseRadio(const QJsonObject &activeStation = {});
    void browseAlbums(const QString &filter, const QString &sort);
    void browseSongs();
    void showRadio();
    void setMessage(const QString &message);
    void selectAlbumOnStrip(int row);
    void syncAlbumStrip();
    void focusInitialPlaybackAlbum();
    int playingAlbumRow() const;
    int returnAlbumRow() const;
    void scheduleReturnToPlayback();
    void watchBrowsePopup(QMenu *menu);
    void placeOverlays();
    void updateSearchResults();
    void syncSearchSelection(int row);
    void refreshFavourites();
    void refreshNavidromeStatus();
    void reloadCurrentShelf();
    void updateFavouriteHearts();
    void syncCaptionHeart();
#ifdef Q_OS_MACOS
    void preparePlaybackForCover();
    void schedulePlaybackPreparation(const QJsonObject &candidate);
#endif
    QPair<QString, bool> captionFavouriteSubject() const;
    void toggleFavourite(const QString &id, bool album);
    void showCaptionActions();
    void showSubjectActions(const QPoint &anchor, const Album &album, const Track &track,
                            const QVector<Track> &list = {}, int row = -1, const Album &detailsAlbum = {});
    void showMediaInfo(const Album &album, const Track &track, int row);
    void closeMediaInfo();
    void choosePlaylist(const QJsonArray &ids);
    void createPlaylist(const QJsonArray &ids);
    void appendToPlaylist(const QString &id, const QJsonArray &tracks, int row);
    void saveWindowsSession() const;
    void restoreWindowsSession();
    ApiClient *m_api;
    LibraryModel *m_library;
    ArtworkCache *m_artwork;
    CoverFlowWidget *m_flow;
    QPointer<TrackDrawer> m_trackDrawer;
    QPointer<MediaInfoPanel> m_infoPanel;
    QHash<QToolButton *, QMenu *> m_browseMenus;
    QPointer<QNetworkReply> m_browseCountReply;
    QPointer<QToolButton> m_pressedBrowseTab;
    QString m_drawerAlbumId, m_lastPlaybackError;
    QLabel *m_message, *m_time;
    QToolButton *m_play, *m_repeat, *m_shuffle, *m_volumeButton, *m_mute;
    QToolButton *m_fsPlay = nullptr;
    QToolButton *m_captionActions;
    QToolButton *m_captionHeart;
    QToolButton *m_fullView;
    QToolButton *m_searchToggle;
    QFrame *m_searchPanel, *m_transportPanel, *m_fsTransport = nullptr, *m_messagePopup;
    QWidget *m_bootSplash = nullptr;
    QLineEdit *m_searchInput = nullptr;
    QLabel *m_searchMeta = nullptr;
    QListWidget *m_searchResultsList = nullptr;
    TouchKeyboard *m_searchKeyboard = nullptr;
    PerformanceMonitor *m_monitor;
    bool m_forceReducedMotion = false;
    QSlider *m_seek, *m_volume, *m_albumStrip;
    int m_volumeBeforeMute = 100;
    QTimer m_poll, m_searchDelay, m_snapBack;
#ifdef Q_OS_MACOS
    QTimer m_preparePlayback;
    QJsonObject m_playbackCandidate;
#endif
    PlayerState m_player;
    bool m_demo = false, m_pollPending = false, m_commandPending = false;
    bool m_kioskFullscreen = false, m_fullViewMode = false;
    bool m_initialAlbumFocused = false;
    bool m_searchResults = false, m_favouritesReady = false, m_favouritesLoading = false;
    QString m_activeBrowse = "Albums";
    QString m_artistFilter;
    QString m_albumScope, m_albumSort = "year-desc";
    QString m_librarySource = "all";
    bool m_navidromeConfigured = false;
    QString m_songScope = "all", m_songSort, m_artistSort = "year-desc", m_playlistSort;
    bool m_songGroupByAlbum = false;
    QJsonObject m_activeRadioStation;
    QString m_currentPlaylistId;
    QSet<QString> m_albumFavourites, m_trackFavourites, m_pendingFavourites;
    int m_pendingAlbumRow = -1;
    QString m_restoreAlbumId;
    int m_restoreRow = -1;
    QString m_restoreTrackFile;
    double m_restoreTrackElapsed = 0.;
    quint64 m_playerGeneration = 0, m_drawerGeneration = 0, m_favouritesRevision = 0;
    quint64 m_pendingInspection = 0, m_browseCountGeneration = 0;
    struct Command { QString path; QJsonObject body; };
    QQueue<Command> m_commands;
};
}
