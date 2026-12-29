#include "MainWindow.h"
#include "SettingsDialog.h"
#include "PerformanceMonitor.h"
#include "TouchKeyboard.h"
#include "TrackDrawer.h"
#include "PlayerIcons.h"
#include "SmoothControls.h"
#include "FrostedSurface.h"
#include "MediaInfoPanel.h"
#include "RadioDialog.h"
#include "boot/BootSplashLayout.h"
#include "rendering/HardwareCapabilities.h"
#include <QActionGroup>
#include <QApplication>
#include <QComboBox>
#include <QStyle>
#include <QStyleOption>
#include <algorithm>
#include <limits>
#include <QSignalBlocker>
#include <QWidgetAction>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QFile>
#include <QInputDialog>
#include <QJsonArray>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QPainter>
#include <QPainterPath>
#include <QStandardItemModel>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <QCloseEvent>
#include <QScroller>
#include <QSettings>
#include <QShortcut>
#include <QStyleOptionSlider>

namespace PiTunes {
namespace {
constexpr int transportHeight = 35;
constexpr int browseHeight = 40;
constexpr int footerHeight = transportHeight + browseHeight;
constexpr int headerControlSize = 24;

int playerArtworkBudgetMiB() {
    return recommendedArtworkBudgetMiB(systemCapabilities());
}

int playerArtworkTierPx() {
    return recommendedArtworkTierPx(systemCapabilities());
}

QString albumTracksPath(const QString &id) {
    const auto decoded = QUrl::fromPercentEncoding(id.toUtf8());
    return "/api/library/album/" + QString::fromUtf8(QUrl::toPercentEncoding(decoded)) + "/tracks";
}

QJsonObject albumBrowseContext(const LibraryModel &library, const QString &source) {
    QJsonObject context{{"mode", "album"}, {"albumBrowseSort", library.sortMode()}, {"librarySource", source}};
    const auto filter = library.filter();
    context["albumFilter"] = filter;
    if (library.searching()) {
        QJsonArray albums;
        for (int row = 0; row < library.rowCount(); ++row) {
            const auto *entry = library.entry(row);
            if (entry->kind == CoverEntry::AlbumCover) albums.append(entry->face.id);
        }
        context["albumIds"] = albums;
    }
    for (const auto &entry : {qMakePair(QString("artist"), QString("selectedArtist")),
                              qMakePair(QString("composer"), QString("selectedComposer")),
                              qMakePair(QString("year"), QString("selectedYear")),
                              qMakePair(QString("genre"), QString("selectedGenre"))}) {
        if (!filter.startsWith(entry.first + ':')) continue;
        context["mode"] = entry.first;
        context[entry.second] = filter.mid(entry.first.size() + 1);
        return context;
    }
    if (filter == "favourite") context["albumBrowseScope"] = filter;
    else if (filter == "toprated") context["mode"] = "rating";
    return context;
}

class BootSplashOverlay final : public QWidget {
public:
    explicit BootSplashOverlay(QWidget *parent = nullptr) : QWidget(parent) {
        setObjectName("bootSplashOverlay");
        setAttribute(Qt::WA_OpaquePaintEvent);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
        m_logo = QImage(":/brand/logo.png");
    }

    int progress() const { return m_percent; }

    void advanceTo(int percent) {
        const int clamped = qBound(0, percent, 100);
        if (clamped <= m_percent) return;
        m_percent = clamped;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.fillRect(rect(), Qt::black);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const auto layout = BootSplash::computeLayout(width(), height());
        if (!m_logo.isNull()) {
            painter.drawImage(QRect(layout.logoX, layout.logoY, layout.logoW, layout.logoH), m_logo);
        }
        const QRectF track(layout.barX, layout.barY, layout.barW, layout.barH);
        const qreal radius = layout.barH * 0.5;
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(BootSplash::kTrackRgb, BootSplash::kTrackRgb, BootSplash::kTrackRgb));
        painter.drawRoundedRect(track, radius, radius);
        if (m_percent > 0) {
            const qreal fillW = qMax(qreal(layout.barH), track.width() * (m_percent / 100.0));
            painter.setBrush(Qt::white);
            painter.drawRoundedRect(QRectF(track.left(), track.top(), fillW, track.height()), radius, radius);
        }
    }

private:
    QImage m_logo;
    int m_percent = 85;
};

class MenuRowButton final : public QPushButton {
public:
    using QPushButton::QPushButton;
    QSize sizeHint() const override {
        const QSize hint = layout() ? layout()->sizeHint() : QPushButton::sizeHint();
        return QSize(hint.width(), qMax(34, hint.height()));
    }
    QSize minimumSizeHint() const override {
        const QSize hint = layout() ? layout()->minimumSize() : QPushButton::minimumSizeHint();
        return QSize(hint.width(), qMax(34, hint.height()));
    }
};

class BrowseButton : public QToolButton {
public:
    using QToolButton::QToolButton;
protected:
    void paintEvent(QPaintEvent *event) override {
        QToolButton::paintEvent(event);
        if (!property("activeBrowse").toBool()) return;
        QPainter painter(this);
        const int inset = width() / 10;
        painter.fillRect(inset, height() - 2, width() - 2 * inset, 2, QColor("#e0e3ee"));
    }
};

class RoundPlayButton : public QToolButton {
public:
    using QToolButton::QToolButton;
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF circle = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
        const bool hot = underMouse() || hasFocus();
        QLinearGradient fill(circle.topLeft(), circle.bottomLeft());
        fill.setColorAt(0.0, hot ? QColor("#3c4152") : QColor("#373942"));
        fill.setColorAt(1.0, hot ? QColor("#2a2e3b") : QColor("#20222a"));
        painter.setBrush(fill);
        painter.setPen(QPen(hot ? QColor("#b5bac8") : QColor("#686b78"), 1.0));
        painter.drawEllipse(circle);
        const QSize sz = iconSize();
        const QRect iconRect((width() - sz.width()) / 2, (height() - sz.height()) / 2, sz.width(), sz.height());
        icon().paint(&painter, iconRect, Qt::AlignCenter, isEnabled() ? QIcon::Normal : QIcon::Disabled);
    }
};

class AlbumRailButton : public QToolButton {
public:
    AlbumRailButton(bool roundRight, QWidget *parent = nullptr)
        : QToolButton(parent), m_roundRight(roundRight) {
        setFocusPolicy(Qt::TabFocus);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF bounds(rect());
        const qreal r = qMin(bounds.height() * 0.5, bounds.width());
        QPainterPath pill;
        if (m_roundRight) {
            pill.moveTo(bounds.left(), bounds.top());
            pill.lineTo(bounds.right() - r, bounds.top());
            pill.arcTo(QRectF(bounds.right() - 2.0 * r, bounds.top(), 2.0 * r, bounds.height()), 90.0, -180.0);
            pill.lineTo(bounds.left(), bounds.bottom());
            pill.closeSubpath();
        } else {
            pill.moveTo(bounds.right(), bounds.top());
            pill.lineTo(bounds.left() + r, bounds.top());
            pill.arcTo(QRectF(bounds.left(), bounds.top(), 2.0 * r, bounds.height()), 90.0, 180.0);
            pill.lineTo(bounds.right(), bounds.bottom());
            pill.closeSubpath();
        }
        const bool pressed = isDown();
        const bool hovered = underMouse();
        const bool focused = hasFocus();
        if (pressed) {
            painter.fillPath(pill, QColor(235, 242, 255, 145));
        } else if (hovered) {
            painter.fillPath(pill, QColor(230, 235, 248, 68));
        } else if (focused) {
            painter.fillPath(pill, QColor(230, 235, 248, 45));
        }
        const QSize sz = iconSize();
        const int nudge = pressed ? (m_roundRight ? 1 : -1) : 0;
        const QRect iconRect((width() - sz.width()) / 2 + nudge, (height() - sz.height()) / 2, sz.width(), sz.height());
        icon().paint(&painter, iconRect, Qt::AlignCenter, isEnabled() ? QIcon::Normal : QIcon::Disabled);
    }

private:
    bool m_roundRight = false;
};

class PositionSlider : public QSlider {
public:
    explicit PositionSlider(QWidget *parent) : QSlider(Qt::Horizontal, parent) {}
    std::function<void()> grooveClicked;

protected:
    void mousePressEvent(QMouseEvent *event) override {
        QStyleOptionSlider option;
        initStyleOption(&option);
        const auto handle = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
        if (event->button() == Qt::LeftButton && !handle.contains(event->pos())) {
            const auto groove = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
            const int span = groove.width() - handle.width();
            if (span > 0) {
                const int position = qBound(0, event->x() - groove.left() - handle.width() / 2, span);
                setValue(QStyle::sliderValueFromPosition(minimum(), maximum(), position, span, option.upsideDown));
                event->accept();
                if (grooveClicked) grooveClicked();
                return;
            }
        }
        QSlider::mousePressEvent(event);
    }
};

class RoundCloseButton : public QToolButton {
public:
    using QToolButton::QToolButton;

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF circle = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        const bool hot = underMouse() || hasFocus();
        painter.setBrush(hot ? QColor(225, 232, 245, 49) : QColor(10, 12, 20, 94));
        painter.setPen(QPen(QColor(225, 232, 245, 58), 1.0));
        painter.drawEllipse(circle);
        const QSize sz = iconSize();
        const QRect iconRect((width() - sz.width()) / 2, (height() - sz.height()) / 2, sz.width(), sz.height());
        icon().paint(&painter, iconRect, Qt::AlignCenter, isEnabled() ? QIcon::Normal : QIcon::Disabled);
    }
};

class AlbumRailFrame : public QFrame {
public:
    explicit AlbumRailFrame(QWidget *parent = nullptr) : QFrame(parent) {
        setFrameShape(QFrame::NoFrame);
        setContentsMargins(1, 1, 1, 1);
        setStyleSheet("QFrame#albumRail { background: transparent; border: 0; }");
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF pill = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        const qreal radius = qMin(pill.width(), pill.height()) * 0.5;
        QLinearGradient fill(pill.topLeft(), pill.bottomLeft());
        fill.setColorAt(0.0, QColor(255, 255, 255, 44));
        fill.setColorAt(0.48, QColor(255, 255, 255, 13));
        fill.setColorAt(1.0, QColor(255, 255, 255, 28));
        painter.setBrush(fill);
        painter.setPen(QPen(QColor(225, 232, 245, 68), 1.0));
        painter.drawRoundedRect(pill, radius, radius);
    }
};

class AlbumStrip : public PositionSlider {
public:
    using PositionSlider::PositionSlider;

protected:
    void resizeEvent(QResizeEvent *event) override {
        QSlider::resizeEvent(event);
        const int width = qBound(38, this->width() * 3 / 20, 180);
        if (width == m_thumbWidth) return;
        m_thumbWidth = width;
        setStyleSheet(QString(
            "QSlider { background: transparent; }"
            "QSlider::groove:horizontal { height: 12px; background: transparent; "
            "border-left: 1px solid transparent; border-right: 1px solid transparent; }"
            "QSlider::handle:horizontal { width: %1px; margin: 0; border: 1px solid transparent; "
            "background: transparent; }").arg(width));
    }

    void paintEvent(QPaintEvent *) override {
        QStyleOptionSlider option;
        initStyleOption(&option);
        const QRect groove = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
        QPainter painter(this);
        if (groove.isValid()) {
            const QColor guide(210, 218, 235, 52);
            painter.fillRect(groove.left(), groove.top(), 1, groove.height(), guide);
            painter.fillRect(groove.right(), groove.top(), 1, groove.height(), guide);
        }
        if (handle.isValid()) {
            painter.setRenderHint(QPainter::Antialiasing, true);
            const QRectF thumb = QRectF(handle).adjusted(0.5, 0.5, -0.5, -0.5);
            const qreal radius = qMin(thumb.width(), thumb.height()) * 0.5;
            QLinearGradient fill(thumb.topLeft(), thumb.bottomLeft());
            fill.setColorAt(0.0, QColor("#5b5f65"));
            fill.setColorAt(0.23, QColor("#222429"));
            fill.setColorAt(0.56, QColor("#07080a"));
            fill.setColorAt(1.0, QColor("#181a1f"));
            painter.setBrush(fill);
            painter.setPen(QPen(QColor(225, 232, 245, 145), 1.0));
            painter.drawRoundedRect(thumb, radius, radius);
        }
    }

private:
    int m_thumbWidth = 0;
};
}

