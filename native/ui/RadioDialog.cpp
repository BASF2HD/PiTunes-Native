#include "RadioDialog.h"
#include "PlayerIcons.h"
#include "SmoothControls.h"
#include "TouchKeyboard.h"
#include "WheelList.h"
#include "models/Domain.h"
#include <QEvent>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QScroller>
#include <QShortcut>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>
#include <functional>

namespace PiTunes {
namespace {
constexpr int stationRole = Qt::UserRole + 1;
constexpr int logoRole = Qt::UserRole + 2;
constexpr int stationHeight = 56;
constexpr int pageSize = 24;
constexpr int maxSearchRows = 240;

QRect rowHeartRect(const QRect &row) {
    return QRect(row.right() - 36, row.top() + (row.height() - 28) / 2, 28, 28);
}

QRect rowPlayRect(const QRect &row) {
    return QRect(row.right() - 70, row.top() + (row.height() - 28) / 2, 28, 28);
}

class StationDelegate : public QStyledItemDelegate {
public:
    StationDelegate(ArtworkCache &artwork, std::function<bool(const QJsonObject &)> isSaved,
                    const QPoint &hoverPos, QListView *parent)
        : QStyledItemDelegate(parent), m_artwork(artwork), m_isSaved(std::move(isSaved)), m_hoverPos(hoverPos) {}

    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return {0, stationHeight}; }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const auto station = index.data(stationRole).toJsonObject();
        const auto name = index.data().toString();
        QStringList details;
        const auto genre = textValue(station["genre"]);
        details << (genre.isEmpty() ? QString("Internet radio") : genre);
        for (const auto key : {"country", "codec"}) {
            const auto value = textValue(station[key]);
            if (!value.isEmpty() && value.compare("unknown", Qt::CaseInsensitive) != 0) details << value;
        }
        const int bitrate = int(numberValue(station["bitrate"]));
        if (bitrate > 0) details << QString("%1 kbps").arg(bitrate);
        const QRect row = option.rect;
        const QRect logo(row.left() + 9, row.top() + 8, 40, 40);
        const QRect playBtn = rowPlayRect(row);
        const QRect heartBtn = rowHeartRect(row);
        const bool saved = m_isSaved ? m_isSaved(station) : false;
        const bool playHover = m_hoverPos.x() >= 0 && playBtn.contains(m_hoverPos);
        const bool heartHover = m_hoverPos.x() >= 0 && heartBtn.contains(m_hoverPos);
        painter->save();
        painter->setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
        if (option.state & QStyle::State_Selected) painter->fillRect(row, QColor("#30394a"));
        else if (option.state & QStyle::State_MouseOver) painter->fillRect(row, QColor("#252c39"));
        painter->setPen(QColor("#2d3442"));
        painter->drawLine(row.bottomLeft(), row.bottomRight());
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor("#424c60"));
        painter->drawRoundedRect(logo, 4, 4);
        const auto *art = m_artwork.find(index.data(logoRole).toString());
        painter->setPen(QColor("#f4f5fa"));
        if (art) {
            const QSize size = art->cover.size().scaled(logo.size(), Qt::KeepAspectRatio);
            QRect image(QPoint(), size);
            image.moveCenter(logo.center());
            painter->drawImage(image, art->cover);
        } else {
            const auto words = name.simplified().split(' ');
            const auto initials = words.size() > 1 ? words[0].left(1) + words[1].left(1) : name.left(2);
            painter->drawText(logo, Qt::AlignCenter, initials.toUpper());
        }
        const auto text = row.adjusted(59, 7, -80, -7);
        auto font = option.font;
        font.setBold(true);
        painter->setFont(font);
        painter->drawText(text, Qt::AlignTop, painter->fontMetrics().elidedText(name, Qt::ElideRight, text.width()));
        font.setPixelSize(12);
        font.setBold(false);
        painter->setFont(font);
        painter->setPen(QColor("#b5bfd2"));
        painter->drawText(text, Qt::AlignBottom, painter->fontMetrics().elidedText(details.join(" · "), Qt::ElideRight, text.width()));

        // Per-row Play button
        painter->setPen(QPen(playHover ? QColor("#8393b0") : QColor("#404a5c"), 1.0));
        painter->setBrush(playHover ? QColor("#3d495f") : QColor("#242b38"));
        painter->drawEllipse(playBtn);
        playerIcon(PlayerIcon::Play).paint(painter, playBtn.adjusted(8, 7, -6, -7), Qt::AlignCenter);

        // Per-row Save Heart button
        painter->setPen(QPen(heartHover ? QColor("#8393b0") : QColor("#404a5c"), 1.0));
        painter->setBrush(heartHover ? QColor("#3d495f") : QColor("#242b38"));
        painter->drawEllipse(heartBtn);
        playerIcon(saved ? PlayerIcon::FavouriteFilled : PlayerIcon::Favourite, true)
            .paint(painter, heartBtn.adjusted(6, 6, -6, -6), Qt::AlignCenter);

        painter->restore();
    }
private:
    ArtworkCache &m_artwork;
    std::function<bool(const QJsonObject &)> m_isSaved;
    const QPoint &m_hoverPos;
};

class RadioTitleBar : public QWidget {
public:
    explicit RadioTitleBar(QDialog *dialog) : QWidget(dialog), m_dialog(dialog) {
        setObjectName("radioTitleBar");
        setCursor(Qt::SizeAllCursor);
    }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() != Qt::LeftButton || !m_dialog) { QWidget::mousePressEvent(event); return; }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        m_offset = event->globalPosition().toPoint() - m_dialog->pos();
#else
        m_offset = event->globalPos() - m_dialog->pos();
#endif
#ifdef Q_OS_MACOS
        m_manualMove = true;
#else
        auto *window = m_dialog->windowHandle();
        m_manualMove = !window || QGuiApplication::platformName() == "offscreen" || !window->startSystemMove();
#endif
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        if (!m_manualMove || !m_dialog || !(event->buttons() & Qt::LeftButton)) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        m_dialog->move(event->globalPosition().toPoint() - m_offset);
#else
        m_dialog->move(event->globalPos() - m_offset);
#endif
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) m_manualMove = false;
        QWidget::mouseReleaseEvent(event);
    }

private:
    QDialog *m_dialog;
    QPoint m_offset;
    bool m_manualMove = false;
};
}