MainWindow::MainWindow(QUrl api, bool demo, bool reduced, ApiClient::LocalDispatch local, bool startFullView)
    : m_demo(demo), m_kioskFullscreen(startFullView) {
    m_forceReducedMotion = reduced;
    setWindowTitle("PiTunes Native"); setWindowIcon(QIcon(":/brand/icon.png")); resize(1100, 720);
    m_api = new ApiClient(std::move(api), this);
    m_api->setLocalDispatch(std::move(local));
    m_library = new LibraryModel(m_api, this);
    QSettings preferences;
    const int defaultMode = preferences.value("native/reducedMotion", false).toBool()
        ? int(AnimationMode::Off) : int(AnimationMode::Full);
    const int savedMode = preferences.value("native/animationMode", defaultMode).toInt();
    const auto mode = reduced || savedMode == int(AnimationMode::Off) ? AnimationMode::Off : AnimationMode::Full;
    if (savedMode == 1) preferences.setValue("native/animationMode", int(AnimationMode::Full));
    m_artwork = new ArtworkCache(m_api, playerArtworkBudgetMiB(), this, playerArtworkTierPx());
    m_flow = new CoverFlowWidget(m_library, m_artwork, this);
    m_flow->setAnimationMode(mode);
    m_flow->setFrameRate(preferences.value("native/animationFrameRate", 0).toInt());
    m_monitor = new PerformanceMonitor(m_flow, m_flow);
    m_flow->installEventFilter(this);
    const CaptionFontSizes defaults;
    const int savedTitle = preferences.value("native/captionTitleSize", defaults.title).toInt();
    const int savedArtist = preferences.value("native/captionArtistSize", defaults.artist).toInt();
    const int savedAlbum = preferences.value("native/captionAlbumSize", defaults.album).toInt();
    const QString savedFontMode = preferences.value("native/captionFontMode").toString();
    const bool autoFont = savedFontMode == "auto" ||
        (savedFontMode.isEmpty() && savedTitle == defaults.title && savedArtist == defaults.artist && savedAlbum == defaults.album);
    m_flow->setCaptionFontSizes({savedTitle, savedArtist, savedAlbum, autoFont});
    auto *root = new QWidget(this); auto *layout = new QVBoxLayout(root);
    layout->setContentsMargins(20, 9, 20, 10); layout->setSpacing(2); setCentralWidget(root);
    root->setStyleSheet(
        "QToolButton { background: transparent; border: 1px solid transparent; color: #f4f5fa; padding: 0; outline: none; }"
        "QToolButton:hover, QToolButton:focus { color: white; background: #1a1d25; border: 1px solid #414651; border-radius: 5px; }"
        "QToolButton::menu-indicator { width: 0; }"
        "QPushButton { outline: none; }"
        "QToolButton#mainPlay { border: 0; background: transparent; }"
        "QToolButton#browseTab { border-radius: 0; border: 1px solid transparent; font-size: 8px; font-weight: 400; }"
        "QToolButton#browseTab:hover, QToolButton#browseTab:focus { background: transparent; border-color: transparent; }");
    const auto iconButton = [root](PlayerIcon icon, const QString &label, int side = 32,
                                   SmoothCircleToolButton::Style circleStyle = SmoothCircleToolButton::Style::Outlined) {
        auto *button = new SmoothCircleToolButton(circleStyle, root);
        button->setFixedSize(side, side);
        button->setIconSize(QSize(20, 20));
        button->setIcon(playerIcon(icon));
        button->setAccessibleName(label);
        button->setToolTip(label);
        return button;
    };
    const auto headerButton = [iconButton](PlayerIcon icon, const QString &label, bool outlined = false) {
        auto *button = iconButton(icon, label, headerControlSize,
            outlined ? SmoothCircleToolButton::Style::Outlined : SmoothCircleToolButton::Style::HoverOnly);
        button->setIconSize(QSize(15, 15));
        button->setObjectName(outlined ? "headerCircle" : "headerIcon");
        return button;
    };
    auto *header = new QHBoxLayout;
    auto *leftHeader = new QHBoxLayout;
    auto *rightHeader = new QHBoxLayout;
    header->setSpacing(6);
    leftHeader->setSpacing(6);
    rightHeader->setSpacing(6);
    layout->addLayout(header);
    leftHeader->addStretch(1);
    header->addLayout(leftHeader, 1);
    m_repeat = headerButton(PlayerIcon::Repeat, "Repeat off");
    m_repeat->setIcon(playerIcon(PlayerIcon::Repeat, false));
    leftHeader->addWidget(m_repeat);
    connect(m_repeat, &QToolButton::clicked, this, [this] {
        const auto mode = m_player.repeatMode == "all" ? "song" : m_player.repeatMode == "song" ? "off" : "all";
        command("/api/player/options", {{"repeatMode", mode}});
    });
    m_time = new QLabel("0:00 / --:--", root);
    m_time->setMinimumWidth(72);
    m_time->setStyleSheet("font-size: 11px;");
    m_time->setAccessibleName("Playback time");
    leftHeader->addWidget(m_time);
    auto *seek = new SmoothSlider(Qt::Horizontal, root);
    seek->activeColor = QColor("#a9adba");
    seek->trackColor = QColor("#32343b");
    seek->thumbDiameter = 12;
    m_seek = seek;
    m_seek->setAccessibleName("Playback position");
    m_seek->setFixedHeight(headerControlSize);
    m_seek->setFixedWidth(120);
    m_seek->setEnabled(false);
    header->addWidget(m_seek);
    header->addLayout(rightHeader, 1);
    auto *searchToggle = headerButton(PlayerIcon::Search, "Open search", true);
    m_searchToggle = searchToggle;
    searchToggle->setCheckable(true);
    rightHeader->addWidget(searchToggle);
    m_volumeButton = headerButton(PlayerIcon::Volume, "Volume", true);
    auto *volumeMenu = new FrostedMenu(m_flow, m_volumeButton);
    auto *volumeAction = new QWidgetAction(volumeMenu);
    auto *volumePanel = new QWidget(volumeMenu);
    volumePanel->setObjectName("volumePanel");
    volumePanel->setStyleSheet("QWidget#volumePanel { background: transparent; }");
    auto *volumeLayout = new QVBoxLayout(volumePanel);
    volumeLayout->setContentsMargins(4, 4, 4, 5);
    volumeLayout->setSpacing(3);
    auto *volumeSlider = new SmoothSlider(Qt::Vertical, volumePanel);
    volumeSlider->activeColor = QColor(255, 255, 255, 242);
    volumeSlider->trackColor = QColor(255, 255, 255, 51);
    volumeSlider->thumbDiameter = 14;
    m_volume = volumeSlider;
    m_volume->setRange(0, 100);
    m_volume->setValue(100);
    m_volume->setFixedSize(36, 112);
    m_volume->setAccessibleName("Volume level");
    m_volume->setProperty("whiteTrack", true);
    volumeLayout->addWidget(m_volume, 0, Qt::AlignHCenter);
    m_mute = iconButton(PlayerIcon::Volume, "Mute");
    m_mute->setObjectName("roundControl");
    volumeLayout->addWidget(m_mute, 0, Qt::AlignHCenter);
    connect(m_mute, &QToolButton::clicked, this, [this] {
        command("/api/player/volume", {{"volume", m_player.volume > 0 ? 0 : m_volumeBeforeMute}});
    });
    volumeAction->setDefaultWidget(volumePanel);
    volumeMenu->addAction(volumeAction);
    m_volumeButton->setMenu(volumeMenu);
    m_volumeButton->setPopupMode(QToolButton::InstantPopup);
    rightHeader->addWidget(m_volumeButton);
    m_shuffle = headerButton(PlayerIcon::Shuffle, "Shuffle off");
    m_shuffle->setIcon(playerIcon(PlayerIcon::Shuffle, false));
    m_shuffle->setCheckable(true);
    rightHeader->addWidget(m_shuffle);
    rightHeader->addStretch(1);
    connect(m_shuffle, &QToolButton::clicked, this, [this] {
        command("/api/player/options", {{"shuffle", !m_player.shuffle}});
    });

    layout->addWidget(m_flow, 1);

    m_searchPanel = new FrostedPanel(m_flow, QColor(14, 16, 26, 182), 24, 6);
    m_searchPanel->setObjectName("librarySearchPanel");
    m_searchPanel->setAccessibleName("Library search");
    m_searchPanel->setStyleSheet(
        "QFrame#librarySearchPanel { background: transparent; border: 0; }");
    auto *searchLayout = new QVBoxLayout(m_searchPanel);
    searchLayout->setContentsMargins(8, 8, 8, 8);
    searchLayout->setSpacing(5);
    auto *searchBar = new QHBoxLayout;
    searchLayout->addLayout(searchBar);
    auto *search = new QLineEdit(m_searchPanel);
    m_searchInput = search;
    search->setPlaceholderText("Search albums and songs");
    search->setAccessibleName("Search library");
    search->setClearButtonEnabled(true);
    searchBar->addWidget(search, 1);
    auto *keyboardButton = new QPushButton("⌨", m_searchPanel);
    keyboardButton->setAccessibleName("Open search keyboard");
    searchBar->addWidget(keyboardButton);
    auto *closeSearch = iconButton(PlayerIcon::Close, "Close search");
    searchBar->addWidget(closeSearch);
    m_searchMeta = new QLabel(m_searchPanel);
    m_searchMeta->setObjectName("librarySearchMeta");
    m_searchMeta->setTextFormat(Qt::PlainText);
    m_searchMeta->setStyleSheet("QLabel#librarySearchMeta { color: rgba(220, 227, 242, 185); font-size: 11px; padding: 1px 4px; }");
    m_searchMeta->hide();
    searchLayout->addWidget(m_searchMeta);
    m_searchResultsList = new QListWidget(m_searchPanel);
    m_searchResultsList->setObjectName("librarySearchResults");
    m_searchResultsList->setAccessibleName("Search results");
    m_searchResultsList->setFrameShape(QFrame::NoFrame);
    m_searchResultsList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_searchResultsList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_searchResultsList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_searchResultsList->setMaximumHeight(220);
    m_searchResultsList->setStyleSheet(
        "QListWidget#librarySearchResults { background: transparent; border: 0; outline: 0; color: #f2f5fc; font-size: 12px; }"
        "QListWidget#librarySearchResults::item { padding: 6px 8px; border-radius: 6px; margin: 1px 0; }"
        "QListWidget#librarySearchResults::item:hover { background: rgba(255, 255, 255, 22); }"
        "QListWidget#librarySearchResults::item:selected { background: rgba(255, 255, 255, 42); color: #ffffff; }");
    m_searchResultsList->hide();
#ifndef Q_OS_MACOS
    QScroller::grabGesture(m_searchResultsList->viewport(), QScroller::TouchGesture);
#endif
    searchLayout->addWidget(m_searchResultsList);
    auto *keyboard = new TouchKeyboard(m_searchPanel);
    keyboard->setObjectName("searchKeyboard");
    m_searchKeyboard = keyboard;
    searchLayout->addWidget(keyboard);
    keyboard->watch(search, false);
    m_searchPanel->hide();

    m_captionActions = iconButton(PlayerIcon::More, "Album or song information actions");
    m_captionActions->setParent(m_flow);
    m_captionActions->setObjectName("roundControl");
    m_captionActions->hide();
    connect(m_captionActions, &QToolButton::clicked, this, &MainWindow::showCaptionActions);
    m_captionHeart = iconButton(PlayerIcon::Favourite, "Favourite", 30);
    m_captionHeart->setParent(m_flow);
    m_captionHeart->setObjectName("captionHeart");
    m_captionHeart->hide();
    connect(m_captionHeart, &QToolButton::clicked, this, [this] {
        const auto [id, album] = captionFavouriteSubject();
        toggleFavourite(id, album);
    });
    connect(m_flow, &CoverFlowWidget::captionChanged, this, &MainWindow::syncCaptionHeart);

    m_transportPanel = new QFrame(m_flow);
    m_transportPanel->setObjectName("transportPanel");
    m_transportPanel->setStyleSheet("QFrame#transportPanel { background: transparent; }");
    auto *footer = new QVBoxLayout(m_transportPanel);
    footer->setContentsMargins(4, 0, 4, 0);
    footer->setSpacing(0);
#ifdef Q_OS_MACOS
    if (m_api->isStandalone()) {
        m_preparePlayback.setSingleShot(true);
        m_preparePlayback.setInterval(250);
        connect(&m_preparePlayback, &QTimer::timeout, this, [this] {
            if (!m_commandPending) m_api->post("/api/player/prepare", m_playbackCandidate, [](QJsonObject, QString) {});
        });
        connect(m_flow, &CoverFlowWidget::captionChanged, this, &MainWindow::preparePlaybackForCover);
        connect(m_library, &LibraryModel::pageLoaded, this, &MainWindow::preparePlaybackForCover);
    }
#endif
    const auto centredRow = [footer, this](int maxWidth, int spacing) {
        auto *outer = new QHBoxLayout;
        outer->setSpacing(0);
        auto *row = new QWidget(m_transportPanel);
        row->setObjectName("footerRow");
        row->setStyleSheet("QWidget#footerRow { background: transparent; }");
        row->setMaximumWidth(maxWidth);
        auto *inner = new QHBoxLayout(row);
        inner->setContentsMargins(0, 0, 0, 0);
        inner->setSpacing(spacing);
        outer->addStretch(1);
        outer->addWidget(row, 1000);
        outer->addStretch(1);
        footer->addLayout(outer);
        return inner;
    };
    auto *transport = centredRow(440, 7);
    m_flow->setTransportInset(footerHeight);
    const auto stepRadio = [this](int delta) {
        const int count = m_library->rowCount();
        if (!m_library->isRadioShelf() || count <= 0) return false;
        const int target = (m_flow->currentIndex() + delta + count) % count;
        m_flow->select(target);
        syncAlbumStrip();
        showAlbum(target, true);
        return true;
    };
    auto *previous = iconButton(PlayerIcon::Previous, "Previous song", 32, SmoothCircleToolButton::Style::HoverOnly);
    previous->setObjectName("trackStep");
    connect(previous, &QToolButton::clicked, this, [this, stepRadio] {
        if (!stepRadio(-1)) command("/api/player/previous");
    });
    transport->addWidget(previous);
    m_play = new RoundPlayButton(root);
    m_play->setFixedSize(34, 34);
    m_play->setIconSize(QSize(22, 22));
    m_play->setIcon(playerIcon(PlayerIcon::Play));
    m_play->setAccessibleName("Play or pause");
    m_play->setToolTip("Play or pause");
    m_play->setObjectName("mainPlay");
    m_play->setProperty("playing", false);
    connect(m_play, &QToolButton::clicked, this, [this] {
        if (m_player.track.file.isEmpty() && m_player.queueLength == 0) showAlbum(m_flow->currentIndex(), true);
        else command(m_player.state == "play" ? "/api/player/pause" : "/api/player/play");
    });
    transport->addWidget(m_play);
    auto *next = iconButton(PlayerIcon::Next, "Next song", 32, SmoothCircleToolButton::Style::HoverOnly);
    next->setObjectName("trackStep");
    connect(next, &QToolButton::clicked, this, [this, stepRadio] {
        if (stepRadio(1)) return;
        if (m_player.state == "stop" && m_player.queueLength == 0 && m_player.track.file.isEmpty())
            showAlbum(m_flow->currentIndex(), true);
        else command("/api/player/next");
    });
    transport->addWidget(next);

    auto *albumRail = new AlbumRailFrame(m_transportPanel);
    albumRail->setObjectName("albumRail");
    albumRail->setFixedHeight(16);
    auto *rail = new QHBoxLayout(albumRail);
    rail->setContentsMargins(0, 0, 0, 0);
    rail->setSpacing(0);
    auto *coverBack = new AlbumRailButton(false, albumRail);
    coverBack->setObjectName("albumBack");
    coverBack->setIcon(playerIcon(PlayerIcon::Left));
    coverBack->setAccessibleName("Previous album");
    coverBack->setToolTip("Previous album");
    coverBack->setFixedSize(25, 14);
    coverBack->setIconSize(QSize(12, 12));
    auto *coverForward = new AlbumRailButton(true, albumRail);
    coverForward->setObjectName("albumForward");
    coverForward->setIcon(playerIcon(PlayerIcon::Right));
    coverForward->setAccessibleName("Next album");
    coverForward->setToolTip("Next album");
    coverForward->setFixedSize(25, 14);
    coverForward->setIconSize(QSize(12, 12));
    m_albumStrip = new AlbumStrip(albumRail);
    m_albumStrip->setRange(0, 0);
    m_albumStrip->setEnabled(false);
    m_albumStrip->setAccessibleName("Browse albums");
    rail->addWidget(coverBack);
    rail->addWidget(m_albumStrip, 1);
    rail->addWidget(coverForward);
    transport->addWidget(albumRail, 1);
    connect(m_albumStrip, &QSlider::valueChanged, this, &MainWindow::selectAlbumOnStrip);
    connect(coverBack, &QToolButton::clicked, this, [this] { m_albumStrip->setValue(m_albumStrip->value() - 1); });
    connect(coverForward, &QToolButton::clicked, this, [this] { m_albumStrip->setValue(m_albumStrip->value() + 1); });
    auto *drawer = iconButton(PlayerIcon::Drawer, "Open songs drawer", 32);
    connect(drawer, &QToolButton::clicked, this, [this] {
        if (m_trackDrawer) closeTrackDrawer();
        else showAlbum(m_flow->currentIndex());
    });
    transport->addWidget(drawer);

    auto *navigation = centredRow(440, 2);
    buildBrowseMenus(navigation, m_transportPanel);

    m_fsTransport = new FrostedPanel(m_flow, QColor(12, 14, 24, 155), 32, 18);
    m_fsTransport->setObjectName("fullscreenTransport");
    m_fsTransport->setStyleSheet("QFrame#fullscreenTransport { background: transparent; border: 0; }");
    auto *fsLayout = new QHBoxLayout(m_fsTransport);
    fsLayout->setContentsMargins(8, 4, 8, 4);
    fsLayout->setSpacing(6);
    auto *fsPrev = iconButton(PlayerIcon::Previous, "Full screen previous song", 32, SmoothCircleToolButton::Style::HoverOnly);
    fsPrev->setParent(m_fsTransport);
    fsPrev->setToolTip("Previous song");
    connect(fsPrev, &QToolButton::clicked, previous, &QToolButton::click);
    m_fsPlay = new RoundPlayButton(m_fsTransport);
    m_fsPlay->setFixedSize(34, 34);
    m_fsPlay->setIconSize(QSize(22, 22));
    m_fsPlay->setIcon(playerIcon(PlayerIcon::Play));
    m_fsPlay->setAccessibleName("Full screen play or pause");
    m_fsPlay->setToolTip("Play or pause");
    m_fsPlay->setObjectName("fullscreenPlay");
    m_fsPlay->setProperty("playing", false);
    connect(m_fsPlay, &QToolButton::clicked, m_play, &QToolButton::click);
    auto *fsNext = iconButton(PlayerIcon::Next, "Full screen next song", 32, SmoothCircleToolButton::Style::HoverOnly);
    fsNext->setParent(m_fsTransport);
    fsNext->setToolTip("Next song");
    connect(fsNext, &QToolButton::clicked, next, &QToolButton::click);
    fsLayout->addWidget(fsPrev);
    fsLayout->addWidget(m_fsPlay);
    fsLayout->addWidget(fsNext);
    m_fsTransport->adjustSize();
    m_fsTransport->hide();

    m_fullView = iconButton(PlayerIcon::Fullscreen, "Toggle full view", 32);
    m_fullView->setObjectName("fullViewToggle");
    m_fullView->setIconSize(QSize(18, 18));
    m_fullView->setParent(m_flow);
    const auto toggleFullView = [this] {
        const bool next = !m_fullViewMode;
        setFullViewMode(next);
        if (!m_kioskFullscreen) {
            if (next && !isFullScreen()) showFullScreen();
            else if (!next && isFullScreen()) showNormal();
        }
    };
    connect(m_fullView, &QToolButton::clicked, this, toggleFullView);
    auto *messagePopup = new FrostedPanel(m_flow, QColor(14, 16, 26, 215), 24, 4);
    m_messagePopup = messagePopup;
    messagePopup->setObjectName("feedbackPopup");
    messagePopup->setStyleSheet(
        "QFrame#feedbackPopup { background: transparent; border: 0; }"
        "QLabel#feedbackText { background: transparent; color: #f4f5fa; font-size: 13px; }"
        "QToolButton#closeFeedback, QToolButton#closeFeedback:hover, QToolButton#closeFeedback:focus {"
        "background: transparent; border: 0; }");
    auto *messageLayout = new QHBoxLayout(messagePopup);
    messageLayout->setContentsMargins(16, 12, 10, 12);
    messageLayout->setSpacing(12);
    m_message = new QLabel(messagePopup);
    m_message->setObjectName("feedbackText");
    m_message->setWordWrap(true);
    m_message->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    auto *closeMessage = new RoundCloseButton(messagePopup);
    closeMessage->setObjectName("closeFeedback");
    closeMessage->setAccessibleName("Close message");
    closeMessage->setToolTip("Close");
    closeMessage->setFixedSize(26, 26);
    closeMessage->setIconSize(QSize(14, 14));
    closeMessage->setIcon(playerIcon(PlayerIcon::Close));
    connect(closeMessage, &QToolButton::clicked, this, [this] { setMessage({}); });
    messageLayout->addWidget(m_message, 1);
    messageLayout->addWidget(closeMessage, 0, Qt::AlignTop);
    messagePopup->hide();
    connect(m_flow, &CoverFlowWidget::captionLayoutChanged, this, &MainWindow::placeOverlays);
    m_searchPanel->installEventFilter(this);
    m_snapBack.setSingleShot(true);
    m_snapBack.setInterval(5000);
    m_snapBack.setTimerType(Qt::PreciseTimer);
    connect(&m_snapBack, &QTimer::timeout, this, [this] {
        const int row = returnAlbumRow();
        if (row >= 0) m_flow->select(row);
    });
    connect(m_flow, &CoverFlowWidget::navigationSettled, this, &MainWindow::scheduleReturnToPlayback);
    connect(m_albumStrip, &QSlider::sliderPressed, &m_snapBack, &QTimer::stop);
    connect(m_albumStrip, &QSlider::sliderReleased, this, &MainWindow::scheduleReturnToPlayback);
    watchBrowsePopup(volumeMenu);
    connect(keyboardButton, &QPushButton::clicked, this, [this, keyboard, search] {
        if (keyboard->isVisible()) keyboard->hide();
        else keyboard->openFor(search);
        placeOverlays();
    });
    connect(closeSearch, &QToolButton::clicked, searchToggle, [searchToggle] { searchToggle->setChecked(false); });
    connect(searchToggle, &QToolButton::toggled, this, [this, keyboard, search](bool shown) {
        m_searchPanel->setVisible(shown);
        if (shown) {
            closeMediaInfo();
            m_snapBack.stop();
            if (TouchInputController::isTouchMode()) keyboard->openFor(search);
            else search->setFocus();
            placeOverlays();
            m_searchPanel->raise();
        } else {
            ++m_drawerGeneration;
            m_searchDelay.stop();
            keyboard->hide();
            const QSignalBlocker blocker(search);
            search->clear();
            if (m_searchResults) {
                m_searchResults = false;
                m_library->search({});
            }
            updateSearchResults();
            m_flow->setFocus();
            scheduleReturnToPlayback();
        }
    });
    auto *dismissSearch = new QShortcut(QKeySequence(Qt::Key_Escape), m_searchPanel);
    dismissSearch->setContext(Qt::WidgetWithChildrenShortcut);
    connect(dismissSearch, &QShortcut::activated, closeSearch, &QToolButton::click);
    connect(search, &QLineEdit::textChanged, this, [this] {
        m_searchDelay.start(220);
        if (m_searchInput && m_searchInput->text().trimmed().isEmpty()) {
            updateSearchResults();
        }
    });
    m_searchDelay.setSingleShot(true);
    connect(&m_searchDelay, &QTimer::timeout, this, [this, search] {
        if (m_demo) return;
        const auto query = search->text().trimmed();
        m_searchResults = !query.isEmpty();
        if (m_searchResults) {
            m_searchMeta->setText("Searching…");
            m_searchMeta->show();
            placeOverlays();
        }
        m_library->search(query);
        if (!m_searchResults) updateSearchResults();
    });
    connect(search, &QLineEdit::returnPressed, this, [this, search, keyboard] {
        keyboard->hide();
        m_searchDelay.stop();
        const auto query = search->text().trimmed();
        m_searchResults = !query.isEmpty();
        if (!m_demo) {
            if (m_searchResults && m_library->searching() && m_library->rowCount() > 0 &&
                !m_library->loading()) {
                const int row = qBound(0, m_flow->currentIndex(), m_library->rowCount() - 1);
                showAlbum(row, true);
                return;
            }
            if (m_searchResults) {
                m_searchMeta->setText("Searching…");
                m_searchMeta->show();
                placeOverlays();
            }
            m_library->search(query);
        }
        if (!m_searchResults) updateSearchResults();
    });
    connect(m_searchResultsList, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        if (!item) return;
        const int row = item->data(Qt::UserRole).toInt();
        if (row >= 0 && row < m_library->rowCount()) {
            m_initialAlbumFocused = true;
            m_flow->select(row, true);
            syncAlbumStrip();
        }
    });
    connect(m_searchResultsList, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
        if (!item) return;
        const int row = item->data(Qt::UserRole).toInt();
        if (row >= 0 && row < m_library->rowCount()) {
            m_initialAlbumFocused = true;
            m_flow->select(row, false);
            syncAlbumStrip();
            showAlbum(row, true);
        }
    });
    connect(m_flow, &CoverFlowWidget::activated, this, [this](int row) { showAlbum(row); });
    connect(m_flow, &CoverFlowWidget::selectionChanged, this, [this](int row) {
        if (m_messagePopup->isVisible()) setMessage({});
        ++m_drawerGeneration;
        m_initialAlbumFocused = true;
        closeTrackDrawer();
        m_pendingAlbumRow = -1;
        syncAlbumStrip();
        syncSearchSelection(row);
        if (!m_demo && row >= m_library->rowCount() - 24) m_library->loadNext();
        scheduleReturnToPlayback();
    });
    connect(m_library, &LibraryModel::error, this, [this](const QString &message) {
        m_pendingAlbumRow = -1;
        syncAlbumStrip();
        setMessage(message);
    });
    connect(m_library, &QAbstractItemModel::modelReset, this, [this] {
        ++m_drawerGeneration;
        m_pendingAlbumRow = -1;
        closeTrackDrawer();
        m_captionActions->hide();
        m_captionHeart->hide();
        syncAlbumStrip();
    });
    connect(m_library, &LibraryModel::pageLoaded, this, [this] {
        if (!m_restoreAlbumId.isEmpty() || m_restoreRow >= 0) {
            int foundRow = -1;
            if (!m_restoreAlbumId.isEmpty()) {
                for (int i = 0; i < m_library->rowCount(); ++i) {
                    if (const auto *a = m_library->album(i); a && a->id == m_restoreAlbumId) {
                        foundRow = i;
                        break;
                    }
                }
            }
            if (foundRow < 0 && m_restoreRow >= 0 && m_restoreRow < m_library->rowCount()) {
                foundRow = m_restoreRow;
            }
            if (foundRow >= 0) {
                m_initialAlbumFocused = true;
                m_restoreAlbumId.clear();
                m_restoreRow = -1;
                m_flow->select(foundRow, false);
            } else if (m_library->rowCount() < m_library->total() &&
                       (m_restoreRow < 0 || m_restoreRow < m_library->total())) {
                m_library->loadNext();
            } else {
                m_restoreAlbumId.clear();
                m_restoreRow = -1;
            }
        }
        if (!m_restoreTrackFile.isEmpty() && m_api->isStandalone() && m_library->rowCount() > 0) {
            const QString file = m_restoreTrackFile;
            const double elapsed = m_restoreTrackElapsed;
            m_restoreTrackFile.clear();
            m_restoreTrackElapsed = 0.;
            command("/api/player/restore", {{"file", file}, {"seconds", elapsed}});
        }
        if (m_library->isRadioShelf() && !radioStreamUrl(m_activeRadioStation).isEmpty()) {
            const QString targetUrl = radioStreamUrl(m_activeRadioStation);
            for (int i = 0; i < m_library->rowCount(); ++i) {
                const auto *e = m_library->entry(i);
                if (e && e->kind == CoverEntry::StationCover && radioStreamUrl(e->station) == targetUrl) {
                    m_initialAlbumFocused = true;
                    m_flow->select(i, false);
                    break;
                }
            }
        }
        if (m_pendingAlbumRow >= 0) selectAlbumOnStrip(qMin(m_pendingAlbumRow, qMax(0, m_library->total() - 1)));
        else focusInitialPlaybackAlbum();
        syncAlbumStrip();
        m_captionActions->setVisible(m_library->rowCount() > 0);
        syncCaptionHeart();
        updateSearchResults();
        if (!m_favouritesReady) refreshFavourites();
        placeOverlays();
        setMessage({});
        if (!m_snapBack.isActive()) scheduleReturnToPlayback();
    });
    connect(m_seek, &QSlider::sliderReleased, this, [this] { command("/api/player/seek", {{"seconds", m_seek->value()}}); });
    connect(m_volume, &QSlider::sliderReleased, this, [this] { command("/api/player/volume", {{"volume", m_volume->value()}}); });
    auto *fullscreen = new QShortcut(QKeySequence(Qt::Key_F11), this);
    connect(fullscreen, &QShortcut::activated, this, toggleFullView);
    if (startFullView) setFullViewMode(true);
    if (startFullView && !m_demo) {
        auto *splash = new BootSplashOverlay(this);
        m_bootSplash = splash;
        splash->setGeometry(rect());
        splash->show();
        splash->raise();
        const auto dismissSplash = [this] {
            if (!m_bootSplash) return;
            auto *overlay = static_cast<BootSplashOverlay *>(m_bootSplash);
            overlay->advanceTo(100);
            m_bootSplash->hide();
            m_bootSplash->deleteLater();
            m_bootSplash = nullptr;
        };
        connect(m_library, &LibraryModel::pageLoaded, this, [this, dismissSplash] {
            if (!m_bootSplash) return;
            auto *overlay = static_cast<BootSplashOverlay *>(m_bootSplash);
            overlay->advanceTo(95);
            if (m_library->rowCount() == 0) {
                dismissSplash();
                return;
            }
            const auto *centre = m_library->album(m_flow->currentIndex());
            if (!centre || centre->artUrl.isEmpty() || m_artwork->find(centre->artUrl)) {
                dismissSplash();
            }
        });
        connect(m_artwork, &ArtworkCache::ready, this, [this, dismissSplash](const QString &key) {
            if (!m_bootSplash) return;
            const auto *centre = m_library->album(m_flow->currentIndex());
            if (!centre || centre->artUrl == key) dismissSplash();
        });
        connect(m_library, &LibraryModel::error, this, [dismissSplash](const QString &) { dismissSplash(); });
        connect(m_flow, &CoverFlowWidget::firstCoverPainted, this, dismissSplash);
        QTimer::singleShot(5000, this, dismissSplash);
    }
    auto *monitorShortcut = new QShortcut(QKeySequence(Qt::Key_F12), this);
    monitorShortcut->setContext(Qt::ApplicationShortcut);
    connect(monitorShortcut, &QShortcut::activated, this, [this] {
        m_monitor->setMode(m_monitor->mode() == MonitorMode::Off ? MonitorMode::Compact : MonitorMode::Off);
    });
    m_poll.setInterval(1500); connect(&m_poll, &QTimer::timeout, this, &MainWindow::refreshPlayer);
    if (m_demo) m_library->setDemo();
    else {
#ifdef Q_OS_WIN
        restoreWindowsSession();
#else
        m_library->reload();
#endif
        refreshPlayer();
        refreshNavidromeStatus();
        m_poll.start();
    }
    m_flow->setFocus();
}
void MainWindow::resizeEvent(QResizeEvent *event) {
    QMainWindow::resizeEvent(event);
    if (m_bootSplash) {
        m_bootSplash->setGeometry(rect());
        m_bootSplash->raise();
    }
}

void MainWindow::changeEvent(QEvent *event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange && m_flow) {
        m_flow->setCaptionFontSizes(m_flow->captionFontSizes());
        placeOverlays();
    }
}

void MainWindow::closeEvent(QCloseEvent *event) {
#ifdef Q_OS_MACOS
    if (event->spontaneous() && !QApplication::quitOnLastWindowClosed() &&
        !qApp->property("pitunesMacTerminating").toBool()) {
        event->ignore();
        if (isFullScreen()) {
            showNormal();
            QTimer::singleShot(350, this, [this] {
                if (!qApp->property("pitunesMacTerminating").toBool()) hide();
            });
        } else {
            hide();
        }
        return;
    }
#endif
#ifdef Q_OS_WIN
    if (!m_demo) saveWindowsSession();
#endif
    QMainWindow::closeEvent(event);
}
void MainWindow::saveWindowsSession() const {
    QSettings preferences;
    preferences.setValue("windows/windowGeometry", saveGeometry());
    preferences.setValue("windows/windowMaximized", isMaximized());
    preferences.setValue("windows/session/activeBrowse", m_activeBrowse);
    preferences.setValue("windows/session/albumScope", m_albumScope);
    preferences.setValue("windows/session/albumSort", m_albumSort);
    preferences.setValue("windows/session/artistFilter", m_artistFilter);
    preferences.setValue("windows/session/artistSort", m_artistSort);
    preferences.setValue("windows/session/songScope", m_songScope);
    preferences.setValue("windows/session/songGroupByAlbum", m_songGroupByAlbum);
    preferences.setValue("windows/session/songSort", m_songSort);
    preferences.setValue("windows/session/playlistId", m_currentPlaylistId);
    preferences.setValue("windows/session/playlistSort", m_playlistSort);
    const int selected = m_flow ? m_flow->currentIndex() : 0;
    preferences.setValue("windows/session/selectedRow", selected);
    const auto *album = m_library ? m_library->album(selected) : nullptr;
    preferences.setValue("windows/session/selectedAlbumId", album ? album->id : QString());
    preferences.setValue("windows/session/lastTrackFile", m_player.track.file);
    preferences.setValue("windows/session/lastTrackElapsed", m_player.elapsed);
}
void MainWindow::restoreWindowsSession() {
    QSettings preferences;
    m_albumScope = preferences.value("windows/session/albumScope").toString();
    m_albumSort = preferences.value("windows/session/albumSort", "year-desc").toString();
    m_artistFilter = preferences.value("windows/session/artistFilter").toString();
    m_artistSort = preferences.value("windows/session/artistSort", "year-desc").toString();
    m_songScope = preferences.value("windows/session/songScope", "all").toString();
    m_songGroupByAlbum = preferences.value("windows/session/songGroupByAlbum", false).toBool();
    if (m_songScope == "album") {
        m_songScope = "all";
        m_songGroupByAlbum = true;
    }
    m_songSort = preferences.value("windows/session/songSort").toString();
    m_currentPlaylistId = preferences.value("windows/session/playlistId").toString();
    m_playlistSort = preferences.value("windows/session/playlistSort").toString();
    m_restoreAlbumId = preferences.value("windows/session/selectedAlbumId").toString();
    m_restoreRow = preferences.value("windows/session/selectedRow", -1).toInt();
    m_restoreTrackFile = preferences.value("windows/session/lastTrackFile").toString();
    m_restoreTrackElapsed = preferences.value("windows/session/lastTrackElapsed", 0.).toDouble();
    const QString tab = preferences.value("windows/session/activeBrowse", "Albums").toString();
    if (tab == "Artists") {
        selectBrowseTab("Artists");
        browseArtistShelf();
    } else if (tab == "Songs") {
        selectBrowseTab("Songs");
        browseSongs();
    } else if (tab == "Playlists") {
        selectBrowseTab("Playlists");
        browsePlaylistShelf();
    } else if (tab == "More") {
        browseRadio();
    } else {
        selectBrowseTab("Albums");
        browseAlbums(m_albumScope, m_albumSort);
    }
}
void MainWindow::reloadCurrentShelf() {
    if (m_demo) return;
    refreshFavourites();
    if (m_activeBrowse == "Artists") browseArtistShelf();
    else if (m_activeBrowse == "Songs") browseSongs();
    else if (m_activeBrowse == "Playlists") browsePlaylistShelf();
    else if (m_activeBrowse == "More") browseRadio();
    else {
        selectBrowseTab("Albums");
        browseAlbums(m_albumScope, m_albumSort);
    }
}
void MainWindow::reloadStandaloneLibrary() {
    if (!m_api->isStandalone()) return;
    refreshNavidromeStatus();
    reloadCurrentShelf();
}
void MainWindow::reloadRadioIfVisible() {
    if (!m_api->isStandalone() || !m_library->isRadioShelf()) return;
    const auto *entry = m_library->entry(m_flow->currentIndex());
    browseRadio(entry && entry->kind == CoverEntry::StationCover ? entry->station : m_activeRadioStation);
}
void MainWindow::refreshNavidromeStatus() {
    if (m_demo || !m_api) return;
    QPointer<MainWindow> guard(this);
    m_api->get("/api/navidrome/status", [this, guard](QJsonObject o, QString err) {
        if (!guard || !err.isEmpty()) return;
        m_navidromeConfigured = boolValue(o["configured"]);
        const auto mode = textValue(o["sourceMode"]);
        if (mode == "all" || mode == "local" || mode == "navidrome") m_librarySource = mode;
    }, 8000);
}