RadioDialog::RadioDialog(ApiClient *api, QWidget *parent)
    : QDialog(parent), m_api(api), m_artwork(api, 4, this, 64) {
    setWindowTitle("Internet radio");
    setObjectName("radioDialog");
    constexpr QSize defaultSize(560, 440);
    constexpr QSize minDialogSize(320, 300);
    const auto *screen = parent ? parent->screen() : QGuiApplication::primaryScreen();
    if (screen) {
        const auto available = screen->availableGeometry();
        const auto bounds = parent && parent->isVisible() ? available.intersected(parent->frameGeometry()) : available;
        const auto maxFit = (bounds.size() - QSize(16, 16)).expandedTo(QSize(280, 260));
        const auto size = defaultSize.boundedTo(maxFit);
        setMinimumSize(minDialogSize.boundedTo(size));
        setMaximumSize(maxFit);
        resize(size);
        move(bounds.center() - QPoint(size.width() / 2, size.height() / 2));
    } else {
        setMinimumSize(minDialogSize);
        resize(defaultSize);
    }
    setWindowFlags(windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setStyleSheet(
        "QDialog#radioDialog { background: transparent; color: #f4f5fa; }"
        "QFrame#radioSurface { background: #12151d; border: 1px solid #343b49; border-radius: 6px; font-size: 13px; }"
        "QWidget#radioTitleBar, QLabel { background: transparent; color: #bac3d3; font-size: 13px; }"
        "QLabel#radioHeading { color: #f2f4fb; font-size: 14px; font-weight: 600; }"
        "QToolButton#radioClose { background: #212734; border: 0; border-radius: 12px; }"
        "QToolButton#radioClose:hover, QToolButton#radioClose:focus { background: #414a5c; }"
        "QListView { background: #191e28; border: 1px solid #333d4f; border-radius: 4px; outline: 0; }"
        "QLineEdit, QPushButton { color: white; background: #202631; border: 1px solid #404a5c; border-radius: 5px; padding: 5px 8px; font-size: 13px; outline: none; }"
        "QPushButton:hover, QPushButton:focus { border-color: #8393b0; }"
        "QPushButton:disabled { color: #8993a5; }");
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *surface = new QFrame(this);
    surface->setObjectName("radioSurface");
    outer->addWidget(surface);
    auto *layout = new QVBoxLayout(surface);
    layout->setContentsMargins(12, 9, 12, 10);
    layout->setSpacing(8);
    auto *titleBar = new RadioTitleBar(this);
    auto *titleLayout = new QHBoxLayout(titleBar);
    titleLayout->setContentsMargins(2, 0, 0, 2);
    auto *titleText = new QLabel(windowTitle(), titleBar);
    titleText->setObjectName("radioHeading");
    titleText->setAttribute(Qt::WA_TransparentForMouseEvents);
    titleLayout->addWidget(titleText, 1);
    auto *headerClose = new SmoothCircleToolButton(SmoothCircleToolButton::Style::FilledClose, titleBar);
    headerClose->setObjectName("radioClose");
    headerClose->setAccessibleName("Close radio");
    headerClose->setToolTip("Close");
    headerClose->setIcon(playerIcon(PlayerIcon::Close));
    headerClose->setIconSize(QSize(12, 12));
    headerClose->setFixedSize(24, 24);
    headerClose->setCursor(Qt::ArrowCursor);
    titleLayout->addWidget(headerClose);
    connect(headerClose, &QToolButton::clicked, this, &QDialog::reject);
    layout->addWidget(titleBar);
    auto *search = new QHBoxLayout;
    m_query = new QLineEdit(this);
    m_query->setPlaceholderText("Search radio stations");
    m_query->setAccessibleName("Search radio stations");
    m_query->setClearButtonEnabled(true);
    m_query->setMaxLength(160);
    auto *find = new QPushButton(playerIcon(PlayerIcon::Search), "Search", this);
    auto *keyboardToggle = new QPushButton("⌨", this);
    keyboardToggle->setAccessibleName("Open radio search keyboard");
    auto *saved = new QPushButton("Saved stations", this);
    search->addWidget(m_query, 1);
    search->addWidget(keyboardToggle);
    search->addWidget(find);
    search->addWidget(saved);
    layout->addLayout(search);

    m_status = new QLabel(this);
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    m_list = new WheelList(this);
    m_list->setAccessibleName("Radio stations");
    m_list->setUniformItemSizes(true);
    m_list->setMouseTracking(true);
    m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->viewport()->installEventFilter(this);
#ifndef Q_OS_MACOS
    QScroller::grabGesture(m_list->viewport(), QScroller::TouchGesture);
#endif
    m_model = new QStandardItemModel(m_list);
    m_list->setModel(m_model);
    m_list->setItemDelegate(new StationDelegate(m_artwork, [this](const QJsonObject &s) { return isSaved(s); }, m_hoverPos, m_list));
    layout->addWidget(m_list, 1);

    auto *actions = new QHBoxLayout;
    m_more = new QPushButton("Load more", this);
    m_play = new QPushButton(playerIcon(PlayerIcon::Play), "Play station", this);
    m_save = new QPushButton("Save station", this);
    auto *close = new QPushButton("Close", this);
    for (auto *button : {find, keyboardToggle, saved, m_more, m_play, m_save, close}) button->setAutoDefault(false);
    actions->addWidget(m_more);
    actions->addStretch();
    actions->addWidget(m_play);
    actions->addWidget(m_save);
    actions->addWidget(close);
    layout->addLayout(actions);

    auto *keyboard = new TouchKeyboard(this);
    keyboard->setObjectName("radioKeyboard");
    layout->addWidget(keyboard);
    keyboard->watch(m_query, false);
    connect(keyboardToggle, &QPushButton::clicked, this, [this, keyboard] {
        if (keyboard->isVisible()) keyboard->hide();
        else keyboard->openFor(m_query);
    });

    const auto submit = [this, keyboard] {
        keyboard->hide();
        loadStations(m_query->text().trimmed());
    };
    connect(find, &QPushButton::clicked, this, submit);
    connect(m_query, &QLineEdit::returnPressed, this, submit);
    connect(saved, &QPushButton::clicked, this, [this] { loadStations({}); });
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_play, &QPushButton::clicked, this, &RadioDialog::playSelected);
    connect(m_list, &QListView::doubleClicked, this, &RadioDialog::playSelected);
    auto *playFromList = new QShortcut(QKeySequence(Qt::Key_Return), m_list);
    playFromList->setContext(Qt::WidgetWithChildrenShortcut);
    connect(playFromList, &QShortcut::activated, this, &RadioDialog::playSelected);
    connect(m_save, &QPushButton::clicked, this, &RadioDialog::saveSelected);
    connect(m_more, &QPushButton::clicked, this, [this] { loadStations(m_search, m_nextOffset); });
    connect(m_list->selectionModel(), &QItemSelectionModel::currentChanged, this, &RadioDialog::syncActions);
    connect(m_list->verticalScrollBar(), &QScrollBar::valueChanged, this, &RadioDialog::prefetchVisible);
    connect(&m_artwork, &ArtworkCache::ready, m_list->viewport(), QOverload<>::of(&QWidget::update));
    connect(this, &QDialog::finished, this, [this] {
        ++m_generation;
        if (m_listReply) m_listReply->abort();
    });
    loadStations({});
    m_query->setFocus();
}