void MainWindow::setMessage(const QString &message) {
    m_message->setText(message);
    if (message.isEmpty()) {
        m_messagePopup->hide();
        return;
    }
    placeOverlays();
    m_messagePopup->show();
    m_messagePopup->raise();
}
void MainWindow::buildBrowseMenus(QHBoxLayout *navigation, QWidget *root) {
    const auto heading = [](QMenu *menu, const QString &title) {
        auto *header = new QWidgetAction(menu);
        auto *label = new QLabel(title, menu);
        label->setTextFormat(Qt::PlainText);
        label->setStyleSheet("background: transparent; color: #a5adbf; font-size: 11px; font-weight: 600; padding: 6px 12px 4px;");
        header->setDefaultWidget(label);
        menu->addAction(header);
    };
    const auto tab = [this, root, navigation](PlayerIcon icon, const QString &name, bool showCount = true) {
        auto *button = new BrowseButton(root);
        button->setObjectName("browseTab");
        button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        button->setIcon(playerIcon(icon));
        button->setIconSize(QSize(20, 20));
        button->setText(name.toUpper());
        button->setAccessibleName(name);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setFixedHeight(browseHeight);
        navigation->addWidget(button, 1);
        auto *menu = new FrostedMenu(m_flow, button);
        menu->setTitle(name);
        menu->setAccessibleName(name + " menu");
        auto *header = new QWidgetAction(menu);
        auto *row = new QWidget(menu);
        row->setFocusPolicy(Qt::NoFocus);
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(12, 7, 12, 7);
        layout->setSpacing(8);
        auto *title = new QLabel(name, row);
        title->setStyleSheet("background: transparent; color: #f2f4fb; font-size: 13px; font-weight: 600;");
        title->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
        layout->addWidget(title);
        if (showCount) {
            auto *separator = new QLabel("|", row);
            separator->setStyleSheet("background: transparent; color: #8890a1; font-size: 13px;");
            layout->addWidget(separator);
            auto *count = new QLabel("—", row);
            count->setObjectName("browseMenuCount");
            count->setStyleSheet("background: transparent; color: #cbd1e0; font-size: 12px;");
            count->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
            layout->addWidget(count);
            connect(menu, &QMenu::aboutToShow, this, [this, menu, count] { requestBrowseMenuCount(menu, count); });
            connect(menu, &QMenu::aboutToHide, this, [this] {
                ++m_browseCountGeneration;
                if (m_browseCountReply && !m_browseCountReply->isFinished()) m_browseCountReply->abort();
                m_browseCountReply.clear();
            });
        }
        layout->addStretch();
        header->setDefaultWidget(row);
        menu->addAction(header);
        button->setProperty("activeBrowse", name == m_activeBrowse);
        m_browseMenus.insert(button, menu);
        menu->installEventFilter(this);
        connect(menu, &QMenu::aboutToHide, this, [this] { m_pressedBrowseTab.clear(); });
        connect(button, &QToolButton::clicked, this, [this, button] { openBrowseMenu(button); });
        watchBrowsePopup(menu);
        return menu;
    };
    struct MenuChoice {
        PlayerIcon icon;
        QString label;
        QString value;
    };
    const auto addCheckRow = [this](QMenu *menu, PlayerIcon icon, const QString &label,
                                    std::function<bool()> isChecked, std::function<void()> onTrigger) {
        auto *wa = new QWidgetAction(menu);
        wa->setText(label);
        wa->setIcon(playerIcon(icon));
        wa->setIconVisibleInMenu(true);
        wa->setCheckable(true);
        auto *btn = new MenuRowButton(menu);
        btn->setFlat(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setAccessibleName(label);
        btn->setObjectName("menuOptionRow");
        btn->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
        btn->setStyleSheet(
            "QPushButton#menuOptionRow { background: transparent; border: 0; border-radius: 5px; padding: 0; }"
            "QPushButton#menuOptionRow:hover { background: rgba(206,219,248,46); }"
            "QPushButton#menuOptionRow[checkedOption=\"true\"] { background: rgba(112,128,255,44); }"
            "QPushButton#menuOptionRow[checkedOption=\"true\"]:hover { background: rgba(146,166,255,64); }");
        auto *row = new QHBoxLayout(btn);
        row->setContentsMargins(10, 7, 12, 7);
        row->setSpacing(9);
        auto *iconLbl = new QLabel(btn);
        iconLbl->setAttribute(Qt::WA_TransparentForMouseEvents);
        iconLbl->setStyleSheet("background: transparent;");
        iconLbl->setFixedSize(16, 16);
        iconLbl->setPixmap(playerIcon(icon).pixmap(16, 16));
        auto *textLbl = new QLabel(label, btn);
        textLbl->setTextFormat(Qt::PlainText);
        textLbl->setAttribute(Qt::WA_TransparentForMouseEvents);
        textLbl->setStyleSheet("background: transparent; color: #f0f2fa; font-size: 13px;");
        textLbl->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
        auto *checkLbl = new QLabel(btn);
        checkLbl->setAttribute(Qt::WA_TransparentForMouseEvents);
        checkLbl->setStyleSheet("background: transparent;");
        checkLbl->setFixedSize(15, 15);
        const QPixmap checkPm = playerIcon(PlayerIcon::Check).pixmap(15, 15);
        row->addWidget(iconLbl, 0, Qt::AlignVCenter);
        row->addWidget(textLbl, 1, Qt::AlignVCenter);
        row->addWidget(checkLbl, 0, Qt::AlignVCenter);
        btn->setMinimumHeight(34);
        const auto refreshVisual = [wa, btn, checkLbl, checkPm, isChecked]() {
            const bool on = isChecked();
            {
                const QSignalBlocker block(wa);
                wa->setChecked(on);
            }
            checkLbl->setPixmap(on ? checkPm : QPixmap());
            btn->setProperty("checkedOption", on);
            btn->style()->unpolish(btn);
            btn->style()->polish(btn);
        };
        refreshVisual();
        connect(menu, &QMenu::aboutToShow, btn, refreshVisual);
        connect(wa, &QAction::triggered, this, [onTrigger = std::move(onTrigger), refreshVisual]() {
            onTrigger();
            refreshVisual();
        });
        connect(btn, &QPushButton::clicked, this, [menu, wa]() {
            menu->close();
            wa->trigger();
        });
        wa->setDefaultWidget(btn);
        menu->addAction(wa);
    };
    const auto options = [addCheckRow](QMenu *menu, const QVector<MenuChoice> &items,
                                       const QString *selectedVar, std::function<void(QString)> apply) {
        for (const auto &item : items) {
            addCheckRow(
                menu,
                item.icon,
                item.label,
                [selectedVar, value = item.value]() { return *selectedVar == value; },
                [apply, value = item.value]() { apply(value); }
            );
        }
    };
    const QVector<MenuChoice> sorts = {
        {PlayerIcon::SortDesc, "Year (newest first)", "year-desc"},
        {PlayerIcon::SortAsc, "Year (oldest first)", "year-asc"},
        {PlayerIcon::SortAlpha, "Title (A–Z)", "title"}
    };
    const auto action = [this](QMenu *menu, PlayerIcon icon, const QString &label, std::function<void()> apply) {
        connect(menu->addAction(playerIcon(icon), label), &QAction::triggered, this, std::move(apply));
    };

    auto *albums = tab(PlayerIcon::Albums, "Albums");
    options(albums, {
        {PlayerIcon::Albums, "All albums", ""},
        {PlayerIcon::Favourite, "Favourite", "favourite"}
    }, &m_albumScope, [this](const QString &scope) {
        m_albumScope = scope;
        browseAlbums(scope, m_albumSort);
    });
    heading(albums, "Sort by");
    auto albumSorts = sorts;
    albumSorts.append(MenuChoice{PlayerIcon::Artists, "Artist (A–Z)", "artist"});
    options(albums, albumSorts, &m_albumSort, [this](const QString &sort) {
        m_albumSort = sort;
        browseAlbums(m_albumScope, sort);
    });

    auto *songs = tab(PlayerIcon::Songs, "Songs");
    options(songs, {
        {PlayerIcon::Songs, "All songs", "all"},
        {PlayerIcon::Favourite, "Favourite", "favourite"}
    }, &m_songScope, [this](const QString &scope) {
        m_songScope = scope;
        browseSongs();
    });
    songs->addSeparator();
    addCheckRow(
        songs,
        PlayerIcon::GroupAlbum,
        "Group by album",
        [this]() { return m_songGroupByAlbum; },
        [this]() {
            m_songGroupByAlbum = !m_songGroupByAlbum;
            browseSongs();
        }
    );
    heading(songs, "Sort by");
    auto songSorts = sorts;
    songSorts.prepend(MenuChoice{PlayerIcon::ListOrder, "Library order", ""});
    options(songs, songSorts, &m_songSort, [this](const QString &sort) {
        m_songSort = sort;
        browseSongs();
    });

    auto *artists = tab(PlayerIcon::Artists, "Artists");
    action(artists, PlayerIcon::Artists, "Browse artists", [this] {
        showCollection("Artists", "/api/library/artists", "artists", "artist:", m_artistSort);
    });
    action(artists, PlayerIcon::Songs, "Browse composers", [this] {
        showCollection("Composers", "/api/library/composers", "composers", "composer:", m_artistSort);
    });
    heading(artists, "Sort albums by");
    options(artists, sorts, &m_artistSort, [this](const QString &sort) {
        m_artistSort = sort;
        if (m_activeBrowse == "Artists") browseArtistShelf();
    });

    auto *playlists = tab(PlayerIcon::Playlist, "Playlists");
    action(playlists, PlayerIcon::Playlist, "Browse playlists", [this] {
        showCollection("Playlists", "/api/library/playlists", "playlists", "playlist:", m_playlistSort);
    });
    heading(playlists, "Sort songs by");
    auto playlistSorts = sorts;
    playlistSorts.prepend(MenuChoice{PlayerIcon::ListOrder, "Playlist order", ""});
    options(playlists, playlistSorts, &m_playlistSort, [this](const QString &sort) {
        m_playlistSort = sort;
        browsePlaylistShelf();
    });

    auto *more = tab(PlayerIcon::More, "More");
    action(more, PlayerIcon::SaveDisk, "Saved stations", [this] { browseRadio(m_activeRadioStation); });
    action(more, PlayerIcon::Search, "Find internet radio", [this] { showRadio(); });
    action(more, PlayerIcon::Calendar, "Years", [this] { showCollection("Years", "/api/library/years", "years", "year:", m_albumSort); });
    action(more, PlayerIcon::Songs, "Genres", [this] { showCollection("Genres", "/api/library/genres", "genres", "genre:", m_albumSort); });
    action(more, PlayerIcon::Albums, "Highest rated albums", [this] {
        selectBrowseTab("More");
        browseAlbums("toprated", "rating");
    });

    auto *settings = tab(PlayerIcon::Settings, "Settings", false);
    const auto openSettings = [this](const QString &initialTab) {
        auto *dialog = new SettingsDialog(m_demo ? nullptr : m_api, m_flow->captionFontSizes(),
                                          this, m_flow->animationMode(), m_monitor, m_forceReducedMotion,
                                          m_flow->frameRate(), initialTab);
        connect(dialog, &SettingsDialog::animationFrameRateChanged, this, [this](int fps) {
            m_flow->setFrameRate(fps);
            QSettings().setValue("native/animationFrameRate", m_flow->frameRate());
        });
        connect(dialog, &SettingsDialog::animationModeChanged, this, &MainWindow::applyAnimationMode);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &SettingsDialog::captionFontSizesChanged, this, [this](CaptionFontSizes sizes) {
            m_flow->setCaptionFontSizes(sizes);
            QSettings preferences;
            preferences.setValue("native/captionFontMode", sizes.autoScale ? "auto" : "custom");
            preferences.setValue("native/captionTitleSize", sizes.title);
            preferences.setValue("native/captionArtistSize", sizes.artist);
            preferences.setValue("native/captionAlbumSize", sizes.album);
        });
        connect(dialog, &SettingsDialog::librarySourceChanged, this, [this] {
            refreshNavidromeStatus();
            reloadCurrentShelf();
        });
        connect(dialog, &QDialog::finished, this, [this] { QTimer::singleShot(0, this, &MainWindow::scheduleReturnToPlayback); });
        dialog->setWindowModality(Qt::ApplicationModal);
        dialog->show();
    };
    action(settings, PlayerIcon::Font, "Font", [openSettings] { openSettings("Font"); });
    if (m_demo) {
        action(settings, PlayerIcon::Settings, "System", [openSettings] { openSettings("System"); });
    } else {
        action(settings, PlayerIcon::Folder, "Library", [openSettings] { openSettings("Library"); });
        action(settings, PlayerIcon::Server, "Navidrome", [openSettings] { openSettings("Navidrome"); });
        action(settings, PlayerIcon::Cloud, "Sources", [openSettings] { openSettings("Sources"); });
        action(settings, PlayerIcon::Volume, "Audio", [openSettings] { openSettings("Audio"); });

        auto *eqAction = new QWidgetAction(settings);
        auto *eqRow = new QWidget(settings);
        eqRow->setObjectName("eqMenuRow");
        eqRow->setStyleSheet("QWidget#eqMenuRow { background: transparent; }");
        auto *eqLayout = new QHBoxLayout(eqRow);
        eqLayout->setContentsMargins(0, 0, 6, 0);
        eqLayout->setSpacing(6);

        auto *eqOpen = new QPushButton(eqRow);
        eqOpen->setObjectName("eqMenuOpenButton");
        eqOpen->setIcon(playerIcon(PlayerIcon::Equalizer));
        eqOpen->setIconSize(QSize(16, 16));
        eqOpen->setText(" Equalizer");
        eqOpen->setFlat(true);
        eqOpen->setCursor(Qt::PointingHandCursor);
        eqOpen->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        eqOpen->setStyleSheet(
            "QPushButton#eqMenuOpenButton { background: transparent; color: #f0f2fa; border: 0; border-radius: 5px;"
            "padding: 8px 10px 8px 6px; font-size: 13px; text-align: left; min-height: 20px; }"
            "QPushButton#eqMenuOpenButton:hover, QPushButton#eqMenuOpenButton:focus { background: rgba(206,219,248,46); }");
        connect(eqOpen, &QPushButton::clicked, this, [settings, openSettings] {
            settings->close();
            openSettings("Equalizer");
        });

        auto *eqToggle = new SmoothPillButton("Off", eqRow);
        eqToggle->setObjectName("eqMenuToggle");
        eqToggle->setAccessibleName("Toggle equalizer");
        eqToggle->setFontPixelSize(11);
        eqToggle->setCheckable(true);
        eqToggle->setFixedSize(46, 26);
        eqToggle->setFocusPolicy(Qt::NoFocus);

        eqLayout->addWidget(eqOpen, 1);
        eqLayout->addWidget(eqToggle, 0, Qt::AlignVCenter);
        eqAction->setDefaultWidget(eqRow);
        settings->addAction(eqAction);

        if (!m_api || !m_api->isStandalone()) {
            action(settings, PlayerIcon::Wifi, "Network", [openSettings] { openSettings("Network"); });
        }
        action(settings, PlayerIcon::Settings, "System", [openSettings] { openSettings("System"); });

        const QPointer<QPushButton> toggleGuard(eqToggle);
        const auto syncToggle = [toggleGuard](const QJsonObject &o) {
            if (!toggleGuard) return;
            const bool supported = !o.contains("supported") || boolValue(o["supported"]);
            const bool enabled = supported && boolValue(o["enabled"]);
            const QSignalBlocker b(toggleGuard);
            toggleGuard->setVisible(supported);
            toggleGuard->setEnabled(supported);
            toggleGuard->setChecked(enabled);
            toggleGuard->setText(enabled ? "On" : "Off");
        };

        connect(settings, &QMenu::aboutToShow, this, [this, syncToggle] {
            if (!m_api) return;
            m_api->get("/api/audio/equalizer", [syncToggle](QJsonObject o, QString err) {
                if (err.isEmpty()) syncToggle(o);
            });
        });

        connect(eqToggle, &QPushButton::toggled, this, [this, toggleGuard, syncToggle](bool on) {
            if (!m_api || !toggleGuard) return;
            toggleGuard->setText(on ? "On" : "Off");
            m_api->post("/api/audio/equalizer", {{"enabled", on}, {"persist", true}},
                        [syncToggle](QJsonObject o, QString err) {
                            if (err.isEmpty()) syncToggle(o);
                        });
        });
    }
}

void MainWindow::requestBrowseMenuCount(QMenu *menu, QLabel *label) {
    label->setText("—");
    const auto name = menu->title();
    if (m_demo) {
        if (name == "Albums" && m_albumScope.isEmpty())
            label->setText(QLocale().toString(m_library->total()));
        return;
    }

    const auto albumCountPath = [](const QString &filter) {
        return "/api/library/albums?indexed=1&limit=1&filter=" + QString::fromUtf8(QUrl::toPercentEncoding(filter));
    };
    QString path, key;
    if (name == "Albums") {
        path = albumCountPath(m_albumScope);
        key = "albums";
    } else if (name == "Songs") {
        path = m_songScope == "favourite" ? "/api/library/starred/tracks?limit=0" : "/api/library/tracks?limit=1";
        key = "tracks";
    } else if (name == "Artists") {
        key = m_artistFilter.startsWith("composer:") ? "composers" : "artists";
        path = "/api/library/" + key;
    } else if (name == "Playlists") {
        path = "/api/library/playlists";
        key = "playlists";
    } else if (name == "More" && m_activeBrowse == "More") {
        if (m_library->isRadioShelf()) {
            path = "/api/library/radio";
            key = "stations";
        } else {
            path = albumCountPath(m_library->filter());
            key = "albums";
        }
    } else {
        return;
    }

    const QPointer<QLabel> guard(label);
    const auto generation = ++m_browseCountGeneration;
    m_browseCountReply = m_api->get(path, [this, guard, key, generation](const QJsonObject &result, const QString &error) {
        if (!guard || generation != m_browseCountGeneration || !error.isEmpty()) return;
        const auto rows = result[key];
        const int rowCount = rows.isArray() ? rows.toArray().size() : -1;
        const auto count = key == "albums" || key == "tracks" ? numberValue(result["total"], rowCount) : rowCount;
        if (count >= 0 && count <= std::numeric_limits<int>::max())
            guard->setText(QLocale().toString(int(count)));
    });
}

void MainWindow::applyAnimationMode(AnimationMode mode) {
    if (m_forceReducedMotion) return;
    m_flow->setAnimationMode(mode);
    if (m_trackDrawer) m_trackDrawer->setReducedMotion(mode == AnimationMode::Off);
    QSettings().setValue("native/animationMode", int(mode));
}

void MainWindow::openBrowseMenu(QToolButton *button) {
    auto *menu = m_browseMenus.value(button);
    if (!menu) return;
    const auto name = button->accessibleName();
    if (name != m_activeBrowse) {
        if (name == "Albums") { selectBrowseTab(name); browseAlbums(m_albumScope, m_albumSort); }
        else if (name == "Songs") { selectBrowseTab(name); browseSongs(); }
        else if (name == "Artists") { selectBrowseTab(name); browseArtistShelf(); }
        else if (name == "Playlists") { selectBrowseTab(name); browsePlaylistShelf(); }
    }
    auto *activeMenu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    if (activeMenu && m_browseMenus.key(activeMenu)) activeMenu->hide();
    if (activeMenu == menu) return;
    const auto size = menu->sizeHint();
    QPoint popupPos = button->mapToGlobal(QPoint((button->width() - size.width()) / 2, -size.height() - 5));
    const QPoint topLeft = mapToGlobal(QPoint(4, 4));
    popupPos.setY(qMax(topLeft.y(), popupPos.y()));
    menu->popup(popupPos);
}

void MainWindow::setFullViewMode(bool enabled) {
    if (m_fullViewMode == enabled) return;
    m_fullViewMode = enabled;
    if (enabled) {
        if (auto *activeMenu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) activeMenu->hide();
    }
    if (m_transportPanel) m_transportPanel->setVisible(!enabled);
    if (m_fsTransport) m_fsTransport->setVisible(enabled);
    if (m_flow) m_flow->setTransportInset(enabled ? 0 : footerHeight);
    if (m_fullView) {
        m_fullView->setIcon(playerIcon(enabled ? PlayerIcon::ExitFullscreen : PlayerIcon::Fullscreen));
        const QString label = enabled ? QStringLiteral("Exit full view") : QStringLiteral("Toggle full view");
        m_fullView->setAccessibleName(label);
        m_fullView->setToolTip(enabled ? QStringLiteral("Show navigation menu") : QStringLiteral("Full screen"));
    }
    placeOverlays();
}