void RadioDialog::loadStations(const QString &query, int offset) {
    const auto generation = ++m_generation;
    if (m_listReply) m_listReply->abort();
    m_search = query;
    m_more->setVisible(false);
    if (offset == 0) {
        m_model->clear();
        m_lastPrefetch.clear();
        m_artwork.prefetch({});
    }
    const bool saved = query.isEmpty();
    m_status->setText(saved ? "Loading saved stations…" : "Searching stations…");
    const auto path = saved ? QString("/api/library/radio")
        : QString("/api/library/radio/search?limit=%1&offset=%2&q=%3")
            .arg(pageSize).arg(offset).arg(QString::fromUtf8(QUrl::toPercentEncoding(query)));
    const QPointer<RadioDialog> guard(this);
    m_listReply = m_api->get(path, [guard, generation, saved, offset](QJsonObject response, QString error) {
        if (!guard || guard->m_generation != generation) return;
        guard->m_listReply.clear();
        if (!error.isEmpty()) {
            guard->m_status->setText(error);
            guard->m_more->setVisible(offset > 0);
            return;
        }
        const auto stations = response["stations"].toArray();
        if (saved) {
            guard->m_savedUuids.clear();
            guard->m_savedUrls.clear();
            guard->m_savedIdsByUuid.clear();
            guard->m_savedIdsByUrl.clear();
        }
        for (const auto &value : stations) {
            const auto station = value.toObject();
            if (radioStreamUrl(station).isEmpty()) continue;
            if (saved) guard->rememberSaved(station);
            auto *item = new QStandardItem(textValue(station["name"]));
            item->setEditable(false);
            item->setData(station, stationRole);
            item->setData(radioArtworkPath(station), logoRole);
            guard->m_model->appendRow(item);
        }
        if (!guard->m_list->currentIndex().isValid()) guard->m_list->setCurrentIndex(guard->m_model->index(0, 0));
        guard->m_nextOffset = offset + pageSize;
        guard->m_more->setVisible(!saved && boolValue(response["hasMore"]) && guard->m_nextOffset < maxSearchRows);
        guard->m_status->setText(guard->m_model->rowCount() ? (saved ? "Saved stations" : "Search results")
                                                          : (saved ? "No saved stations" : "No stations found"));
        guard->syncActions();
        guard->prefetchVisible();
    }, 45000);
    syncActions();
}