void MainWindow::selectBrowseTab(const QString &name) {
    if (m_searchToggle->isChecked()) {
        m_searchResults = false;
        m_searchToggle->setChecked(false);
    }
    m_activeBrowse = name;
    for (auto *button : m_browseMenus.keys()) {
        button->setProperty("activeBrowse", button->accessibleName() == name);
        button->update();
    }
}
void MainWindow::browseAlbums(const QString &filter, const QString &sort) {
    closeTrackDrawer();
    if (!m_demo) {
        if (filter == "favourite") refreshFavourites();
        m_library->reload(filter, sort);
    }
}
void MainWindow::browseSongs() {
    closeTrackDrawer();
    if (m_demo) return;
    if (m_songScope == "favourite") refreshFavourites();
    if (m_songGroupByAlbum) {
        if (m_songScope == "favourite") {
            m_library->reloadTracks("/api/library/starred/tracks?fresh=1", m_songSort, true);
        } else {
            browseAlbums({}, m_songSort.isEmpty() ? m_albumSort : m_songSort);
        }
    } else {
        m_library->reloadTracks(m_songScope == "favourite" ? "/api/library/starred/tracks?fresh=1" : "/api/library/tracks", m_songSort, false);
    }
}
void MainWindow::browseArtistShelf() {
    if (m_demo) return;
    if (!m_artistFilter.isEmpty()) {
        browseAlbums(m_artistFilter, m_artistSort);
        return;
    }
    closeTrackDrawer();
    const auto generation = ++m_drawerGeneration;
    m_api->get("/api/library/artists", [this, generation](QJsonObject result, QString error) {
        if (generation != m_drawerGeneration || m_activeBrowse != "Artists") return;
        if (!error.isEmpty()) { setMessage(error); return; }
        const auto artists = result["artists"].toArray();
        if (artists.isEmpty()) { browseAlbums({}, "artist"); return; }
        const auto first = artists.first();
        const auto name = first.isObject() ? textValue(first.toObject()["name"]) : textValue(first);
        if (!name.isEmpty()) m_artistFilter = "artist:" + name;
        browseAlbums(m_artistFilter, m_artistSort);
    });

}
void MainWindow::browsePlaylistShelf() {
    if (m_demo) return;
    closeTrackDrawer();
    if (!m_currentPlaylistId.isEmpty()) {
        m_library->reloadTracks("/api/library/playlists/" +
            QString::fromUtf8(QUrl::toPercentEncoding(m_currentPlaylistId)) + "/tracks", m_playlistSort);
        return;
    }
    const auto generation = ++m_drawerGeneration;
    m_api->get("/api/library/playlists", [this, generation](QJsonObject o, QString error) {
        if (m_activeBrowse != "Playlists" || generation != m_drawerGeneration) return;
        if (!error.isEmpty()) { setMessage(error); return; }
        const auto rows = o["playlists"].toArray();
        if (rows.isEmpty()) { m_library->reloadTracks("/api/library/playlists", {}); return; }
        const auto playlist = rows.first().toObject();
        m_currentPlaylistId = textValue(playlist["id"]);
        if (!m_currentPlaylistId.isEmpty()) browsePlaylistShelf();
    });
}
void MainWindow::browseRadio(const QJsonObject &activeStation) {
    if (m_demo) return;
    selectBrowseTab("More");
    closeTrackDrawer();
    m_library->reloadRadio(activeStation);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_flow && m_trackDrawer && event->type() == QEvent::Wheel) {
        if (auto *list = m_trackDrawer->findChild<QListView *>()) {
            auto *wheel = static_cast<QWheelEvent *>(event);
            const QPoint localPos = wheel->position().toPoint();
            if (m_trackDrawer->geometry().contains(localPos)) {
                QWheelEvent mapped(QPointF(list->viewport()->mapFrom(m_flow, localPos)),
                                   wheel->globalPosition(), wheel->pixelDelta(), wheel->angleDelta(),
                                   wheel->buttons(), wheel->modifiers(), wheel->phase(),
                                   wheel->inverted(), wheel->source());
                QCoreApplication::sendEvent(list->viewport(), &mapped);
            }
        }
        event->accept();
        return true;
    }
    if (watched == m_searchPanel && event->type() == QEvent::LayoutRequest && m_searchPanel->isVisible()) {
        placeOverlays();
    }
    if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease) {
        auto *menu = qobject_cast<QMenu *>(watched);
        if (menu && m_browseMenus.key(menu)) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton && !menu->rect().contains(menu->mapFromGlobal(mouse->globalPos()))) {
                for (auto *button : m_browseMenus.keys()) {
                    if (!button->rect().contains(button->mapFromGlobal(mouse->globalPos()))) continue;
                    if (event->type() == QEvent::MouseButtonPress) m_pressedBrowseTab = button;
                    else if (m_pressedBrowseTab == button) {
                        menu->setAttribute(Qt::WA_NoMouseReplay);
                        openBrowseMenu(button);
                    }
                    return true;
                }
            }
            m_pressedBrowseTab.clear();
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::placeOverlays() {
    // The side groups have equal stretch and enough room for their controls.
    const int controlRoom = qMax(3 * headerControlSize + 12, headerControlSize + m_time->sizeHint().width() + 6) + 8;
    const int desiredSeekWidth = qBound(120, qRound(m_flow->centreCoverRect().width() * 0.58), 260);
    const int seekWidth = qMax(1, qMin(desiredSeekWidth, m_flow->width() - 2 * controlRoom));
    if (m_seek->width() != seekWidth) m_seek->setFixedWidth(seekWidth);
    const int activeFooterInset = m_fullViewMode ? 0 : footerHeight;
    if (m_transportPanel) {
        m_transportPanel->setGeometry(0, m_flow->height() - footerHeight, m_flow->width(), footerHeight);
    }
    if (m_fsTransport) {
        m_fsTransport->adjustSize();
        m_fsTransport->move(10, qMax(8, m_flow->height() - m_fsTransport->height() - 10));
        if (m_fsTransport->isVisible()) m_fsTransport->raise();
    }
    m_fullView->setVisible(true);
    m_fullView->move(qMax(4, m_flow->width() - m_fullView->width() - 10),
                     qMax(4, m_flow->height() - m_fullView->height() - 10));
    m_fullView->raise();
    const auto caption = m_flow->captionRect();
    m_captionActions->move(caption.right() + 4, caption.top());
    m_captionHeart->move(caption.right() + 5, caption.top() + m_captionActions->height() + 2);
    if (m_searchPanel->isVisible()) {
        m_searchPanel->setFixedWidth(qMin(575, m_flow->width() - 16));
        const int kbReserve = (m_searchKeyboard && m_searchKeyboard->isVisible())
            ? m_searchKeyboard->sizeHint().height() + 8 : 0;
        if (m_searchResultsList && m_searchResultsList->isVisible()) {
            const int avail = qMax(56, m_flow->height() - activeFooterInset - 108 - kbReserve);
            const int itemCount = m_searchResultsList->count();
            const int rowH = itemCount > 0 ? qMax(28, m_searchResultsList->sizeHintForRow(0)) : 32;
            m_searchResultsList->setFixedHeight(qMin(qMin(220, avail), itemCount * rowH + 6));
        }
        m_searchPanel->adjustSize();
        m_searchPanel->move((m_flow->width() - m_searchPanel->width()) / 2, 10);
        m_searchPanel->raise();
    }
    if (m_infoPanel) {
        const auto cover = m_flow->centreCoverRect();
        const int width = qMin(m_flow->width() - 12, qMax(356, cover.width()));
        const int height = qMin(m_flow->height() - activeFooterInset - cover.top() - 6, qMax(180, cover.height()));
        m_infoPanel->setGeometry((m_flow->width() - width) / 2, cover.top(), width, height);
        m_infoPanel->raise();
    }
    if (m_messagePopup && !m_message->text().isEmpty()) {
        const int maxWidth = qBound(220, qMin(460, m_flow->width() - 32), qMax(220, m_flow->width() - 16));
        m_message->setMaximumWidth(maxWidth - 68);
        const QSize hint = m_messagePopup->sizeHint();
        const int width = qBound(220, hint.width(), maxWidth);
        const int height = qBound(48, hint.height(), qMax(48, m_flow->height() - activeFooterInset - 32));
        const int y = qMax(12, (m_flow->height() - activeFooterInset - height) / 2);
        m_messagePopup->setGeometry((m_flow->width() - width) / 2, y, width, height);
        m_messagePopup->raise();
    }
    if (m_monitor && m_monitor->isVisible()) {
        m_monitor->move(qMax(8, m_flow->width() - m_monitor->width() - 8), 8);
        m_monitor->raise();
    }
}

void MainWindow::watchBrowsePopup(QMenu *menu) {
    connect(menu, &QMenu::aboutToShow, &m_snapBack, &QTimer::stop);
    connect(menu, &QMenu::aboutToHide, this, [this] { QTimer::singleShot(0, this, &MainWindow::scheduleReturnToPlayback); });
}

void MainWindow::updateSearchResults() {
    if (!m_searchMeta || !m_searchResultsList) return;
    const QString query = m_searchInput ? m_searchInput->text().trimmed() : QString();
    if (!m_searchPanel->isVisible() || query.isEmpty() || !m_library->searching()) {
        m_searchMeta->hide();
        m_searchResultsList->clear();
        m_searchResultsList->hide();
        if (m_searchPanel->isVisible()) placeOverlays();
        return;
    }
    const int count = m_library->rowCount();
    if (m_library->loading()) {
        m_searchMeta->setText("Searching…");
    } else if (count == 0) {
        m_searchMeta->setText(QString("No results for \"%1\"").arg(query));
    } else {
        m_searchMeta->setText(QString("%1 %2 for \"%3\"").arg(count).arg(count == 1 ? "result" : "results", query));
    }
    m_searchMeta->show();

    const QSignalBlocker blocker(m_searchResultsList);
    m_searchResultsList->clear();
    const int shown = qMin(count, 80);
    for (int i = 0; i < shown; ++i) {
        const auto *entry = m_library->entry(i);
        if (!entry) continue;
        const QString badge = entry->kind == CoverEntry::AlbumCover ? "Album" : "Song";
        const QString title = entry->face.title.trimmed().isEmpty() ? QString("Untitled") : entry->face.title.trimmed();
        QString meta;
        if (entry->kind == CoverEntry::TrackCover) {
            QStringList parts;
            if (!entry->track.artist.trimmed().isEmpty()) parts << entry->track.artist.trimmed();
            if (!entry->track.album.trimmed().isEmpty()) parts << entry->track.album.trimmed();
            meta = parts.join(" · ");
        } else {
            meta = entry->face.artist.trimmed();
        }
        const QString label = meta.isEmpty()
            ? QString("[%1]  %2").arg(badge, title)
            : QString("[%1]  %2  —  %3").arg(badge, title, meta);
        auto *item = new QListWidgetItem(label, m_searchResultsList);
        item->setData(Qt::UserRole, i);
    }
    m_searchResultsList->setVisible(shown > 0);
    if (shown > 0) {
        syncSearchSelection(qBound(0, m_flow->currentIndex(), shown - 1));
    }
    placeOverlays();
}

void MainWindow::syncSearchSelection(int row) {
    if (!m_searchResultsList || !m_searchResultsList->isVisible()) return;
    const QSignalBlocker blocker(m_searchResultsList);
    if (row >= 0 && row < m_searchResultsList->count()) {
        m_searchResultsList->setCurrentRow(row);
    } else {
        m_searchResultsList->clearSelection();
    }
}

void MainWindow::command(const QString &path, const QJsonObject &body) {
    if (m_demo) { setMessage("Demo mode · no audio or system changes"); return; }
    if (m_commands.size() >= 8) { setMessage("Waiting for the previous controls to finish…"); return; }
    if (path == "/api/player/play" || path == "/api/player/radio/play" ||
        path == "/api/player/next" || path == "/api/player/previous") {
        m_lastPlaybackError.clear();
        if (m_messagePopup->isVisible()) setMessage({});
    }
    ++m_playerGeneration;
    m_commands.enqueue({path, body});
    sendNextCommand();
}
void MainWindow::sendNextCommand() {
    if (m_commandPending || m_commands.isEmpty()) return;
    m_commandPending = true;
    const auto intent = m_commands.dequeue();
    const auto generation = m_playerGeneration;
    m_api->post(intent.path, intent.body, [this, generation, path = intent.path](QJsonObject response, QString error) {
        m_commandPending = false;
        if (!error.isEmpty()) {
            setMessage(error);
            // Repeated presses queued behind a failed playback attempt must not
            // obscure the original device or file error with a second failure.
            if (path == "/api/player/play" || path == "/api/player/next") {
                for (int i = m_commands.size() - 1; i >= 0; --i)
                    if (m_commands.at(i).path == "/api/player/next") m_commands.removeAt(i);
            }
        }
        if (!m_commands.isEmpty()) sendNextCommand();
        else if (error.isEmpty() && generation == m_playerGeneration && m_api->isStandalone() &&
                 response["status"].isObject()) applyPlayerState(response);
        else refreshPlayer();
    });
}
void MainWindow::refreshPlayer() {
    if (m_demo || m_pollPending || m_commandPending) return;
    m_pollPending = true;
    const auto generation = m_playerGeneration;
    m_api->get("/api/player/state", [this, generation](QJsonObject object, QString error) {
        m_pollPending = false;
        if (generation != m_playerGeneration || m_commandPending) return;
        if (!error.isEmpty()) { setMessage(error + " · retrying automatically"); return; }
        applyPlayerState(object);
    });
}
void MainWindow::applyPlayerState(const QJsonObject &object) {
    const auto previousState = m_player.state;
    const auto previousAlbum = m_player.track.albumId;
    const auto previousFile = m_player.track.file;
    const auto *centred = m_library->entry(m_flow->currentIndex());
    const bool followingPlayback = centred && centred->matchesPlayback(m_player);
    m_player = PlayerState::fromJson(object);
    const int interval = m_player.buffering && m_api->isStandalone() ? 250 : 1500;
    if (m_poll.interval() != interval) m_poll.setInterval(interval);
    if (m_player.state == "stop" && !m_player.playbackError.isEmpty()) {
        if (m_player.playbackError != m_lastPlaybackError) {
            m_lastPlaybackError = m_player.playbackError;
            setMessage(m_player.playbackError);
        }
    } else if (m_player.playbackError.isEmpty()) {
        if (!m_lastPlaybackError.isEmpty() && m_message->text() == m_lastPlaybackError) setMessage({});
        m_lastPlaybackError.clear();
    }
    const bool playing = m_player.state == "play";
    if (playing != m_play->property("playing").toBool()) {
        m_play->setProperty("playing", playing);
        const auto icon = playerIcon(playing ? PlayerIcon::Pause : PlayerIcon::Play);
        const QString tip = playing ? QStringLiteral("Pause") : QStringLiteral("Play");
        m_play->setIcon(icon);
        m_play->setToolTip(tip);
        if (m_fsPlay) {
            m_fsPlay->setProperty("playing", playing);
            m_fsPlay->setIcon(icon);
            m_fsPlay->setToolTip(tip);
        }
    }
    const auto repeat = "Repeat " + m_player.repeatMode;
    m_repeat->setIcon(playerIcon(m_player.repeatMode == "song" ? PlayerIcon::RepeatOne : PlayerIcon::Repeat,
                                 m_player.repeatMode != "off"));
    m_repeat->setAccessibleName(repeat);
    m_repeat->setToolTip(repeat);
    m_shuffle->setChecked(m_player.shuffle);
    m_shuffle->setIcon(playerIcon(PlayerIcon::Shuffle, m_player.shuffle));
    const auto shuffle = m_player.shuffle ? "Shuffle on" : "Shuffle off";
    m_shuffle->setAccessibleName(shuffle);
    m_shuffle->setToolTip(shuffle);
    const bool modes = m_player.source != "radio" && m_player.source != "airplay" && m_player.source != "bluetooth";
    m_repeat->setEnabled(modes); m_shuffle->setEnabled(modes);
    if (!m_seek->isSliderDown()) { m_seek->setRange(0, int(qMin(864000., m_player.duration))); m_seek->setValue(int(m_player.elapsed)); }
    m_seek->setEnabled(m_player.duration > 0);
    if (!m_volume->isSliderDown()) m_volume->setValue(qMax(0, m_player.volume));
    m_volumeButton->setEnabled(m_player.volume >= 0);
    const bool muted = m_player.volume == 0;
    if (m_player.volume > 0) m_volumeBeforeMute = m_player.volume;
    const auto volumeIcon = playerIcon(m_player.volume > 0 ? PlayerIcon::Volume : PlayerIcon::Mute);
    m_volumeButton->setIcon(volumeIcon);
    m_mute->setIcon(volumeIcon);
    m_mute->setAccessibleName(muted ? "Unmute" : "Mute");
    m_mute->setToolTip(m_mute->accessibleName());
    m_time->setText(m_player.buffering ? QStringLiteral("Buffering…") :
        timeLabel(m_player.elapsed) + " / " + (m_player.duration > 0 ? timeLabel(m_player.duration) : "--:--"));
    m_flow->setPlayback(m_player);
    focusInitialPlaybackAlbum();
    const bool trackChanged = previousAlbum != m_player.track.albumId || previousFile != m_player.track.file;
    if (followingPlayback && trackChanged && m_player.state == "play" &&
        !m_infoPanel && !m_searchPanel->isVisible() && !m_albumStrip->isSliderDown() &&
        !QApplication::activePopupWidget() && !QApplication::activeModalWidget()) {
        const int nextRow = playingAlbumRow();
        if (nextRow >= 0 && nextRow != m_flow->currentIndex()) {
            const bool followDrawer = m_trackDrawer && m_drawerAlbumId == previousAlbum;
            if (!m_trackDrawer || followDrawer) {
                m_snapBack.stop();
                m_flow->select(nextRow);
                syncAlbumStrip();
                if (followDrawer) showAlbum(nextRow, false);
            }
        }
    }
    if (m_trackDrawer) m_trackDrawer->setPlayback(m_player);
    if (m_infoPanel) m_infoPanel->setPlayback(m_player);
    if (previousState != m_player.state || previousAlbum != m_player.track.albumId) scheduleReturnToPlayback();
    else if (!m_snapBack.isActive() && returnAlbumRow() >= 0) m_snapBack.start();
    if (m_message->text().contains("retrying automatically")) setMessage({});
}
void MainWindow::syncAlbumStrip() {
    const QSignalBlocker blocker(m_albumStrip);
    const int count = qMax(m_library->rowCount(), m_library->total());
    m_albumStrip->setRange(0, qMax(0, count - 1));
    m_albumStrip->setEnabled(count > 1);
    if (!m_albumStrip->isSliderDown()) {
        m_albumStrip->setValue(m_pendingAlbumRow >= 0 ? m_pendingAlbumRow : m_flow->currentIndex());
    }
}
void MainWindow::selectAlbumOnStrip(int row) {
    m_initialAlbumFocused = true;
    if (row >= m_library->rowCount()) {
        if (row < m_library->total()) {
            m_pendingAlbumRow = row;
            m_library->loadNext();
        } else m_pendingAlbumRow = -1;
        return;
    }
    m_pendingAlbumRow = -1;
    m_flow->select(row, true);
}
int MainWindow::playingAlbumRow() const {
    for (int row = 0; row < m_library->rowCount(); ++row) {
        if (m_library->entry(row)->matchesPlayback(m_player)) return row;
    }
    return -1;
}
void MainWindow::focusInitialPlaybackAlbum() {
    if (m_initialAlbumFocused || (m_player.state != "pause" && m_player.state != "play")) return;
    const int row = playingAlbumRow();
    if (row >= 0) {
        m_initialAlbumFocused = true;
        m_flow->select(row, false);
        syncAlbumStrip();
    }
}
int MainWindow::returnAlbumRow() const {
    if (m_player.state != "play" || m_player.track.file.isEmpty() || m_flow->animating() ||
        m_trackDrawer || m_infoPanel || m_searchPanel->isVisible() || m_albumStrip->isSliderDown() ||
        m_pendingAlbumRow >= 0 || (m_pendingInspection && m_pendingInspection == m_drawerGeneration) ||
        QApplication::activePopupWidget() || QApplication::activeModalWidget()) return -1;
    const int row = playingAlbumRow();
    return row == m_flow->currentIndex() ? -1 : row;
}
void MainWindow::scheduleReturnToPlayback() {
    if (returnAlbumRow() < 0) m_snapBack.stop();
    else m_snapBack.start();
}
bool MainWindow::playShelfTrack(const Track &track) {
    if (!m_library->isTrackShelf() || track.file.isEmpty()) return false;
    QStringList files;
    for (int row = 0; row < m_library->rowCount(); ++row) {
        const auto *entry = m_library->entry(row);
        if (entry->kind == CoverEntry::TrackCover) files.append(entry->track.file);
        for (const auto &grouped : entry->groupedTracks) files.append(grouped.file);
    }
    if (!files.contains(track.file)) return false;
    QJsonObject body{{"file", track.file}, {"albumId", track.albumId},
                     {"queue", QJsonArray::fromStringList(files)}, {"continuous", false}};
    if (m_library->isFullSongShelf())
        body["browseContext"] = QJsonObject{{"trackShelf", "library"}, {"songBrowseSort", m_library->sortMode()},
                                           {"librarySource", m_librarySource}};
    command("/api/player/play", body);
    return true;
}
void MainWindow::showAlbum(int row, bool play) {
    m_initialAlbumFocused = true;
    const auto *selected = m_library->entry(row);
    if (!selected) return;
    m_snapBack.stop();
    if (selected->kind == CoverEntry::StationCover) {
        m_activeRadioStation = selected->station;
        QJsonObject body = selected->station;
        if (!selected->face.id.isEmpty()) body["stationId"] = selected->face.id;
        body["url"] = radioStreamUrl(selected->station);
        body["name"] = selected->face.title;
        command("/api/player/radio/play", body);
        return;
    }
    if (selected->kind == CoverEntry::AlbumCover && !selected->groupedTracks.isEmpty()) {
        if (play) {
            playShelfTrack(selected->groupedTracks.first());
        } else {
            showTracks(selected->face.title, selected->groupedTracks, selected->face.id, selected->face.year);
        }
        return;
    }
    if (selected->kind == CoverEntry::TrackCover) {
        const auto track = selected->track;
        if (play) {
            playShelfTrack(track);
        } else if (track.albumId.isEmpty()) {
            showTracks(track.title, {track});
        } else {
            showAlbumTracks({track.albumId, track.album, track.albumArtist, track.year, selected->face.artUrl, track.genre}, false);
        }
        return;
    }
    showAlbumTracks(selected->face, play);
}

void MainWindow::showAlbumTracks(Album album, bool play) {
    if (m_demo) {
        showTracks(album.title, {{"demo/track.flac", "Demonstration track", album.artist, album.title, album.id, album.year, 210, "1"}}, album.id, album.year);
        return;
    }
    const auto generation = ++m_drawerGeneration;
    if (!play) m_pendingInspection = generation;
    m_api->get(albumTracksPath(album.id),
        [this, album, play, generation](QJsonObject o, QString error) {
            if (generation != m_drawerGeneration) return;
            m_pendingInspection = 0;
            if (!error.isEmpty()) { setMessage(error); scheduleReturnToPlayback(); return; }
            QVector<Track> tracks;
            for (const auto &v : o["tracks"].toArray()) {
                auto track = Track::fromJson(v.toObject());
                track.albumId = album.id;
                if (track.albumArtist.isEmpty()) track.albumArtist = album.artist;
                if (track.genre.isEmpty()) track.genre = album.genre;
                tracks.append(std::move(track));
            }
            if (play && !tracks.isEmpty()) {
                QJsonArray queue; for (const auto &track : tracks) queue.append(track.file);
                command("/api/player/play", {{"file", tracks.first().file}, {"albumId", album.id}, {"queue", queue}, {"continuous", true}, {"browseContext", albumBrowseContext(*m_library, m_librarySource)}});
                scheduleReturnToPlayback();
            } else showTracks(album.title, tracks, album.id, album.year);
        });
}
void MainWindow::closeTrackDrawer() {
    closeMediaInfo();
    if (!m_trackDrawer) return;
    m_trackDrawer->close();
    m_trackDrawer = nullptr;
    m_drawerAlbumId.clear();
#ifdef Q_OS_MACOS
    preparePlaybackForCover();
#endif
    m_flow->setCaptionClearance(0);
    m_flow->setFocus();
    placeOverlays();
    scheduleReturnToPlayback();
}
void MainWindow::showTracks(const QString &title, const QVector<Track> &tracks, const QString &albumId, const QString &year) {
    closeTrackDrawer();
    auto *drawer = new TrackDrawer(m_flow, title, year, tracks, !albumId.isEmpty());
    m_trackDrawer = drawer;
    m_drawerAlbumId = albumId;
#ifdef Q_OS_MACOS
    if (m_api->isStandalone()) {
        auto *list = drawer->findChild<QListView *>();
        const auto prepare = [this, tracks](const QModelIndex &index) {
            if (index.isValid() && index.row() < tracks.size())
                schedulePlaybackPreparation({{"file", tracks.at(index.row()).file}});
        };
        connect(list, &QListView::entered, this, prepare);
        connect(list->selectionModel(), &QItemSelectionModel::currentChanged, this, prepare);
    }
#endif
    m_snapBack.stop();
    drawer->setPlayback(m_player);
    drawer->setReducedMotion(m_flow->reducedMotion());
    connect(drawer, &TrackDrawer::dismissRequested, this, &MainWindow::closeTrackDrawer);
    connect(drawer, &TrackDrawer::playRequested, this, [this, tracks, albumId](int row) {
        if (row < 0 || row >= tracks.size()) return;
        if (playShelfTrack(tracks[row])) return;
        QJsonArray queue;
        for (const auto &track : tracks) queue.append(track.file);
        command("/api/player/play", {{"file", tracks[row].file}, {"albumId", albumId},
                                     {"queue", queue}, {"continuous", !albumId.isEmpty()}, {"browseContext", albumBrowseContext(*m_library, m_librarySource)}});
    });
    connect(drawer, &TrackDrawer::trackActionsRequested, this, [this, tracks](int row, const QPoint &position) {
        if (row < 0 || row >= tracks.size()) return;
        showSubjectActions(position, {}, tracks[row], tracks, row);
    });
    connect(drawer, &TrackDrawer::albumFavouriteRequested, this, [this, albumId] {
        toggleFavourite(albumId, true);
    });
    connect(drawer, &TrackDrawer::trackFavouriteRequested, this, [this, tracks](int row) {
        if (row >= 0 && row < tracks.size()) toggleFavourite(tracks[row].file, false);
    });
    drawer->open();
    placeOverlays();
    refreshFavourites();
    updateFavouriteHearts();
}

namespace {
QString favouriteKey(const QString &id, bool album) { return (album ? "album:" : "track:") + id; }

QJsonArray trackIds(const QVector<Track> &tracks) {
    QJsonArray ids;
    for (const auto &track : tracks) if (!track.file.isEmpty()) ids.append(track.file);
    return ids;
}
}

void MainWindow::refreshFavourites() {
    if (m_demo || m_favouritesLoading || !m_pendingFavourites.isEmpty()) return;
    m_favouritesLoading = true;
    const auto revision = m_favouritesRevision;
    m_api->get("/api/library/favourites", [this, revision](QJsonObject o, QString error) {
        m_favouritesLoading = false;
        if (!error.isEmpty() || revision != m_favouritesRevision) return;
        m_albumFavourites.clear();
        m_trackFavourites.clear();
        for (const auto &value : o["albums"].toArray()) m_albumFavourites.insert(textValue(value));
        for (const auto &value : o["tracks"].toArray()) m_trackFavourites.insert(textValue(value));
        m_favouritesReady = true;
        updateFavouriteHearts();
    });
}

void MainWindow::updateFavouriteHearts() {
    if (m_trackDrawer) {
        const bool ready = m_favouritesReady || m_demo;
        m_trackDrawer->setAlbumFavourite(m_albumFavourites.contains(m_drawerAlbumId), ready);
        m_trackDrawer->setTrackFavourites(m_trackFavourites, ready);
    }
    syncCaptionHeart();
}

QPair<QString, bool> MainWindow::captionFavouriteSubject() const {
    const auto *entry = m_library->entry(m_flow->captionAlbumIndex());
    if (!entry || entry->kind == CoverEntry::StationCover) return {};
    if (entry->kind == CoverEntry::TrackCover) return {entry->track.file, false};
    if (m_flow->captionShowsPlayback() && !m_player.track.file.isEmpty()) return {m_player.track.file, false};
    return {entry->face.id, true};
}

void MainWindow::syncCaptionHeart() {
    const auto [id, album] = captionFavouriteSubject();
    const bool starred = (album ? m_albumFavourites : m_trackFavourites).contains(id);
    const QString label = (starred ? "Remove favourite " : "Favourite ") + QString(album ? "album" : "song");
    m_captionHeart->setIcon(playerIcon(starred ? PlayerIcon::FavouriteFilled : PlayerIcon::Favourite));
    m_captionHeart->setAccessibleName(label);
    m_captionHeart->setToolTip(label);
    m_captionHeart->setEnabled(m_favouritesReady || m_demo);
    m_captionHeart->setVisible(!id.isEmpty() && m_captionActions->isVisibleTo(m_flow));
}

#ifdef Q_OS_MACOS
void MainWindow::preparePlaybackForCover() {
    if (!m_api->isStandalone() || m_trackDrawer) return;
    const auto *entry = m_library->entry(m_flow->captionAlbumIndex());
    if (!entry || entry->kind == CoverEntry::StationCover) schedulePlaybackPreparation({});
    else if (entry->kind == CoverEntry::TrackCover) schedulePlaybackPreparation({{"file", entry->track.file}});
    else if (!entry->groupedTracks.isEmpty()) schedulePlaybackPreparation({{"file", entry->groupedTracks.first().file}});
    else schedulePlaybackPreparation({{"albumId", entry->face.id}});
}