void RadioDialog::rememberSaved(const QJsonObject &station) {
    const auto stationId = textValue(station["id"]);
    const auto uuid = textValue(station["externalUuid"]);
    const auto url = radioStreamUrl(station);
    if (!uuid.isEmpty()) {
        m_savedUuids.insert(uuid);
        if (!stationId.isEmpty()) m_savedIdsByUuid.insert(uuid, stationId);
    }
    if (!url.isEmpty()) {
        m_savedUrls.insert(url);
        if (!stationId.isEmpty()) m_savedIdsByUrl.insert(url, stationId);
    }
}

void RadioDialog::forgetSaved(const QJsonObject &station) {
    const auto uuid = textValue(station["externalUuid"]);
    const auto url = radioStreamUrl(station);
    if (!uuid.isEmpty()) {
        m_savedUuids.remove(uuid);
        m_savedIdsByUuid.remove(uuid);
    }
    if (!url.isEmpty()) {
        m_savedUrls.remove(url);
        m_savedIdsByUrl.remove(url);
    }
}

QString RadioDialog::savedStationId(const QJsonObject &station) const {
    const auto direct = textValue(station["id"]);
    if (!direct.isEmpty()) return direct;
    const auto uuid = textValue(station["externalUuid"]);
    if (!uuid.isEmpty() && m_savedIdsByUuid.contains(uuid)) return m_savedIdsByUuid.value(uuid);
    const auto url = radioStreamUrl(station);
    if (!url.isEmpty() && m_savedIdsByUrl.contains(url)) return m_savedIdsByUrl.value(url);
    return {};
}

bool RadioDialog::isSaved(const QJsonObject &station) const {
    return m_search.isEmpty() || m_savedUuids.contains(textValue(station["externalUuid"])) || m_savedUrls.contains(radioStreamUrl(station));
}

void RadioDialog::syncActions() {
    const auto index = m_list->currentIndex();
    const bool saved = index.isValid() && isSaved(index.data(stationRole).toJsonObject());
    m_play->setEnabled(index.isValid());
    m_save->setText(saved ? "Remove station" : "Save station");
    m_save->setEnabled(index.isValid() && !m_saving);
}

void RadioDialog::playRow(const QModelIndex &index) {
    const auto station = index.data(stationRole).toJsonObject();
    if (station.isEmpty()) return;
    QJsonObject body = station;
    body["url"] = radioStreamUrl(station);
    body["name"] = station["name"];
    const auto id = textValue(station["id"]);
    if (m_search.isEmpty() && !id.isEmpty()) body["stationId"] = id;
    emit playRequested(body);
    accept();
}

void RadioDialog::playSelected() {
    playRow(m_list->currentIndex());
}