void MainWindow::schedulePlaybackPreparation(const QJsonObject &candidate) {
    if (m_playbackCandidate == candidate) return;
    m_playbackCandidate = candidate;
    m_preparePlayback.start();
}
#endif

void MainWindow::toggleFavourite(const QString &id, bool album) {
    const auto key = favouriteKey(id, album);
    if (id.isEmpty() || (!m_favouritesReady && !m_demo) || m_pendingFavourites.contains(key)) {
        updateFavouriteHearts();
        return;
    }
    auto &favourites = album ? m_albumFavourites : m_trackFavourites;
    const bool starred = !favourites.contains(id);
    if (starred) favourites.insert(id);
    else favourites.remove(id);
    updateFavouriteHearts();
    if (m_demo) return;
    ++m_favouritesRevision;
    m_pendingFavourites.insert(key);
    m_api->post("/api/library/favourites", {{album ? "albumId" : "trackId", id}, {"starred", starred}},
        [this, key, id, album, starred](QJsonObject, QString error) {
            m_pendingFavourites.remove(key);
            if (error.isEmpty()) {
                if (!album && m_activeBrowse == "Songs" && m_songScope == "favourite") {
                    browseSongs();
                } else if (album && m_activeBrowse == "Albums" && m_albumScope == "favourite") {
                    browseAlbums(m_albumScope, m_albumSort);
                }
                return;
            }
            auto &favourites = album ? m_albumFavourites : m_trackFavourites;
            if (starred) favourites.remove(id);
            else favourites.insert(id);
            updateFavouriteHearts();
            setMessage(error);
        });
}

void MainWindow::showCaptionActions() {
    const auto *entry = m_library->entry(m_flow->captionAlbumIndex());
    if (!entry) return;
    const auto anchor = m_captionActions->mapToGlobal(QPoint(m_captionActions->width(), 0));
    if (entry->kind == CoverEntry::StationCover) {
        auto *menu = new FrostedMenu(m_flow, this);
        const auto row = m_flow->captionAlbumIndex();
        menu->addAction(playerIcon(PlayerIcon::Play), "Play station", this, [this, row] { showAlbum(row, true); });
        const auto stationId = textValue(entry->station["id"]);
        const auto streamUrl = radioStreamUrl(entry->station);
        if (!m_demo && (!stationId.isEmpty() || !streamUrl.isEmpty())) {
            const int stayRow = row + 1 < m_library->rowCount() ? row + 1 : row - 1;
            const auto *stayEntry = stayRow >= 0 ? m_library->entry(stayRow) : nullptr;
            const QJsonObject stayStation = stayEntry && stayEntry->kind == CoverEntry::StationCover ? stayEntry->station : QJsonObject{};
            menu->addAction(playerIcon(PlayerIcon::Close), "Remove saved station", this, [this, row, stationId, streamUrl, stayStation] {
                QJsonObject body;
                if (!stationId.isEmpty()) body["stationId"] = stationId;
                if (!streamUrl.isEmpty()) body["url"] = streamUrl;
                m_api->post("/api/library/radio/remove", body, [this, row, streamUrl, stayStation](QJsonObject, QString error) {
                    if (!error.isEmpty()) { setMessage(error); return; }
                    if (radioStreamUrl(m_activeRadioStation) == streamUrl) m_activeRadioStation = stayStation;
                    if (m_library->isRadioShelf()) {
                        m_restoreAlbumId.clear();
                        m_restoreRow = qMax(0, qMin(row, m_library->rowCount() - 2));
                        browseRadio(stayStation);
                    }
                });
            });
        }
        menu->addAction(playerIcon(PlayerIcon::Search), "Find internet radio", this, &MainWindow::showRadio);
        connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
        watchBrowsePopup(menu);
        menu->popup(anchor - QPoint(menu->sizeHint().width(), menu->sizeHint().height()));
        return;
    }
    if (entry->kind == CoverEntry::TrackCover) { showSubjectActions(anchor, {}, entry->track); return; }
    const auto *album = &entry->face;
    const bool playingHere = m_flow->captionShowsPlayback() && !m_player.track.file.isEmpty();
    if (!playingHere) { showSubjectActions(anchor, *album, {}); return; }
    auto track = m_player.track;
    if (track.albumArtist.isEmpty()) track.albumArtist = album->artist;
    if (track.genre.isEmpty()) track.genre = album->genre;
    if (track.year.isEmpty()) track.year = album->year;
    showSubjectActions(anchor, {}, track, {}, -1, *album);
}

void MainWindow::showSubjectActions(const QPoint &anchor, const Album &album, const Track &track,
                                    const QVector<Track> &list, int row, const Album &detailsAlbum) {
    const bool albumContext = !album.id.isEmpty();
    const auto id = albumContext ? album.id : track.file;
    auto *menu = new FrostedMenu(m_flow, this);
    menu->setAccessibleName(albumContext ? "Album actions" : "Song actions");
    auto *add = menu->addAction(albumContext ? "Add album to playlist" : "Add to playlist", this,
        [this, album, albumContext, track] {
            if (m_demo) return;
            if (!albumContext) { choosePlaylist({track.file}); return; }
            const auto generation = ++m_drawerGeneration;
            m_api->get(albumTracksPath(album.id),
                [this, generation](QJsonObject o, QString error) {
                    if (generation != m_drawerGeneration) return;
                    if (!error.isEmpty()) { setMessage(error); return; }
                    QVector<Track> tracks;
                    for (const auto &row : o["tracks"].toArray()) tracks.append(Track::fromJson(row.toObject()));
                    choosePlaylist(trackIds(tracks));
                });
        });
    add->setEnabled(!id.isEmpty() && !m_demo);
    menu->addAction("More info", this, [this, album, track, row] { showMediaInfo(album, track, row); });
    if (!detailsAlbum.id.isEmpty())
        menu->addAction("Album details", this, [this, detailsAlbum] { showMediaInfo(detailsAlbum, {}, -1); });
    if (!list.isEmpty()) {
        menu->addSeparator();
        menu->addAction("Save list as playlist", this, [this, list] { createPlaylist(trackIds(list)); });
    }
    watchBrowsePopup(menu);
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    menu->popup(anchor - QPoint(menu->sizeHint().width(), menu->sizeHint().height()));
}

void MainWindow::closeMediaInfo() {
    if (!m_infoPanel) return;
    m_infoPanel->close();
    m_infoPanel = nullptr;
    if (m_trackDrawer) m_trackDrawer->findChild<QListView *>()->setFocus();
    else m_flow->setFocus();
    scheduleReturnToPlayback();
}

void MainWindow::showMediaInfo(const Album &album, const Track &selected, int row) {
    closeMediaInfo();
    m_snapBack.stop();
    const bool isAlbum = !album.id.isEmpty();
    auto track = selected;
    if (track.bitRate <= 0. && track.file == m_player.track.file && m_player.state != "stop")
        track.bitRate = m_player.track.bitRate;
    auto *panel = new MediaInfoPanel(m_flow, isAlbum ? "Album Details" : "Track Details",
                                     isAlbum ? albumWithYear(album.title, album.year) : "More Info");
    m_infoPanel = panel;
    connect(panel, &MediaInfoPanel::dismissRequested, this, &MainWindow::closeMediaInfo);
    if (isAlbum) panel->setAlbum(album);
    else panel->setTrack(track, row);
    panel->setPlayback(m_player);
    placeOverlays();
    panel->show();
    panel->raise();
    panel->setFocus();

    const auto albumId = isAlbum ? album.id : track.albumId;
    if (albumId.isEmpty() || m_demo) return;
    const auto generation = m_drawerGeneration;
    m_api->get(albumTracksPath(albumId),
        [this, guard = QPointer<MediaInfoPanel>(panel), generation, isAlbum, album, track, row](QJsonObject o, QString error) {
            if (!guard || guard != m_infoPanel || generation != m_drawerGeneration || !error.isEmpty()) return;
            QVector<Track> tracks;
            for (const auto &v : o["tracks"].toArray()) tracks.append(Track::fromJson(v.toObject()));
            if (isAlbum) {
                auto enriched = album;
                if (enriched.genre.isEmpty() && !tracks.isEmpty()) enriched.genre = tracks.front().genre;
                guard->setAlbum(enriched, &tracks);
                return;
            }
            for (auto &detail : tracks) {
                if (detail.file != track.file) continue;
                for (auto field : {&Track::title, &Track::artist, &Track::albumArtist, &Track::singer, &Track::composer,
                                   &Track::album, &Track::genre, &Track::year, &Track::codec, &Track::trackNumber}) {
                    if ((detail.*field).isEmpty()) detail.*field = track.*field;
                }
                if (detail.duration <= 0.) detail.duration = track.duration;
                if (detail.bitRate <= 0.) detail.bitRate = track.bitRate;
                guard->setTrack(detail, row);
                break;
            }
        });
}

void MainWindow::choosePlaylist(const QJsonArray &ids) {
    if (ids.isEmpty()) return;
    const auto generation = ++m_drawerGeneration;
    m_api->get("/api/library/playlists", [this, ids, generation](QJsonObject o, QString error) {
        if (generation != m_drawerGeneration) return;
        if (!error.isEmpty()) { setMessage(error); return; }
        const auto playlists = o["playlists"].toArray();
        QStringList labels{"New playlist"};
        for (const auto &entry : playlists) labels.append(textValue(entry.toObject()["name"]));
        QInputDialog dialog(this);
        dialog.setWindowTitle("Add to playlist");
        dialog.setLabelText("Playlist");
        dialog.setComboBoxItems(labels);
        dialog.setComboBoxEditable(false);
        const bool accepted = dialog.exec() == QDialog::Accepted;
        const auto *combo = dialog.findChild<QComboBox *>();
        const int row = combo ? combo->currentIndex() : -1;
        scheduleReturnToPlayback();
        if (!accepted) return;
        if (row == 0) createPlaylist(ids);
        else if (row > 0) appendToPlaylist(textValue(playlists[row - 1].toObject()["id"]), ids, 0);
    });
}
void MainWindow::createPlaylist(const QJsonArray &ids) {
    bool accepted = false;
    const auto name = QInputDialog::getText(this, "New playlist", "Name", QLineEdit::Normal, {}, &accepted).trimmed();
    scheduleReturnToPlayback();
    if (accepted && !name.isEmpty()) command("/api/library/playlists", {{"name", name}, {"trackIds", ids}});
}
void MainWindow::appendToPlaylist(const QString &id, const QJsonArray &tracks, int row) {
    if (id.isEmpty() || row >= tracks.size()) return;
    m_api->post("/api/library/playlists/tracks", {{"playlistId", id}, {"trackId", tracks[row]}},
        [this, id, tracks, row](QJsonObject, QString error) {
            if (!error.isEmpty()) { setMessage(error); return; }
            appendToPlaylist(id, tracks, row + 1);
        });
}

void MainWindow::showCollection(QString title, QString path, QString key, QString filterPrefix, QString sort) {
    if (m_demo) { setMessage("Connect a backend to browse " + title); return; }
    const auto generation = ++m_drawerGeneration;
    m_pendingInspection = generation;
    m_snapBack.stop();
    m_api->get(path, [this, title, key, filterPrefix, sort, generation](QJsonObject o, QString error) {
        if (generation != m_drawerGeneration) return;
        m_pendingInspection = 0;
        if (!error.isEmpty()) { setMessage(error); scheduleReturnToPlayback(); return; }
        const auto rows = o[key].toArray();
        auto *dialog = new QDialog(this); dialog->setAttribute(Qt::WA_DeleteOnClose); dialog->setWindowTitle(title); dialog->resize(500, 500);
        auto *layout = new QVBoxLayout(dialog); auto *list = new QListView(dialog); auto *model = new QStandardItemModel(list);
        list->setModel(model); list->setUniformItemSizes(true); layout->addWidget(list);
#ifndef Q_OS_MACOS
        QScroller::grabGesture(list->viewport(), QScroller::TouchGesture);
#endif
        for (const auto &v : rows) {
            const auto row = v.toObject(); const auto name = row.contains("year") ? textValue(row["year"]) : row.isEmpty() ? textValue(v) : textValue(row["name"]);
            auto *item = new QStandardItem(name); item->setEditable(false); item->setSizeHint(QSize(200, 40));
            item->setData(filterPrefix == "playlist:" ? textValue(row["id"]) : name, Qt::UserRole); model->appendRow(item);
        }
        connect(dialog, &QDialog::finished, this, [this] { QTimer::singleShot(0, this, &MainWindow::scheduleReturnToPlayback); });
        const auto chooseItem = [this, model, filterPrefix, sort, dialog](const QModelIndex &i) {
            if (!i.isValid() || dialog->result() == QDialog::Accepted) return;
            const auto value = model->item(i.row())->data(Qt::UserRole).toString(); dialog->accept();
            if (filterPrefix == "playlist:") {
                m_currentPlaylistId = value;
                selectBrowseTab("Playlists");
                browsePlaylistShelf();
            } else {
                const auto filter = filterPrefix + value;
                if (filterPrefix == "artist:" || filterPrefix == "composer:") {
                    selectBrowseTab("Artists");
                    m_artistFilter = filter;
                } else selectBrowseTab("More");
                browseAlbums(filter, sort);
            }
        };
        connect(list, &QListView::clicked, dialog, chooseItem);
        connect(list, &QListView::activated, dialog, chooseItem);
        auto *close = new QDialogButtonBox(QDialogButtonBox::Close, dialog); layout->addWidget(close);
        connect(close, &QDialogButtonBox::rejected, dialog, &QDialog::reject); dialog->open();
    }, 30000);
}
void MainWindow::showRadio() {
    if (m_demo) { setMessage("Demo mode · radio needs a PiTunes server"); return; }
    auto *dialog = new RadioDialog(m_api, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &RadioDialog::playRequested, this, [this](const QJsonObject &station) {
        m_activeRadioStation = station;
        command("/api/player/radio/play", station);
        browseRadio(station);
    });
    connect(dialog, &QDialog::finished, this, [this](int result) {
        if (result != QDialog::Accepted && m_library->isRadioShelf()) browseRadio(m_activeRadioStation);
        QTimer::singleShot(0, this, &MainWindow::scheduleReturnToPlayback);
    });
    dialog->setWindowModality(Qt::ApplicationModal);
    dialog->show();
}
}