void RadioDialog::saveRow(const QModelIndex &index) {
    const auto station = index.data(stationRole).toJsonObject();
    if (station.isEmpty() || m_saving) return;
    if (isSaved(station)) {
        QJsonObject payload;
        const auto id = savedStationId(station);
        const auto url = radioStreamUrl(station);
        if (!id.isEmpty()) payload["stationId"] = id;
        if (!url.isEmpty()) payload["url"] = url;
        m_saving = true;
        m_status->setText("Removing " + textValue(station["name"]) + "…");
        syncActions();
        const auto generation = m_generation;
        const int row = index.row();
        const QPointer<RadioDialog> guard(this);
        m_api->post("/api/library/radio/remove", payload, [guard, station, generation, row](QJsonObject, QString error) {
            if (!guard) return;
            guard->m_saving = false;
            if (error.isEmpty()) {
                guard->forgetSaved(station);
                if (guard->m_generation == generation) {
                    if (guard->m_search.isEmpty() && row >= 0 && row < guard->m_model->rowCount()) {
                        guard->m_model->removeRow(row);
                        guard->m_lastPrefetch.clear();
                        guard->prefetchVisible();
                    }
                    guard->m_status->setText(textValue(station["name"]) + " removed");
                }
                guard->m_list->viewport()->update();
            } else if (guard->m_generation == generation) {
                guard->m_status->setText(error);
            }
            guard->syncActions();
        }, 45000);
        return;
    }
    auto payload = station;
    payload.remove("id");
    m_saving = true;
    m_status->setText("Saving " + textValue(station["name"]) + "…");
    syncActions();
    const auto generation = m_generation;
    const QPointer<RadioDialog> guard(this);
    m_api->post("/api/library/radio/stations", payload, [guard, station, generation](QJsonObject response, QString error) {
        if (!guard) return;
        guard->m_saving = false;
        if (error.isEmpty() && response["station"].isObject()) {
            guard->rememberSaved(response["station"].toObject());
            guard->rememberSaved(station);
            if (guard->m_generation == generation) guard->m_status->setText(textValue(station["name"]) + " saved");
            else if (guard->m_search.isEmpty()) guard->loadStations({});
            guard->m_list->viewport()->update();
        } else if (guard->m_generation == generation) {
            guard->m_status->setText(error.isEmpty() ? "The station could not be saved." : error);
        }
        guard->syncActions();
    }, 45000);
}

void RadioDialog::saveSelected() {
    saveRow(m_list->currentIndex());
}

void RadioDialog::prefetchVisible() {
    const int start = qMax(0, m_list->indexAt(QPoint(4, 0)).row());
    const int end = qMin(m_model->rowCount(), start + m_list->viewport()->height() / stationHeight + 2);
    QStringList keys;
    for (int row = start; row < end; ++row) {
        const auto key = m_model->index(row, 0).data(logoRole).toString();
        if (!key.isEmpty()) keys.append(key);
    }
    keys.removeDuplicates();
    if (keys == m_lastPrefetch) return;
    m_lastPrefetch = keys;
    m_artwork.prefetch(keys);
}

bool RadioDialog::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_list->viewport()) {
        if (event->type() == QEvent::Resize) {
            QTimer::singleShot(0, this, &RadioDialog::prefetchVisible);
        } else if (event->type() == QEvent::MouseMove) {
            auto *mouse = static_cast<QMouseEvent *>(event);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            const QPoint pos = mouse->position().toPoint();
#else
            const QPoint pos = mouse->pos();
#endif
            m_hoverPos = pos;
            const auto index = m_list->indexAt(pos);
            const bool onButton = index.isValid() &&
                (rowPlayRect(m_list->visualRect(index)).contains(pos) ||
                 rowHeartRect(m_list->visualRect(index)).contains(pos));
            m_list->viewport()->setCursor(onButton ? Qt::PointingHandCursor : Qt::ArrowCursor);
            m_list->viewport()->update();
        } else if (event->type() == QEvent::Leave) {
            m_hoverPos = {-1, -1};
            m_list->viewport()->unsetCursor();
            m_list->viewport()->update();
        } else if (event->type() == QEvent::MouseButtonRelease) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                const QPoint pos = mouse->position().toPoint();
#else
                const QPoint pos = mouse->pos();
#endif
                const auto index = m_list->indexAt(pos);
                if (index.isValid()) {
                    const QRect rect = m_list->visualRect(index);
                    if (rowPlayRect(rect).contains(pos)) {
                        m_list->setCurrentIndex(index);
                        playRow(index);
                        return true;
                    }
                    if (rowHeartRect(rect).contains(pos)) {
                        m_list->setCurrentIndex(index);
                        saveRow(index);
                        return true;
                    }
                }
            }
        }
    }
    return QDialog::eventFilter(watched, event);
}
} // namespace PiTunes
