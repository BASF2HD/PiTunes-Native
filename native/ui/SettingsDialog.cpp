#include "SettingsDialog.h"
#include "PerformanceMonitor.h"
#include "PlayerIcons.h"
#include "SmoothControls.h"
#include "TouchKeyboard.h"
#include "audio/Equalizer.h"
#include "models/Domain.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QFrame>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QFileDialog>
#include <QFileInfo>
#include <QRegularExpression>
#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonArray>
#include <QLabel>
#include <QListView>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSettings>
#include <QSlider>
#include <QCoreApplication>
#include <QDir>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QStyleOptionSpinBox>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <QWindow>
#include <QScrollArea>
#include <QScreen>
#include <QGuiApplication>
#include <QTimer>
#include <array>
#include <cmath>
#include <cstddef>
#ifdef Q_OS_MACOS
#include <CoreAudio/CoreAudio.h>
#include <QHostAddress>
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace PiTunes {
namespace {
void chooseMusicFolder(ApiClient *api, QLineEdit *field, QWidget *parent) {
    if (api->isStandalone()) {
        const auto folder = QFileDialog::getExistingDirectory(parent, "Choose music folder", field->text());
        if (!folder.isEmpty()) field->setText(folder);
        return;
    }
    auto *dialog = new QDialog(parent);
    dialog->setWindowTitle("Choose music folder");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(510, 395);
    auto *layout = new QVBoxLayout(dialog);
    auto *path = new QLabel(dialog);
    path->setTextFormat(Qt::PlainText);
    path->setWordWrap(true);
    layout->addWidget(path);
    auto *folders = new QListWidget(dialog);
    layout->addWidget(folders, 1);
    auto *status = new QLabel(dialog);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto *row = new QHBoxLayout;
    auto *up = new QPushButton("Up", dialog);
    auto *choose = new QPushButton("Choose this folder", dialog);
    auto *cancel = new QPushButton("Cancel", dialog);
    row->addWidget(up); row->addStretch(); row->addWidget(choose); row->addWidget(cancel);
    layout->addLayout(row);
    const QPointer<QDialog> guard(dialog);
    const auto load = [=](const QString &folder) {
        up->setEnabled(false);
        choose->setEnabled(false);
        folders->clear();
        status->setText("Loading folders…");
        api->get("/api/filesystem/browse?path=" + QString::fromUtf8(QUrl::toPercentEncoding(folder)),
            [=](QJsonObject response, QString error) {
                if (!guard) return;
                status->setText(error);
                if (!error.isEmpty()) {
                    up->setProperty("parentPath", QString());
                    up->setEnabled(!folder.isEmpty());
                    return;
                }
                path->setText(textValue(response["path"]));
                const auto parentPath = textValue(response["parent"]);
                up->setProperty("parentPath", parentPath);
                up->setEnabled(!parentPath.isEmpty());
                choose->setEnabled(!path->text().isEmpty());
                for (const auto &value : response["entries"].toArray()) {
                    const auto entry = value.toObject();
                    auto *item = new QListWidgetItem(textValue(entry["name"]), folders);
                    item->setData(Qt::UserRole, textValue(entry["path"]));
                    if (!boolValue(entry["readable"])) item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
                }
            });
    };
    QObject::connect(up, &QPushButton::clicked, dialog, [=] { load(up->property("parentPath").toString()); });
    QObject::connect(folders, &QListWidget::itemActivated, dialog, [=](QListWidgetItem *item) {
        const auto next = item->data(Qt::UserRole).toString();
        load(next);
    });
    QObject::connect(choose, &QPushButton::clicked, dialog, [=] { field->setText(path->text()); dialog->accept(); });
    QObject::connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    load(field->text().trimmed());
    dialog->open();
}

class SettingsComboBox : public QComboBox {
public:
    SettingsComboBox(QTabBar *tabs, QWidget *parent) : QComboBox(parent), m_tabs(tabs) {
        setItemDelegate(new QStyledItemDelegate(this));
    }

    void showPopup() override {
        QFont f = font();
        f.setPixelSize(13);
        f.setWeight(QFont::Normal);
        view()->setFont(f);
        auto *popup = view()->window();
        popup->installEventFilter(this);
        m_pressedTab = -1;
        QComboBox::showPopup();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            auto *popup = view()->window();
            if (watched == popup && mouse->button() == Qt::LeftButton) {
                const int tab = popup->rect().contains(popup->mapFromGlobal(mouse->globalPos()))
                    ? -1 : m_tabs->tabAt(m_tabs->mapFromGlobal(mouse->globalPos()));
                if (tab >= 0 && m_tabs->isTabEnabled(tab)) {
                    if (event->type() == QEvent::MouseButtonPress) m_pressedTab = tab;
                    else if (m_pressedTab == tab) {
                        popup->setAttribute(Qt::WA_NoMouseReplay);
                        hidePopup();
                        m_tabs->setCurrentIndex(tab);
                    }
                    return true;
                }
                m_pressedTab = -1;
            }
        }
        return QComboBox::eventFilter(watched, event);
    }

private:
    QTabBar *m_tabs;
    int m_pressedTab = -1;
};

class FontSizeSpinBox : public QSpinBox {
public:
    using QSpinBox::QSpinBox;

protected:
    void paintEvent(QPaintEvent *event) override {
        QSpinBox::paintEvent(event);
        QStyleOptionSpinBox option;
        initStyleOption(&option);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        for (const auto button : {QStyle::SC_SpinBoxUp, QStyle::SC_SpinBoxDown}) {
            const bool up = button == QStyle::SC_SpinBoxUp;
            const auto available = up ? StepUpEnabled : StepDownEnabled;
            const auto center = style()->subControlRect(QStyle::CC_SpinBox, &option, button, this).center();
            const int direction = up ? 1 : -1;
            painter.setBrush(isEnabled() && option.stepEnabled.testFlag(available) ? QColor("#f4f5fa") : QColor("#707888"));
            painter.drawPolygon(QPolygon({center + QPoint(-4, 2 * direction), center + QPoint(4, 2 * direction),
                                          center + QPoint(0, -2 * direction)}));
        }
    }
};

class SettingsCheckBox final : public QCheckBox {
public:
    explicit SettingsCheckBox(const QString &text, QWidget *parent = nullptr) : QCheckBox(text, parent) {
        setObjectName("settingsCheckBox");
        setCursor(Qt::PointingHandCursor);
        setMinimumHeight(24);
    }

    QSize sizeHint() const override {
        const QFontMetrics metrics(font());
        return QSize(18 + 8 + metrics.horizontalAdvance(text()) + 4, qMax(24, metrics.height() + 6));
    }

protected:
    bool hitButton(const QPoint &pos) const override { return rect().contains(pos); }

    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        if (!isEnabled()) painter.setOpacity(0.48);
        constexpr int boxSize = 17;
        const int boxY = (height() - boxSize) / 2;
        const QRectF box(1.0, boxY + 0.5, boxSize, boxSize);
        const bool hovered = underMouse() || hasFocus();
        painter.setBrush(isChecked() ? QColor("#e8edf8") : QColor("#1c2230"));
        painter.setPen(QPen(hovered || isChecked() ? QColor("#ffffff") : QColor("#9aa6bf"), 1.5));
        painter.drawRoundedRect(box, 3.5, 3.5);
        if (isChecked()) {
            QPainterPath tick;
            tick.moveTo(box.left() + 3.8, box.top() + 9.0);
            tick.lineTo(box.left() + 7.2, box.top() + 12.4);
            tick.lineTo(box.left() + 13.4, box.top() + 5.2);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor("#10141d"), 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.drawPath(tick);
        }
        painter.setPen(QColor("#f2f4fb"));
        const QRect textRect(int(box.right()) + 9, 0, qMax(0, width() - int(box.right()) - 9), height());
        painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, text());
    }
};

class SettingsSizeGrip final : public QWidget {
public:
    explicit SettingsSizeGrip(QDialog *dialog) : QWidget(dialog), m_dialog(dialog) {
        setObjectName("settingsSizeGrip");
        setAccessibleName("Resize settings");
        setFixedSize(14, 14);
        setCursor(Qt::SizeFDiagCursor);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(QPen(QColor(154, 166, 191, 175), 1.4, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(QPointF(width() - 3, height() - 10), QPointF(width() - 10, height() - 3));
        painter.drawLine(QPointF(width() - 3, height() - 6), QPointF(width() - 6, height() - 3));
        painter.drawLine(QPointF(width() - 3, height() - 2), QPointF(width() - 2, height() - 3));
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() != Qt::LeftButton) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        m_pressGlobal = event->globalPosition().toPoint();
#else
        m_pressGlobal = event->globalPos();
#endif
        m_startSize = m_dialog->size();
        auto *window = m_dialog->windowHandle();
        m_manual = !window || QGuiApplication::platformName() == "offscreen" ||
            !window->startSystemResize(Qt::RightEdge | Qt::BottomEdge);
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        if (!m_manual || !(event->buttons() & Qt::LeftButton)) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPoint delta = event->globalPosition().toPoint() - m_pressGlobal;
#else
        const QPoint delta = event->globalPos() - m_pressGlobal;
#endif
        const QSize next(qMax(m_dialog->minimumWidth(), m_startSize.width() + delta.x()),
                         qMax(m_dialog->minimumHeight(), m_startSize.height() + delta.y()));
        m_dialog->resize(next);
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        m_manual = false;
        QWidget::mouseReleaseEvent(event);
    }

private:
    QDialog *m_dialog;
    QPoint m_pressGlobal;
    QSize m_startSize;
    bool m_manual = false;
};

class SettingsTitleBar : public QWidget {
public:
    explicit SettingsTitleBar(QDialog *dialog) : QWidget(dialog), m_dialog(dialog) {
        setObjectName("settingsTitleBar");
        setCursor(Qt::SizeAllCursor);
    }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() != Qt::LeftButton) return;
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
        if (!m_manualMove || !(event->buttons() & Qt::LeftButton)) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPoint next = event->globalPosition().toPoint() - m_offset;
#else
        const QPoint next = event->globalPos() - m_offset;
#endif
        m_dialog->move(next);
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

#ifdef Q_OS_MACOS
constexpr AudioObjectPropertyAddress defaultOutput = {
    kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
};

void populateMacOutputs(QComboBox *choice) {
    choice->clear();
    constexpr AudioObjectID system = kAudioObjectSystemObject;
    constexpr AudioObjectPropertyAddress devices = {
        kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
    };
    UInt32 bytes = 0;
    if (AudioObjectGetPropertyDataSize(system, &devices, 0, nullptr, &bytes) != noErr ||
        bytes == 0 || bytes > 4096) return;
    QVector<AudioDeviceID> ids(bytes / sizeof(AudioDeviceID));
    if (AudioObjectGetPropertyData(system, &devices, 0, nullptr, &bytes, ids.data()) != noErr) return;
    AudioDeviceID current = kAudioObjectUnknown;
    UInt32 currentSize = sizeof(current);
    AudioObjectGetPropertyData(system, &defaultOutput, 0, nullptr, &currentSize, &current);

    constexpr AudioObjectPropertyAddress configuration = {
        kAudioDevicePropertyStreamConfiguration, kAudioDevicePropertyScopeOutput, kAudioObjectPropertyElementMain
    };
    constexpr AudioObjectPropertyAddress name = {
        kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
    };
    for (const auto id : ids) {
        UInt32 streamBytes = 0;
        if (AudioObjectGetPropertyDataSize(id, &configuration, 0, nullptr, &streamBytes) != noErr ||
            streamBytes < sizeof(AudioBufferList) || streamBytes > 65536) continue;
        QByteArray storage(int(streamBytes), '\0');
        auto *buffers = reinterpret_cast<AudioBufferList *>(storage.data());
        if (AudioObjectGetPropertyData(id, &configuration, 0, nullptr, &streamBytes, buffers) != noErr ||
            streamBytes < offsetof(AudioBufferList, mBuffers)) continue;
        const auto count = (streamBytes - offsetof(AudioBufferList, mBuffers)) / sizeof(AudioBuffer);
        if (buffers->mNumberBuffers > count) continue;
        bool hasOutput = false;
        for (UInt32 i = 0; i < buffers->mNumberBuffers; ++i) hasOutput |= buffers->mBuffers[i].mNumberChannels > 0;
        if (!hasOutput) continue;
        CFStringRef label = nullptr;
        UInt32 labelSize = sizeof(label);
        if (AudioObjectGetPropertyData(id, &name, 0, nullptr, &labelSize, &label) != noErr || !label) continue;
        QByteArray utf8(int(CFStringGetMaximumSizeForEncoding(CFStringGetLength(label), kCFStringEncodingUTF8)) + 1, '\0');
        if (CFStringGetCString(label, utf8.data(), utf8.size(), kCFStringEncodingUTF8))
            choice->addItem(QString::fromUtf8(utf8.constData()), uint(id));
        CFRelease(label);
    }
    choice->setCurrentIndex(choice->findData(uint(current)));
}
#endif
}

class EqSlider final : public QSlider {
public:
    explicit EqSlider(Qt::Orientation orientation, QWidget *parent = nullptr)
        : QSlider(orientation, parent) {
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        if (orientation == Qt::Vertical) {
            setFixedWidth(26);
            setMinimumHeight(86);
            setMaximumHeight(104);
        } else {
            setFixedHeight(22);
            setMinimumWidth(140);
        }
    }

    void setBypassed(bool bypassed) {
        if (m_bypassed == bypassed) return;
        m_bypassed = bypassed;
        update();
    }

    void setResetCallback(std::function<void()> cb) { m_onReset = std::move(cb); }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        if (!isEnabled()) p.setOpacity(0.38);
        else if (m_bypassed) p.setOpacity(0.55);

        const int minV = minimum();
        const int maxV = maximum();
        const double span = std::max(1, maxV - minV);
        const double norm = double(value() - minV) / span;
        const double zeroNorm = std::clamp(double(0 - minV) / span, 0.0, 1.0);
        const bool active = m_dragging || underMouse() || hasFocus();

        constexpr double trackThickness = 4.0;
        constexpr double thumbRadius = 6.2;
        constexpr double pad = thumbRadius + 2.0;

        if (orientation() == Qt::Vertical) {
            const double cx = width() * 0.5;
            const double top = pad;
            const double bottom = height() - pad;
            const double len = std::max(1.0, bottom - top);
            const double yZero = bottom - zeroNorm * len;
            const double yVal = bottom - norm * len;

            // Subtle 0 dB center reference tick
            p.setPen(QPen(QColor(154, 166, 191, 95), 1.0));
            p.drawLine(QPointF(cx - 7.5, yZero), QPointF(cx + 7.5, yZero));

            // Background groove
            p.setPen(Qt::NoPen);
            p.setBrush(QColor("#2c3445"));
            p.drawRoundedRect(QRectF(cx - trackThickness * 0.5, top, trackThickness, len), 2.0, 2.0);

            // Active fill from 0 dB midpoint to current value
            const double fillTop = std::min(yZero, yVal);
            const double fillHeight = std::abs(yVal - yZero);
            if (fillHeight > 0.5) {
                p.setBrush(m_bypassed ? QColor("#7f8aa1") : QColor("#dfe6f5"));
                p.drawRoundedRect(QRectF(cx - trackThickness * 0.5, fillTop, trackThickness, fillHeight), 2.0, 2.0);
            }

            // Crisp circular thumb
            p.setBrush(active ? QColor("#ffffff") : QColor("#eef2fa"));
            p.setPen(QPen(QColor(16, 20, 29, 170), 1.0));
            p.drawEllipse(QPointF(cx, yVal), active ? thumbRadius + 0.6 : thumbRadius,
                          active ? thumbRadius + 0.6 : thumbRadius);
        } else {
            const double cy = height() * 0.5;
            const double left = pad;
            const double right = width() - pad;
            const double len = std::max(1.0, right - left);
            const double xZero = left + zeroNorm * len;
            const double xVal = left + norm * len;

            // Subtle 0 dB reference tick
            p.setPen(QPen(QColor(154, 166, 191, 95), 1.0));
            p.drawLine(QPointF(xZero, cy - 6.5), QPointF(xZero, cy + 6.5));

            // Background groove
            p.setPen(Qt::NoPen);
            p.setBrush(QColor("#2c3445"));
            p.drawRoundedRect(QRectF(left, cy - trackThickness * 0.5, len, trackThickness), 2.0, 2.0);

            // Active fill from 0 dB to current value
            const double fillLeft = std::min(xZero, xVal);
            const double fillWidth = std::abs(xVal - xZero);
            if (fillWidth > 0.5) {
                p.setBrush(m_bypassed ? QColor("#7f8aa1") : QColor("#dfe6f5"));
                p.drawRoundedRect(QRectF(fillLeft, cy - trackThickness * 0.5, fillWidth, trackThickness), 2.0, 2.0);
            }

            // Crisp circular thumb
            p.setBrush(active ? QColor("#ffffff") : QColor("#eef2fa"));
            p.setPen(QPen(QColor(16, 20, 29, 170), 1.0));
            p.drawEllipse(QPointF(xVal, cy), active ? thumbRadius + 0.6 : thumbRadius,
                          active ? thumbRadius + 0.6 : thumbRadius);
        }
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() != Qt::LeftButton || !isEnabled()) {
            QSlider::mousePressEvent(event);
            return;
        }
        m_dragging = true;
        setValueFromPos(eventPos(event));
        emit sliderPressed();
        update();
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        if (m_dragging && (event->buttons() & Qt::LeftButton)) {
            setValueFromPos(eventPos(event));
            emit sliderMoved(value());
            event->accept();
            return;
        }
        QSlider::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (m_dragging && event->button() == Qt::LeftButton) {
            m_dragging = false;
            emit sliderReleased();
            update();
            event->accept();
            return;
        }
        QSlider::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && isEnabled()) {
            m_dragging = false;
            setValue(0);
            if (m_onReset) m_onReset();
            event->accept();
            return;
        }
        QSlider::mouseDoubleClickEvent(event);
    }

    void enterEvent(
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QEnterEvent *event
#else
        QEvent *event
#endif
    ) override {
        update();
        QSlider::enterEvent(event);
    }

    void leaveEvent(QEvent *event) override {
        update();
        QSlider::leaveEvent(event);
    }

private:
    static QPointF eventPos(const QMouseEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        return event->position();
#else
        return event->localPos();
#endif
    }

    void setValueFromPos(const QPointF &pos) {
        constexpr double pad = 8.2;
        double norm = 0.0;
        if (orientation() == Qt::Vertical) {
            const double len = std::max(1.0, height() - 2.0 * pad);
            norm = (height() - pad - pos.y()) / len;
        } else {
            const double len = std::max(1.0, width() - 2.0 * pad);
            norm = (pos.x() - pad) / len;
        }
        norm = std::clamp(norm, 0.0, 1.0);
        const int v = int(std::lround(minimum() + norm * (maximum() - minimum())));
        setValue(std::clamp(v, minimum(), maximum()));
    }

    bool m_bypassed = false;
    bool m_dragging = false;
    std::function<void()> m_onReset;
};

QString promptEqualizerPresetName(QWidget *parent) {
    QDialog dialog(parent);
    dialog.setWindowTitle("Save equalizer preset");
    dialog.setWindowModality(Qt::ApplicationModal);
    dialog.setFixedWidth(340);
    dialog.setStyleSheet(
        "QDialog { background: #141821; color: #f2f4fb; }"
        "QLabel { color: #dce3f2; font-size: 13px; background: transparent; }"
        "QLineEdit { color: white; background: #202631; border: 1px solid #404a5c; border-radius: 5px; padding: 5px 8px; font-size: 13px; }"
        "QPushButton { color: white; background: #202631; border: 1px solid #404a5c; border-radius: 5px; padding: 5px 12px; font-size: 13px; outline: none; }"
        "QPushButton:hover { border-color: #8393b0; }");
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(10);
    auto *label = new QLabel("Preset name:", &dialog);
    layout->addWidget(label);
    auto *edit = new QLineEdit(&dialog);
    edit->setMaxLength(40);
    edit->setPlaceholderText("e.g. Late Night, Studio Monitors");
    layout->addWidget(edit);
    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    auto *cancel = new QPushButton("Cancel", &dialog);
    auto *save = new QPushButton("Save", &dialog);
    save->setDefault(true);
    buttons->addWidget(cancel);
    buttons->addWidget(save);
    layout->addLayout(buttons);
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(save, &QPushButton::clicked, &dialog, &QDialog::accept);
    edit->setFocus();
    if (dialog.exec() != QDialog::Accepted) return {};
    return edit->text().trimmed();
}

SettingsDialog::SettingsDialog(ApiClient *api, CaptionFontSizes fonts, QWidget *parent,
                               AnimationMode animation, PerformanceMonitor *monitor, bool forceReducedMotion,
                               int animationFrameRate, const QString &initialTab)
    : QDialog(parent) {
    setWindowTitle("Application settings");
    constexpr QSize defaultSize(520, 380);
    constexpr QSize minDialogSize(400, 290);
    const auto *screen = parent ? parent->screen() : QGuiApplication::primaryScreen();
    if (screen) {
        const auto available = screen->availableGeometry();
        const auto bounds = parent && parent->isVisible() ? available.intersected(parent->frameGeometry()) : available;
        const auto maxFit = (bounds.size() - QSize(16, 16)).expandedTo(QSize(280, 240));
        const auto size = defaultSize.boundedTo(maxFit);
        setMinimumSize(minDialogSize.boundedTo(size));
        setMaximumSize(maxFit);
        resize(size);
        move(bounds.center() - QPoint(size.width() / 2, size.height() / 2));
    } else {
        setMinimumSize(minDialogSize);
        resize(defaultSize);
    }
    setMouseTracking(true);
    setWindowFlags(windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setObjectName("applicationSettings");
    {
        QFont crispFont = font();
        crispFont.setHintingPreference(QFont::PreferFullHinting);
        crispFont.setStyleStrategy(QFont::PreferAntialias);
        setFont(crispFont);
    }
    setStyleSheet(
        "QDialog#applicationSettings { background: transparent; }"
        "QFrame#settingsSurface { background: #12151d; border: 1px solid #343b49; border-radius: 6px; font-size: 13px; }"
        "QWidget#settingsTitleBar, QLabel { background: transparent; font-size: 13px; }"
        "QScrollArea, QWidget#settingsPage { background: #12151d; border: 0; font-size: 13px; }"
        "QLabel#settingsHeading { color: #f2f4fb; font-size: 14px; font-weight: 600; }"
        "QTabWidget, QTabBar, QStackedWidget { background: transparent; border: 0; }"
        "QTabWidget::pane { border: 0; background: #12151d; }"
        "QTabBar::tab { color: #aeb6c6; background: transparent; border: 0; border-bottom: 2px solid transparent;"
        "padding: 5px 9px; margin-right: 3px; font-size: 12px; outline: none; }"
        "QTabBar::tab:selected { color: white; border-bottom-color: #e0e3ee; }"
        "QTabBar::tab:hover:!selected { color: white; }"
        "QLineEdit, QSpinBox, QComboBox, QPushButton { color: white; background: #202631; padding: 3px 6px; font-size: 13px; font-weight: 400; "
        "border: 1px solid #404a5c; border-radius: 5px; outline: none; }"
        "QSpinBox { padding-right: 24px; }"
        "QSpinBox::up-button, QSpinBox::down-button { subcontrol-origin: padding; width: 21px; border: 0; }"
        "QSpinBox::up-button { subcontrol-position: top right; }"
        "QSpinBox::down-button { subcontrol-position: bottom right; }"
        "QSpinBox::up-button:hover, QSpinBox::down-button:hover { background: #3a4559; }"
        "QSpinBox::up-arrow, QSpinBox::down-arrow { image: none; }"
        "QComboBox { combobox-popup: 0; }"
        "QComboBox QAbstractItemView { color: #f4f5fa; background: #202631; border: 1px solid #404a5c; font-size: 13px; font-weight: 400;"
        "selection-color: white; selection-background-color: #343d50; outline: 0; padding: 0; show-decoration-selected: 1; }"
        "QComboBox QAbstractItemView::item { min-height: 24px; padding: 0 8px; margin: 0; border: 0; }"
        "QComboBox QAbstractItemView::item:hover, QComboBox QAbstractItemView::item:selected { "
        "background: #343d50; color: white; padding: 0 8px; margin: 0; border: 0; }"
        "QCheckBox { color: #f2f4fb; spacing: 7px; background: transparent; font-size: 13px; outline: none; }"
        "QCheckBox::indicator { width: 16px; height: 16px; border: 1.5px solid #9aa6bf; border-radius: 3px; background: #1c2230; }"
        "QCheckBox::indicator:hover { border-color: #ffffff; }"
        "QCheckBox::indicator:checked { background: #e8edf8; border-color: #ffffff; }"
        "QPushButton:hover, QPushButton:focus { border-color: #8393b0; }"
        "QPushButton:disabled { color: #8993a5; }"
        "QFrame#eqBandsContainer { background: #171b25; border: 1px solid #2b3240; border-radius: 6px; }"
        "QLabel#eqBandValue { color: #dce3f2; font-size: 10px; background: transparent; }"
        "QLabel#eqBandFreq { color: #9aa6bf; font-size: 10px; background: transparent; }"
        "QLabel#eqHint { color: #9aa6bf; font-size: 11px; background: transparent; }");
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *surface = new QFrame(this);
    m_surface = surface;
    surface->setObjectName("settingsSurface");
    surface->setMouseTracking(true);
    surface->installEventFilter(this);
    outer->addWidget(surface);
    auto *layout = new QVBoxLayout(surface);
    layout->setContentsMargins(12, 9, 12, 8);
    layout->setSpacing(6);
    auto *titleBar = new SettingsTitleBar(this);
    auto *titleLayout = new QHBoxLayout(titleBar);
    titleLayout->setContentsMargins(2, 0, 0, 2);
    auto *titleText = new QLabel(windowTitle(), titleBar);
    titleText->setObjectName("settingsHeading");
    titleText->setAttribute(Qt::WA_TransparentForMouseEvents);
    titleLayout->addWidget(titleText, 1);
    auto *close = new SmoothCircleToolButton(SmoothCircleToolButton::Style::FilledClose, titleBar);
    close->setObjectName("settingsClose");
    close->setAccessibleName("Close settings");
    close->setToolTip(close->accessibleName());
    close->setIcon(playerIcon(PlayerIcon::Close));
    close->setIconSize(QSize(12, 12));
    close->setFixedSize(24, 24);
    close->setCursor(Qt::ArrowCursor);
    titleLayout->addWidget(close);
    connect(close, &QToolButton::clicked, this, &QDialog::reject);
    layout->addWidget(titleBar);
    auto *tabs = new QTabWidget(surface);
    tabs->setUsesScrollButtons(true);
    tabs->setElideMode(Qt::ElideNone);
    tabs->setDocumentMode(true);
    tabs->tabBar()->setDrawBase(false);
    tabs->tabBar()->setUsesScrollButtons(true);
    layout->addWidget(tabs, 1);
    const auto comboBox = [tabs](QFormLayout *form) { return new SettingsComboBox(tabs->tabBar(), form->parentWidget()); };
    auto *status = new QLabel(this); status->setWordWrap(true);
    status->setMaximumHeight(status->fontMetrics().lineSpacing() * 2 + 4);
    auto *footerRow = new QHBoxLayout;
    footerRow->setContentsMargins(0, 0, 0, 0);
    footerRow->setSpacing(6);
    footerRow->addWidget(status, 1);
    footerRow->addWidget(new SettingsSizeGrip(this), 0, Qt::AlignBottom | Qt::AlignRight);
    layout->addLayout(footerRow);
    m_audioDeviceDebounce.setSingleShot(true);
    m_audioDeviceDebounce.setInterval(350);
    connect(&m_audioDeviceDebounce, &QTimer::timeout, this, [this] {
        if (m_refreshAudio) m_refreshAudio();
    });
    auto *keyboard = new TouchKeyboard(this); layout->addWidget(keyboard);
    keyboard->setObjectName("settingsKeyboard");
    connect(tabs, &QTabWidget::currentChanged, keyboard, &QWidget::hide);
    connect(keyboard, &TouchKeyboard::editing, this, [tabs, layout](QLineEdit *edit) {
        layout->activate();
        const QPointer<QLineEdit> field(edit);
        QTimer::singleShot(0, tabs, [tabs, field] {
            auto *scroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
            if (scroll && field && scroll->isAncestorOf(field)) {
                const auto centre = field->mapTo(scroll->widget(), field->rect().center());
                scroll->ensureVisible(centre.x(), centre.y(), field->width() / 2 + 1, field->height() / 2 + 2);
            }
        });
    });
    QPointer<SettingsDialog> guard(this);
    const auto result = [guard, status](QJsonObject object, QString error) {
        if (!guard) return;
        status->setText(error.isEmpty() ? textValue(object["message"]).isEmpty() ? "Done" : textValue(object["message"]) : error);
    };
    auto page = [tabs](const QString &title) {
        auto *scroll = new QScrollArea(tabs);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setMinimumSize(0, 0);
        scroll->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        scroll->viewport()->setAutoFillBackground(false);
        auto *widget = new QWidget;
        widget->setObjectName("settingsPage");
        scroll->setWidget(widget);
        tabs->addTab(scroll, title);
        auto *form = new QFormLayout(widget);
        form->setContentsMargins(3, 10, 3, 3);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        return form;
    };
    auto field = [keyboard](QFormLayout *form, const QString &label, bool secret = false) {
        auto *edit = new QLineEdit; if (secret) edit->setEchoMode(QLineEdit::Password);
        form->addRow(label, edit); keyboard->watch(edit); return edit;
    };
    auto button = [this](QFormLayout *form, const QString &text, std::function<void()> action, QHBoxLayout *row = nullptr) {
        auto *b = new QPushButton(text, this);
        b->setMinimumHeight(30);
        b->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        if (row) row->addWidget(b);
        else form->addRow(b);
        connect(b, &QPushButton::clicked, this, std::move(action)); return b;
    };
    auto *font = page("Font");
    auto *heading = new QLabel("Album information panel", this);
    auto headingFont = heading->font();
    headingFont.setWeight(QFont::DemiBold);
    heading->setFont(headingFont);
    font->addRow(heading);
    auto *fontMode = comboBox(font);
    fontMode->setObjectName("captionFontMode");
    fontMode->addItem("Auto (Dynamic)", true);
    fontMode->addItem("Custom", false);
    fontMode->setCurrentIndex(fonts.autoScale ? 0 : 1);
    font->addRow("Font sizing", fontMode);
    const auto sizeControl = [font, this](const QString &label, const QString &name, int value) {
        auto *size = new FontSizeSpinBox(this);
        size->setObjectName(name);
        size->setAccessibleName(label + " font size");
        size->setRange(CaptionFontSizes::minimum, CaptionFontSizes::maximum);
        size->setFixedWidth(105);
        size->setMinimumHeight(30);
        size->setSuffix(" px");
        size->setValue(value);
        font->addRow(label, size);
        return size;
    };
    auto *title = sizeControl("Title", "captionTitleSize", fonts.title);
    auto *artist = sizeControl("Artist / singer", "captionArtistSize", fonts.artist);
    auto *album = sizeControl("Album", "captionAlbumSize", fonts.album);
    const auto preview = [this, fontMode, title, artist, album] {
        emit captionFontSizesChanged({title->value(), artist->value(), album->value(), fontMode->currentData().toBool()});
    };
    connect(fontMode, QOverload<int>::of(&QComboBox::activated), this, [preview](int) { preview(); });
    for (auto *control : {title, artist, album}) {
        connect(control, QOverload<int>::of(&QSpinBox::valueChanged), this, [fontMode, preview](int) {
            if (fontMode->currentData().toBool()) {
                const QSignalBlocker blockMode(fontMode);
                fontMode->setCurrentIndex(1);
            }
            preview();
        });
    }
    auto *reset = button(font, "Reset font sizes", [fontMode, title, artist, album, preview] {
        const CaptionFontSizes defaults;
        const QSignalBlocker preventMode(fontMode), preventTitle(title), preventArtist(artist), preventAlbum(album);
        fontMode->setCurrentIndex(0);
        title->setValue(defaults.title);
        artist->setValue(defaults.artist);
        album->setValue(defaults.album);
        preview();
    });
    reset->setMaximumWidth(170);
    const auto setupDisplaySettings = [=](QFormLayout *system) {
        auto *modes = comboBox(system);
        modes->addItem("On", int(AnimationMode::Full));
        modes->addItem("Off", int(AnimationMode::Off));
        modes->setCurrentIndex(modes->findData(int(animation)));
        modes->setEnabled(!forceReducedMotion);
        system->addRow("CoverFlow animation", modes);
        connect(modes, QOverload<int>::of(&QComboBox::activated), this, [this, modes](int index) {
            emit animationModeChanged(AnimationMode(modes->itemData(index).toInt()));
        });
        auto *rate = comboBox(system);
        rate->addItem("Auto (Dynamic)", 0);
        for (const int fps : {15, 20, 30, 60}) rate->addItem(QString("%1 FPS").arg(fps), fps);
        const int rateIdx = rate->findData(animationFrameRate);
        rate->setCurrentIndex(rateIdx >= 0 ? rateIdx : 0);
        rate->setEnabled(!forceReducedMotion && animation != AnimationMode::Off);
        system->addRow("CoverFlow frame limit", rate);
        connect(rate, QOverload<int>::of(&QComboBox::activated), this, [this, rate](int index) {
            emit animationFrameRateChanged(rate->itemData(index).toInt());
        });
        connect(modes, QOverload<int>::of(&QComboBox::currentIndexChanged), rate, [rate, modes, forceReducedMotion](int index) {
            rate->setEnabled(!forceReducedMotion && modes->itemData(index).toInt() != int(AnimationMode::Off));
        });
        if (!monitor) return;
        auto *display = comboBox(system);
        display->addItems({"Off", "Compact overlay", "Detailed monitor"});
        display->setCurrentIndex(int(monitor->mode()));
        system->addRow("Performance Monitor (F12)", display);
        connect(display, QOverload<int>::of(&QComboBox::activated), monitor, [monitor](int index) {
            monitor->setMode(MonitorMode(index));
        });
        connect(monitor, &PerformanceMonitor::modeChanged, display, &QComboBox::setCurrentIndex);
        auto *record = button(system, "Record benchmark CSV…", [=] {
            if (monitor->recording()) {
                monitor->stopRecording();
                return;
            }
            const auto path = QFileDialog::getSaveFileName(this, "Record benchmark CSV", "pitunes-performance.csv", "CSV (*.csv)");
            monitor->startRecording(path);
        });
        const auto labelRecord = [record](bool active) {
            record->setText(active ? "Stop and save benchmark" : "Record benchmark CSV…");
        };
        labelRecord(monitor->recording());
        connect(monitor, &PerformanceMonitor::recordingChanged, record, labelRecord);
        connect(monitor, &PerformanceMonitor::recordingSaved, this, [status](const QString &path, bool saved) {
            status->setText(saved ? "Saved " + QFileInfo(path).fileName() : "Could not save the benchmark CSV.");
        });
    };
    const auto selectInitialTab = [tabs, initialTab] {
        if (initialTab.isEmpty()) return;
        for (int i = 0; i < tabs->count(); ++i) {
            if (tabs->tabText(i).compare(initialTab, Qt::CaseInsensitive) == 0) {
                tabs->setCurrentIndex(i);
                return;
            }
        }
    };
    if (!api) {
        setupDisplaySettings(page("System"));
        selectInitialTab();
        return;
    }

    auto *library = page("Library");
    auto *musicRow = new QHBoxLayout;
    auto *music = new QLineEdit;
    keyboard->watch(music);
    auto *browse = new QPushButton("Browse…", this);
    musicRow->addWidget(music, 1);
    musicRow->addWidget(browse);
    library->addRow("Music folder", musicRow);
    connect(browse, &QPushButton::clicked, this, [=] { chooseMusicFolder(api, music, this); });
    auto *source = comboBox(library);
    source->addItem("USB / local folder", "local"); source->addItem("Internal library", "internal");
    library->addRow("Source", source);
    if (api->isStandalone()) { library->labelForField(source)->hide(); source->hide(); }
    api->get("/api/settings", [guard, music, source](QJsonObject o, QString error) {
        if (!guard || !error.isEmpty()) return;
        const auto settings = o["settings"].toObject(); music->setText(textValue(settings["music_directory"]));
        const int i = source->findData(textValue(settings["storage_source"])); if (i >= 0) source->setCurrentIndex(i);
    });
    auto *libraryActions = new QHBoxLayout;
    library->addRow(libraryActions);
    button(library, "Save source", [=] {
        api->post("/api/settings", {{"music_directory", music->text()}, {"storage_source", source->currentData().toString()}}, result, 90000);
    }, libraryActions);
    button(library, "Rescan library", [=] { api->post("/api/library/rescan", {}, result); }, libraryActions);
    libraryActions->addStretch();
    if (!api->isStandalone()) button(library, "Import browser data…", [=] {
        const auto path = QFileDialog::getOpenFileName(this, "Import PiTunes browser data", {}, "PiTunes browser data (*.json)");
        if (path.isEmpty()) return;
        QFile file(path);
        if (file.size() > 1024 * 1024 || !file.open(QIODevice::ReadOnly)) { status->setText("Cannot read the export or it exceeds 1 MiB."); return; }
        QJsonParseError error; const auto doc = QJsonDocument::fromJson(file.read(1024 * 1024 + 1), &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject()) { status->setText("This file is not a valid PiTunes browser export."); return; }
        api->post("/api/library/smart-playlists/import", doc.object(), result);
    });
    button(library, "Rebuild artwork cache…", [=] {
        if (QMessageBox::question(this, "Rebuild artwork", "Rebuild cached artwork and rescan the library?") == QMessageBox::Yes)
            api->post("/api/library/rebuild-cache", {}, result, 90000);
    });

    auto *navidrome = page("Navidrome");
    auto *navDesc = new QLabel("Enter your Navidrome server URL and login (Subsonic / OpenSubsonic API). "
                               "Local and Navidrome libraries unify in CoverFlow.");
    navDesc->setWordWrap(true);
    navidrome->addRow(navDesc);
    auto *navStatus = new QLabel("Checking Navidrome status…");
    navStatus->setObjectName("navidromeStatus");
    navStatus->setWordWrap(true);
    navidrome->addRow(navStatus);
    auto *navUrl = field(navidrome, "Navidrome URL");
    navUrl->setObjectName("navidromeUrl");
    navUrl->setPlaceholderText("http://192.168.1.10:4533");
    auto *navUser = field(navidrome, "Username");
    navUser->setObjectName("navidromeUsername");
    auto *navPassRow = new QHBoxLayout;
    auto *navPass = new QLineEdit;
    navPass->setObjectName("navidromePassword");
    navPass->setEchoMode(QLineEdit::Password);
    keyboard->watch(navPass);
    auto *togglePass = new QPushButton("Show", this);
    togglePass->setMinimumHeight(28);
    togglePass->setCheckable(true);
    connect(togglePass, &QPushButton::toggled, navPass, [navPass, togglePass](bool visible) {
        navPass->setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
        togglePass->setText(visible ? "Hide" : "Show");
    });
    navPassRow->addWidget(navPass, 1);
    navPassRow->addWidget(togglePass);
    navidrome->addRow("Password", navPassRow);
    auto *navSource = comboBox(navidrome);
    navSource->setObjectName("navidromeSourceMode");
    navSource->addItem("Unified (Local + Navidrome)", "all");
    navSource->addItem("Local library only", "local");
    navSource->addItem("Navidrome only", "navidrome");
    navidrome->addRow("Library source", navSource);
    auto *navActions = new QHBoxLayout;
    navidrome->addRow(navActions);
    auto *navSyncPoll = new QTimer(this);
    navSyncPoll->setInterval(1200);
    auto *navConnectBtn = new QPushButton("Connect", this);
    navConnectBtn->setObjectName("navidromeConnect");
    navConnectBtn->setMinimumHeight(30);
    auto *navSyncBtn = new QPushButton("Sync now", this);
    navSyncBtn->setObjectName("navidromeSync");
    navSyncBtn->setMinimumHeight(30);
    auto *navDisconnectBtn = new QPushButton("Disconnect", this);
    navDisconnectBtn->setObjectName("navidromeDisconnect");
    navDisconnectBtn->setMinimumHeight(30);
    navActions->addWidget(navConnectBtn);
    navActions->addWidget(navSyncBtn);
    navActions->addWidget(navDisconnectBtn);
    navActions->addStretch();

    const auto applyNavStatus = [guard, navUrl, navUser, navPass, navSource, navStatus, navConnectBtn, navSyncBtn, navDisconnectBtn, navSyncPoll, this](const QJsonObject &o, bool populateFields) {
        if (!guard) return;
        const bool configured = boolValue(o["configured"]);
        const bool connected = boolValue(o["connected"]);
        const bool syncing = boolValue(o["syncing"]);
        const bool hasPassword = boolValue(o["hasPassword"]);
        const int albums = int(numberValue(o["albumCount"]));
        const int tracks = int(numberValue(o["trackCount"]));
        const auto err = textValue(o["error"]);
        const auto version = textValue(o["serverVersion"]);
        if (populateFields) {
            navUrl->setText(textValue(o["url"]));
            navUser->setText(textValue(o["username"]));
            navPass->setPlaceholderText(hasPassword ? "(saved — leave blank to keep)" : "");
            const QSignalBlocker block(navSource);
            const int idx = navSource->findData(textValue(o["sourceMode"]).isEmpty() ? QString("all") : textValue(o["sourceMode"]));
            if (idx >= 0) navSource->setCurrentIndex(idx);
        }
        navConnectBtn->setEnabled(!syncing);
        navSyncBtn->setEnabled(configured && !syncing);
        navDisconnectBtn->setEnabled(configured);
        QString text;
        if (syncing) {
            if (o.contains("albumsToFetch")) {
                const int total = int(numberValue(o["albumsToFetch"], -1));
                const int fetched = int(numberValue(o["albumsFetched"]));
                if (total < 0) text = "Reading the Navidrome album list…";
                else if (fetched < total) text = QString("Fetching Navidrome albums… (%1 of %2)")
                    .arg(QLocale().toString(fetched), QLocale().toString(total));
                else text = "Saving the Navidrome library…";
            } else {
                text = QString("Syncing Navidrome library… (%1 albums, %2 tracks so far)").arg(albums).arg(tracks);
            }
            if (!navSyncPoll->isActive()) navSyncPoll->start();
        } else {
            if (navSyncPoll->isActive()) {
                navSyncPoll->stop();
                emit librarySourceChanged();
            }
            if (!configured) {
                text = "Not connected. Local library playback remains available offline.";
            } else if (!err.isEmpty()) {
                text = "Navidrome error: " + err;
            } else if (connected) {
                text = QString("Connected%1 · %2 albums · %3 tracks")
                    .arg(version.isEmpty() ? QString() : (" (" + version + ")"))
                    .arg(albums).arg(tracks);
            } else {
                text = "Configured · Offline or awaiting sync.";
            }
        }
        navStatus->setText(text);
    };

    const auto refreshNavStatus = [api, guard, applyNavStatus, navStatus](bool populateFields) {
        api->get("/api/navidrome/status", [guard, applyNavStatus, navStatus, populateFields](QJsonObject o, QString err) {
            if (!guard) return;
            if (!err.isEmpty()) { navStatus->setText(err); return; }
            applyNavStatus(o, populateFields);
        }, 15000);
    };
    connect(navSyncPoll, &QTimer::timeout, this, [refreshNavStatus] { refreshNavStatus(false); });
    connect(navSource, QOverload<int>::of(&QComboBox::activated), this, [=](int index) {
        const auto mode = navSource->itemData(index).toString();
        api->post("/api/navidrome/source", {{"sourceMode", mode}}, [guard, applyNavStatus, result, this](QJsonObject o, QString err) {
            if (!guard) return;
            result(o, err);
            if (err.isEmpty()) {
                applyNavStatus(o, false);
                emit librarySourceChanged();
            }
        });
    });
    connect(navConnectBtn, &QPushButton::clicked, this, [=] {
        navConnectBtn->setEnabled(false);
        navStatus->setText("Connecting to Navidrome…");
        keyboard->hide();
        QJsonObject payload{
            {"url", navUrl->text().trimmed()},
            {"username", navUser->text().trimmed()},
            {"password", navPass->text()},
            {"sourceMode", navSource->currentData().toString()}
        };
        api->post("/api/navidrome/connect", payload, [guard, navConnectBtn, navPass, applyNavStatus, result, this](QJsonObject o, QString err) {
            if (!guard) return;
            navConnectBtn->setEnabled(true);
            result(o, err);
            if (err.isEmpty()) {
                navPass->clear();
                navPass->setPlaceholderText("(saved — leave blank to keep)");
                applyNavStatus(o, false);
                emit librarySourceChanged();
            }
        }, 30000);
    });
    connect(navSyncBtn, &QPushButton::clicked, this, [=] {
        api->post("/api/navidrome/sync", {}, [guard, applyNavStatus, result](QJsonObject o, QString err) {
            if (!guard) return;
            result(o, err);
            if (err.isEmpty()) applyNavStatus(o, false);
        }, 30000);
    });
    connect(navDisconnectBtn, &QPushButton::clicked, this, [=] {
        api->post("/api/navidrome/disconnect", {}, [guard, navPass, applyNavStatus, result, this](QJsonObject o, QString err) {
            if (!guard) return;
            result(o, err);
            if (err.isEmpty()) {
                navPass->clear();
                applyNavStatus(o, true);
                emit librarySourceChanged();
            }
        }, 30000);
    });
    refreshNavStatus(true);

    auto *sourcesPage = page("Sources");
    auto *srcDesc = new QLabel(
        "Connect read-only Google Drive, OneDrive, or NAS (SMB) folders. "
        "By default music streams directly without copying locally.");
    srcDesc->setWordWrap(true);
    sourcesPage->addRow(srcDesc);
    auto *srcStatus = new QLabel("Checking cloud & NAS sources…");
    srcStatus->setObjectName("cloudSourceStatus");
    srcStatus->setWordWrap(true);
    sourcesPage->addRow(srcStatus);

    auto *srcProvider = comboBox(sourcesPage);
    srcProvider->setObjectName("cloudSourceProvider");
    srcProvider->addItem("Google Drive", "drive");
    srcProvider->addItem("OneDrive", "onedrive");
    srcProvider->addItem("NAS (SMB — browse & stream)", "smb");
    if (!api->isStandalone()) {
        srcProvider->addItem("NAS (Linux Kernel SMB / NFS mount)", "kernel-nas");
    }
    sourcesPage->addRow("Source type", srcProvider);

    // 1. Cloud (Google Drive / OneDrive) auth box
    auto *cloudAuthBox = new QWidget(this);
    auto *cloudAuthForm = new QFormLayout(cloudAuthBox);
    cloudAuthForm->setContentsMargins(0, 0, 0, 0);
    cloudAuthForm->setSpacing(6);
    auto *cloudHint = new QLabel;
    cloudHint->setWordWrap(true);
    cloudAuthForm->addRow(cloudHint);
    auto *cloudBtnRow = new QHBoxLayout;
    auto *cloudSignInBtn = new QPushButton("Sign in with Google", cloudAuthBox);
    cloudSignInBtn->setObjectName("cloudSignInButton");
    auto *cloudOpenUrlBtn = new QPushButton("Open sign-in link", cloudAuthBox);
    cloudOpenUrlBtn->hide();
    auto *cloudCancelBtn = new QPushButton("Cancel sign-in", cloudAuthBox);
    cloudCancelBtn->hide();
    cloudBtnRow->addWidget(cloudSignInBtn);
    cloudBtnRow->addWidget(cloudOpenUrlBtn);
    cloudBtnRow->addWidget(cloudCancelBtn);
    cloudBtnRow->addStretch();
    cloudAuthForm->addRow(cloudBtnRow);

    auto *cloudTokenInput = new QLineEdit(cloudAuthBox);
    cloudTokenInput->setObjectName("cloudTokenInput");
    cloudTokenInput->setPlaceholderText("Paste JSON token from rclone authorize…");
    keyboard->watch(cloudTokenInput);
    auto *cloudTokenRow = new QHBoxLayout;
    cloudTokenRow->addWidget(cloudTokenInput, 1);
    auto *cloudTokenBtn = new QPushButton("Connect token", cloudAuthBox);
    cloudTokenRow->addWidget(cloudTokenBtn);
    cloudAuthForm->addRow("Headless token", cloudTokenRow);
    sourcesPage->addRow(cloudAuthBox);

    // 2. SMB NAS (rclone) box
    auto *smbBox = new QWidget(this);
    auto *smbForm = new QFormLayout(smbBox);
    smbForm->setContentsMargins(0, 0, 0, 0);
    smbForm->setSpacing(6);
    auto *smbHost = new QLineEdit(smbBox);
    smbHost->setObjectName("smbNasHost");
    smbHost->setPlaceholderText("e.g. 192.168.1.50 or nas.local");
    keyboard->watch(smbHost);
    auto *smbUser = new QLineEdit(smbBox);
    smbUser->setObjectName("smbNasUser");
    keyboard->watch(smbUser);
    auto *smbPass = new QLineEdit(smbBox);
    smbPass->setObjectName("smbNasPassword");
    smbPass->setEchoMode(QLineEdit::Password);
    keyboard->watch(smbPass);
    auto *smbDomain = new QLineEdit(smbBox);
    smbDomain->setPlaceholderText("Optional");
    keyboard->watch(smbDomain);
    smbForm->addRow("Host or IP", smbHost);
    smbForm->addRow("Username", smbUser);
    smbForm->addRow("Password", smbPass);
    smbForm->addRow("Domain", smbDomain);
    auto *smbConnectBtn = new QPushButton("Connect NAS", smbBox);
    smbConnectBtn->setObjectName("smbNasConnectButton");
    smbForm->addRow(smbConnectBtn);
    smbBox->hide();
    sourcesPage->addRow(smbBox);

    // 3. Linux Kernel SMB / NFS mount box (appliance only)
    QWidget *kernelNasBox = nullptr;
    if (!api->isStandalone()) {
        kernelNasBox = new QWidget(this);
        auto *knForm = new QFormLayout(kernelNasBox);
        knForm->setContentsMargins(0, 0, 0, 0);
        knForm->setSpacing(6);
        auto *protocol = comboBox(knForm); protocol->addItems({"smb", "nfs"}); knForm->addRow("Protocol", protocol);
        auto *server = field(knForm, "Server"); auto *share = field(knForm, "Share / export");
        auto *user = field(knForm, "Username"); auto *secret = field(knForm, "Password", true);
        auto *knRow = new QHBoxLayout;
        knForm->addRow(knRow);
        button(knForm, "Mount music source", [=] {
            api->post("/api/storage/network/configure", {{"protocol", protocol->currentText()}, {"server", server->text()},
                {"share", share->text()}, {"username", user->text()}, {"password", secret->text()}}, result, 90000);
            secret->clear(); keyboard->hide();
        }, knRow);
        button(knForm, "Check mount", [=] {
            api->get("/api/storage/network/status", [guard, result](QJsonObject o, QString error) {
                if (!guard) return;
                if (error.isEmpty()) o["message"] = boolValue(o["mounted"]) ? "Network music mounted" : "Network music is unavailable";
                result(o, error);
            }, 45000);
        }, knRow);
        knRow->addStretch();
        kernelNasBox->hide();
        sourcesPage->addRow(kernelNasBox);
    }

    // 4. Connected sources list
    auto *connectedList = new QListWidget(this);
    connectedList->setObjectName("cloudConnectedSources");
    connectedList->setFixedHeight(84);
    connectedList->setStyleSheet(
        "QListWidget { background: #14161c; border: 1px solid #3d4252; border-radius: 4px; color: #f2f4fb; }"
        "QListWidget::item { padding: 4px 6px; }"
        "QListWidget::item:selected { background: #2c354c; color: #ffffff; }");
    sourcesPage->addRow("Connected", connectedList);

    auto *connBtnRow = new QHBoxLayout;
    auto *browseRemoteBtn = new QPushButton("Browse folder", this);
    browseRemoteBtn->setEnabled(false);
    auto *refreshSourcesBtn = new QPushButton("Refresh", this);
    auto *removeSourceBtn = new QPushButton("Remove", this);
    removeSourceBtn->setEnabled(false);
    connBtnRow->addWidget(browseRemoteBtn);
    connBtnRow->addWidget(refreshSourcesBtn);
    connBtnRow->addWidget(removeSourceBtn);
    connBtnRow->addStretch();
    sourcesPage->addRow(connBtnRow);

    // 5. Remote folder browser (matches NaviGlassPlayer "Choose music folder")
    auto *browserBox = new QWidget(this);
    browserBox->setObjectName("cloudFolderBrowser");
    auto *browserLayout = new QVBoxLayout(browserBox);
    browserLayout->setContentsMargins(0, 6, 0, 0);
    browserLayout->setSpacing(6);
    auto *browserPathLabel = new QLabel("Choose a connected source above to browse its music folders.");
    browserPathLabel->setWordWrap(true);
    browserLayout->addWidget(browserPathLabel);
    auto *browserNavRow = new QHBoxLayout;
    auto *remoteRootBtn = new QPushButton("Root", browserBox);
    auto *remoteUpBtn = new QPushButton("Up", browserBox);
    auto *remoteRefreshBtn = new QPushButton("Refresh", browserBox);
    browserNavRow->addWidget(remoteRootBtn);
    browserNavRow->addWidget(remoteUpBtn);
    browserNavRow->addWidget(remoteRefreshBtn);
    browserNavRow->addStretch();
    browserLayout->addLayout(browserNavRow);
    auto *remoteDirList = new QListWidget(browserBox);
    remoteDirList->setObjectName("cloudRemoteFolderList");
    remoteDirList->setFixedHeight(110);
    remoteDirList->setStyleSheet(
        "QListWidget { background: #14161c; border: 1px solid #3d4252; border-radius: 4px; color: #f2f4fb; }"
        "QListWidget::item { padding: 4px 6px; }"
        "QListWidget::item:selected { background: #2c354c; color: #ffffff; }");
    browserLayout->addWidget(remoteDirList);
    auto *copyLocalCheck = new SettingsCheckBox("Copy music to local storage (unchecked = stream directly)", browserBox);
    copyLocalCheck->setObjectName("cloudCopyToLocalCheck");
    copyLocalCheck->setChecked(false);
    browserLayout->addWidget(copyLocalCheck);
    auto *activateFolderBtn = new QPushButton("Use this folder", browserBox);
    activateFolderBtn->setObjectName("cloudActivateFolderButton");
    browserLayout->addWidget(activateFolderBtn, 0, Qt::AlignLeft);
    browserBox->hide();
    sourcesPage->addRow(browserBox);

    struct CloudUiState {
        bool rcloneAvailable = false;
        bool mountSupported = false;
        bool localBrowserAuth = false;
        QString activeOAuthId;
        QString activeOAuthUrl;
        QString browsingSourceId;
        QString browsingPath;
        bool hadRunningJob = false;
    };
    auto cloudUi = std::make_shared<CloudUiState>();
    auto *cloudPollTimer = new QTimer(this);
    cloudPollTimer->setInterval(1500);

    const auto updateProviderUi = [=] {
        const auto prov = srcProvider->currentData().toString();
        const bool isCloud = (prov == "drive" || prov == "onedrive");
        cloudAuthBox->setVisible(isCloud);
        smbBox->setVisible(prov == "smb");
        if (kernelNasBox) kernelNasBox->setVisible(prov == "kernel-nas");
        if (isCloud) {
            const QString label = prov == "onedrive" ? "Microsoft" : "Google";
            cloudSignInBtn->setText("Sign in with " + label);
            cloudSignInBtn->setVisible(cloudUi->localBrowserAuth);
            cloudHint->setText(cloudUi->localBrowserAuth
                ? QString("Click \"Sign in with %1\" to authorize read-only access in your browser, or paste an rclone authorize token below.").arg(label)
                : QString("On this appliance, run `rclone authorize \"%1\"` on your Mac or PC and paste the JSON token below.").arg(prov));
        }
    };

    std::shared_ptr<std::function<void(const QString &, const QString &)>> loadRemoteFolder =
        std::make_shared<std::function<void(const QString &, const QString &)>>();
    *loadRemoteFolder = [=](const QString &sourceId, const QString &path) {
        if (sourceId.isEmpty()) return;
        cloudUi->browsingSourceId = sourceId;
        cloudUi->browsingPath = path;
        browserBox->show();
        browserPathLabel->setText("Loading /" + path + "…");
        remoteDirList->clear();
        QUrlQuery q;
        q.addQueryItem("id", sourceId);
        q.addQueryItem("path", path);
        api->get("/api/sources/remote-contents?" + q.toString(QUrl::FullyEncoded),
                 [guard, browserPathLabel, remoteDirList, cloudUi, path, status](QJsonObject o, QString err) {
            if (!guard) return;
            if (!err.isEmpty()) {
                browserPathLabel->setText("Could not list folder: " + err);
                status->setText(err);
                return;
            }
            const int musicCount = o["musicCount"].toInt(0);
            const auto dirs = o["directories"].toArray();
            browserPathLabel->setText(QString("Folder: /%1 · %2 audio %3 here · %4 subfolders")
                .arg(path)
                .arg(musicCount)
                .arg(musicCount == 1 ? "file" : "files")
                .arg(dirs.size()));
            remoteDirList->clear();
            for (const auto &d : dirs) {
                auto *item = new QListWidgetItem(d.toString(), remoteDirList);
                item->setData(Qt::UserRole, d.toString());
            }
        }, 60000);
    };

    std::shared_ptr<std::function<void()>> refreshCloudSources = std::make_shared<std::function<void()>>();
    *refreshCloudSources = [=] {
        api->get("/api/sources", [guard, cloudUi, srcStatus, connectedList, browseRemoteBtn, removeSourceBtn,
                                  updateProviderUi, cloudPollTimer, this](QJsonObject o, QString err) {
            if (!guard) return;
            if (!err.isEmpty()) {
                srcStatus->setText("Cloud & NAS sources unavailable: " + err);
                return;
            }
            cloudUi->rcloneAvailable = o["rcloneAvailable"].toBool(false);
            cloudUi->mountSupported = o["mountSupported"].toBool(false);
            cloudUi->localBrowserAuth = o["localBrowserAuth"].toBool(false);
            updateProviderUi();

            const QString prevSelected = connectedList->currentItem()
                ? connectedList->currentItem()->data(Qt::UserRole).toString() : QString();
            const QSignalBlocker blocker(connectedList);
            connectedList->clear();
            const auto arr = o["sources"].toArray();
            bool anyRunning = false;
            int selectRow = -1;
            for (int i = 0; i < arr.size(); ++i) {
                const auto s = arr.at(i).toObject();
                const auto id = s["id"].toString();
                const auto prov = s["provider"].toString();
                const QString badge = prov == "drive" ? "Google Drive" : prov == "onedrive" ? "OneDrive" : "NAS (SMB)";
                const auto st = s["status"].toString("ready");
                const auto stage = s["stage"].toString();
                const bool active = s["active"].toBool(false);
                const bool copyMode = s["copyToLocal"].toBool(false);
                QString detail;
                if (st == "running") {
                    anyRunning = true;
                    const int copied = s["copied"].toInt(0);
                    const int total = s["total"].toInt(-1);
                    detail = stage == "copying" && total > 0
                        ? QString("copying %1/%2").arg(copied).arg(total)
                        : (stage.isEmpty() ? QString("syncing…") : stage + "…");
                } else if (st == "failed" && !s["error"].toString().isEmpty()) {
                    detail = "error: " + s["error"].toString().left(60);
                } else if (s["hasFolder"].toBool(false)) {
                    detail = QString("/%1 (%2%3)")
                        .arg(s["folder"].toString(), copyMode ? "local copy" : "streaming", active ? ", active" : "");
                } else {
                    detail = "connected · choose folder";
                }
                auto *item = new QListWidgetItem(QString("[%1] %2 — %3").arg(badge, s["name"].toString(), detail), connectedList);
                item->setData(Qt::UserRole, id);
                item->setData(Qt::UserRole + 1, s["folder"].toString());
                if (id == prevSelected) selectRow = i;
            }
            if (selectRow >= 0) connectedList->setCurrentRow(selectRow);
            else if (connectedList->count() > 0) connectedList->setCurrentRow(0);
            const bool hasSel = connectedList->currentItem() != nullptr;
            browseRemoteBtn->setEnabled(hasSel);
            removeSourceBtn->setEnabled(hasSel);

            if (!cloudUi->rcloneAvailable) {
                srcStatus->setText(
                    "rclone is required for Google Drive, OneDrive, and SMB browsing. "
                    "Install rclone (macOS: brew install rclone · Windows: winget install Rclone.Rclone) and reopen Settings.");
            } else if (anyRunning) {
                srcStatus->setText("Connecting or syncing remote music source…");
                cloudUi->hadRunningJob = true;
                if (!cloudPollTimer->isActive()) cloudPollTimer->start();
            } else {
                if (cloudUi->hadRunningJob) {
                    cloudUi->hadRunningJob = false;
                    emit librarySourceChanged();
                }
                srcStatus->setText(cloudUi->mountSupported
                    ? "Ready — direct streaming enabled (or check Copy to store music locally)."
                    : "Ready — direct streaming requires FUSE/WinFsp on this host; check Copy to import locally.");
                if (cloudUi->activeOAuthId.isEmpty()) cloudPollTimer->stop();
            }
        });
    };

    connect(srcProvider, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [=](int) { updateProviderUi(); });
    connect(connectedList, &QListWidget::currentRowChanged, this, [=](int row) {
        browseRemoteBtn->setEnabled(row >= 0);
        removeSourceBtn->setEnabled(row >= 0);
    });
    connect(connectedList, &QListWidget::itemDoubleClicked, this, [=](QListWidgetItem *item) {
        if (!item) return;
        (*loadRemoteFolder)(item->data(Qt::UserRole).toString(), item->data(Qt::UserRole + 1).toString());
    });
    connect(browseRemoteBtn, &QPushButton::clicked, this, [=] {
        auto *item = connectedList->currentItem();
        if (!item) return;
        (*loadRemoteFolder)(item->data(Qt::UserRole).toString(), item->data(Qt::UserRole + 1).toString());
    });
    connect(refreshSourcesBtn, &QPushButton::clicked, this, [=] { (*refreshCloudSources)(); });
    connect(removeSourceBtn, &QPushButton::clicked, this, [=] {
        auto *item = connectedList->currentItem();
        if (!item) return;
        const auto id = item->data(Qt::UserRole).toString();
        if (QMessageBox::question(this, "Remove music source", "Remove this connected music source?") != QMessageBox::Yes) return;
        api->post("/api/sources/remove", {{"id", id}}, [guard, cloudUi, browserBox, refreshCloudSources, result, this](QJsonObject o, QString err) {
            if (!guard) return;
            result(o, err);
            if (err.isEmpty()) {
                if (cloudUi->browsingSourceId == o["id"].toString()) browserBox->hide();
                (*refreshCloudSources)();
                emit librarySourceChanged();
            }
        });
    });

    connect(cloudSignInBtn, &QPushButton::clicked, this, [=] {
        const auto prov = srcProvider->currentData().toString();
        cloudSignInBtn->setEnabled(false);
        api->post("/api/sources/oauth/start", {{"provider", prov}, {"mode", "local"}},
                  [guard, cloudUi, cloudSignInBtn, cloudCancelBtn, cloudPollTimer, status](QJsonObject o, QString err) {
            if (!guard) return;
            if (!err.isEmpty()) {
                cloudSignInBtn->setEnabled(true);
                status->setText(err);
                return;
            }
            cloudUi->activeOAuthId = o["id"].toString();
            cloudCancelBtn->show();
            status->setText(textValue(o["message"]).isEmpty() ? "Complete sign-in in your browser…" : textValue(o["message"]));
            cloudPollTimer->start();
        });
    });
    connect(cloudOpenUrlBtn, &QPushButton::clicked, this, [=] {
        if (!cloudUi->activeOAuthUrl.isEmpty()) QDesktopServices::openUrl(QUrl(cloudUi->activeOAuthUrl));
    });
    connect(cloudCancelBtn, &QPushButton::clicked, this, [=] {
        if (cloudUi->activeOAuthId.isEmpty()) return;
        const auto id = cloudUi->activeOAuthId;
        cloudUi->activeOAuthId.clear();
        cloudUi->activeOAuthUrl.clear();
        cloudOpenUrlBtn->hide();
        cloudCancelBtn->hide();
        cloudSignInBtn->setEnabled(true);
        api->post("/api/sources/oauth/cancel", {{"id", id}}, result);
    });
    connect(cloudTokenBtn, &QPushButton::clicked, this, [=] {
        const auto prov = srcProvider->currentData().toString();
        const auto tok = cloudTokenInput->text().trimmed();
        if (tok.isEmpty()) { status->setText("Paste the JSON token from rclone authorize."); return; }
        api->post("/api/sources/oauth/start", {{"provider", prov}, {"mode", "token"}, {"token", tok}},
                  [guard, cloudTokenInput, refreshCloudSources, loadRemoteFolder, result, keyboard](QJsonObject o, QString err) {
            if (!guard) return;
            result(o, err);
            if (err.isEmpty()) {
                cloudTokenInput->clear();
                keyboard->hide();
                (*refreshCloudSources)();
                const auto sid = o["source"].toObject()["id"].toString();
                if (!sid.isEmpty()) (*loadRemoteFolder)(sid, {});
            }
        }, 30000);
    });
    connect(smbConnectBtn, &QPushButton::clicked, this, [=] {
        smbConnectBtn->setEnabled(false);
        status->setText("Connecting to NAS…");
        api->post("/api/sources/nas", {
            {"host", smbHost->text().trimmed()},
            {"user", smbUser->text().trimmed()},
            {"password", smbPass->text()},
            {"domain", smbDomain->text().trimmed()},
        }, [guard, smbConnectBtn, smbPass, refreshCloudSources, loadRemoteFolder, result, keyboard](QJsonObject o, QString err) {
            if (!guard) return;
            smbConnectBtn->setEnabled(true);
            result(o, err);
            if (err.isEmpty()) {
                smbPass->clear();
                keyboard->hide();
                (*refreshCloudSources)();
                const auto sid = o["source"].toObject()["id"].toString();
                if (!sid.isEmpty()) (*loadRemoteFolder)(sid, {});
            }
        }, 35000);
    });

    connect(remoteRootBtn, &QPushButton::clicked, this, [=] { (*loadRemoteFolder)(cloudUi->browsingSourceId, {}); });
    connect(remoteUpBtn, &QPushButton::clicked, this, [=] {
        auto parts = cloudUi->browsingPath.split('/', Qt::SkipEmptyParts);
        if (!parts.isEmpty()) parts.removeLast();
        (*loadRemoteFolder)(cloudUi->browsingSourceId, parts.join('/'));
    });
    connect(remoteRefreshBtn, &QPushButton::clicked, this, [=] { (*loadRemoteFolder)(cloudUi->browsingSourceId, cloudUi->browsingPath); });
    connect(remoteDirList, &QListWidget::itemDoubleClicked, this, [=](QListWidgetItem *item) {
        if (!item) return;
        const auto child = item->data(Qt::UserRole).toString();
        const auto next = cloudUi->browsingPath.isEmpty() ? child : (cloudUi->browsingPath + "/" + child);
        (*loadRemoteFolder)(cloudUi->browsingSourceId, next);
    });
    connect(activateFolderBtn, &QPushButton::clicked, this, [=] {
        if (cloudUi->browsingSourceId.isEmpty()) return;
        api->post("/api/sources/activate", {
            {"id", cloudUi->browsingSourceId},
            {"folder", cloudUi->browsingPath},
            {"copyToLocal", copyLocalCheck->isChecked()},
        }, [guard, cloudUi, cloudPollTimer, refreshCloudSources, result](QJsonObject o, QString err) {
            if (!guard) return;
            result(o, err);
            if (err.isEmpty()) {
                cloudUi->hadRunningJob = true;
                cloudPollTimer->start();
                (*refreshCloudSources)();
            }
        }, 30000);
    });

    connect(cloudPollTimer, &QTimer::timeout, this, [=] {
        if (!cloudUi->activeOAuthId.isEmpty()) {
            api->get("/api/sources/oauth/status?id=" + cloudUi->activeOAuthId,
                     [guard, cloudUi, cloudSignInBtn, cloudOpenUrlBtn, cloudCancelBtn,
                      refreshCloudSources, loadRemoteFolder, status](QJsonObject o, QString err) {
                if (!guard || !err.isEmpty()) return;
                const auto st = o["status"].toString();
                const auto url = o["url"].toString();
                if (!url.isEmpty() && url != cloudUi->activeOAuthUrl) {
                    cloudUi->activeOAuthUrl = url;
                    cloudOpenUrlBtn->show();
                }
                if (st == "complete") {
                    const auto sid = o["sourceId"].toString();
                    cloudUi->activeOAuthId.clear();
                    cloudUi->activeOAuthUrl.clear();
                    cloudOpenUrlBtn->hide();
                    cloudCancelBtn->hide();
                    cloudSignInBtn->setEnabled(true);
                    status->setText("Cloud account connected.");
                    (*refreshCloudSources)();
                    if (!sid.isEmpty()) (*loadRemoteFolder)(sid, {});
                } else if (st == "failed" || st == "cancelled") {
                    cloudUi->activeOAuthId.clear();
                    cloudUi->activeOAuthUrl.clear();
                    cloudOpenUrlBtn->hide();
                    cloudCancelBtn->hide();
                    cloudSignInBtn->setEnabled(true);
                    status->setText(o["error"].toString().isEmpty() ? "Cloud sign-in cancelled." : o["error"].toString());
                }
            });
        }
        if (cloudUi->hadRunningJob) (*refreshCloudSources)();
    });

    connect(tabs, &QTabWidget::currentChanged, this, [tabs, sourcesPage, refreshCloudSources](int index) {
        auto *scroll = qobject_cast<QScrollArea *>(tabs->widget(index));
        if ((scroll && scroll->widget() == sourcesPage->parentWidget()) || tabs->widget(index) == sourcesPage->parentWidget()) {
            (*refreshCloudSources)();
        }
    });
    updateProviderUi();

    auto *audio = page("Audio");
    const auto setupApplianceAudio = [=](bool preview) {
        if (preview) {
            auto *description = new QLabel("Appliance output options are applied on a PiTunes device.");
            description->setWordWrap(true);
            audio->addRow(description);
        }
        auto *route = comboBox(audio); auto *device = comboBox(audio); auto *hat = comboBox(audio);
        device->setObjectName("applianceAudioDevice");
        auto *mixer = comboBox(audio); mixer->addItems({"software", "hardware", "none"});
        mixer->setObjectName("audioMixer");
        auto *wasapiMode = comboBox(audio);
        wasapiMode->setObjectName("windowsOutputMode");
        wasapiMode->addItem("Shared (Windows mixer)", "shared");
        wasapiMode->addItem("Exclusive (direct output)", "exclusive");
        route->setObjectName("applianceAudioRoute");
        audio->addRow("Output", route);
        auto *deviceLabel = new QLabel("ALSA device");
        audio->addRow(deviceLabel, device);
        audio->addRow("Pi DAC HAT", hat);
        audio->addRow("WASAPI mode", wasapiMode);
        wasapiMode->hide();
        audio->labelForField(wasapiMode)->hide();
        audio->addRow("Mixer", mixer);
        auto *mixerControl = comboBox(audio);
        auto *mixerLabel = new QLabel("Volume control");
        audio->addRow(mixerLabel, mixerControl);
        auto *ports = new QLabel;
        ports->setWordWrap(true);
        audio->addRow(ports);
        mixerLabel->hide(); mixerControl->hide(); ports->hide();
        auto *portRow = new QWidget;
        auto *portLayout = new QHBoxLayout(portRow);
        portLayout->setContentsMargins(0, 0, 0, 0);
        auto *portControl = comboBox(audio);
        auto *portState = comboBox(audio);
        auto *portVolume = new QSpinBox(portRow);
        portVolume->setRange(0, 100);
        portVolume->setSuffix("%");
        auto *applyPort = new QPushButton("Set", portRow);
        portLayout->addWidget(portControl, 1);
        portLayout->addWidget(portState);
        portLayout->addWidget(portVolume);
        portLayout->addWidget(applyPort);
        auto *portLabel = new QLabel("Hardware level");
        audio->addRow(portLabel, portRow);
        portLabel->hide(); portRow->hide();
        const auto showPort = [=] {
            const auto info = portControl->currentData().toJsonObject();
            const auto state = textValue(info["state"]);
            const bool automatic = textValue(info["name"]) == "Auto-Mute Mode";
            const bool hasSwitch = boolValue(info["switch"]) || boolValue(info["port"]);
            portState->setVisible(automatic || hasSwitch);
            portState->clear();
            if (automatic) {
                portState->addItems({"Enabled", "Disabled"});
                portState->setCurrentText(state);
            } else {
                portState->addItems({"Unmuted", "Muted"});
                portState->setCurrentIndex(state == "off" ? 1 : 0);
            }
            const bool haveVolume = boolValue(info["volume"]) && info["percent"].isDouble();
            portVolume->setVisible(haveVolume);
            if (haveVolume) portVolume->setValue(info["percent"].toInt());
        };
        connect(portControl, QOverload<int>::of(&QComboBox::currentIndexChanged), this, showPort);
        connect(applyPort, &QPushButton::clicked, this, [=] {
            const auto info = portControl->currentData().toJsonObject();
            const auto name = textValue(info["name"]);
            QJsonObject command{{"alsa", device->currentData().toString()}, {"control", name}};
            if (!portState->isHidden()) {
                const QString state = name == "Auto-Mute Mode" ? portState->currentText()
                    : portState->currentIndex() == 0 ? "unmute" : "mute";
                command.insert("state", state);
            }
            if (!portVolume->isHidden()) command.insert("percent", portVolume->value());
            api->post("/api/audio/mixer", command, result);
        });
        auto *testOutput = new QPushButton("Test Audio…", this);
        audio->addRow(testOutput);
        testOutput->hide();
        connect(testOutput, &QPushButton::clicked, this, [=] {
            if (QMessageBox::question(this, "Test Audio",
                    "A short tone will play on the selected device. Lower the speaker or headphone volume first.")
                    != QMessageBox::Yes) return;
            api->post("/api/audio/test", {{"alsa", device->currentData().toString()}}, result);
        });
        const auto refreshControls = [=] {
            const auto previous = mixerControl->currentData().toString();
            mixerControl->clear();
            mixerControl->addItem("Automatic", "");
            QStringList status;
            const auto previousPort = textValue(portControl->currentData().toJsonObject()["name"]);
            portControl->clear();
            for (const auto &entry : device->currentData(Qt::UserRole + 1).toJsonArray()) {
                const auto info = entry.toObject();
                const auto name = textValue(info["name"]);
                if (boolValue(info["volume"])) mixerControl->addItem(name, name);
                if (boolValue(info["level"]) || boolValue(info["port"]) || name == "Auto-Mute Mode")
                    portControl->addItem(name, info);
                const auto state = textValue(info["state"]);
                if (!state.isEmpty()) status << name + ": " + state;
            }
            const int selected = mixerControl->findData(previous);
            if (selected >= 0) mixerControl->setCurrentIndex(selected);
            const bool pc = route->currentData().toString() == "pc-alsa";
            const int chosenPort = portControl->findText(previousPort);
            if (chosenPort >= 0) portControl->setCurrentIndex(chosenPort);
            const bool analog = device->currentData(Qt::UserRole + 2).toString() == "analog";
            const bool showPorts = !preview && pc && analog && portControl->count() > 0;
            portLabel->setVisible(showPorts);
            portRow->setVisible(showPorts);
            testOutput->setVisible(!preview && pc);
            testOutput->setEnabled(device->currentIndex() > 0 || analog);
            showPort();
            const bool showControl = pc && device->currentIndex() > 0 && mixer->currentText() == "hardware"
                && mixerControl->count() > 1;
            mixerControl->setVisible(showControl);
            mixerLabel->setVisible(showControl);
            ports->setText(status.join(" · "));
            ports->setVisible(pc && !status.isEmpty());
        };
        connect(device, QOverload<int>::of(&QComboBox::currentIndexChanged), this, refreshControls);
        connect(mixer, &QComboBox::currentTextChanged, this, refreshControls);
        auto *applyOutput = button(audio, "Apply output", [=] {
            const bool windows = !wasapiMode->isHidden();
            QJsonObject settings{{"output", route->currentData().toString()}, {"alsa", device->currentData().toString()},
                {"dac_hat", hat->currentData().toString()},
                {"mixer", windows ? mixer->currentData().toString() : mixer->currentText()},
                {"mixer_control", mixerControl->isHidden() ? QString() : mixerControl->currentData().toString()}};
            if (windows) settings.insert("wasapi_mode", wasapiMode->currentData().toString());
            api->post("/api/audio/output", settings, [guard, result](QJsonObject o, QString error) {
                    result(o, error);
                    if (guard && error.isEmpty() && boolValue(o["reboot_required"]))
                        QMessageBox::information(guard, "Audio output", "Output saved. Restart the appliance to complete this change.");
                }, 90000);
        });
        applyOutput->setEnabled(false);
        const auto updateWindowsMixer = [=] {
            if (wasapiMode->isHidden()) return;
            auto *items = qobject_cast<QStandardItemModel *>(mixer->model());
            const int hardware = mixer->findData("hardware");
            if (!items || hardware < 0) return;
            const bool supported = device->currentData(Qt::UserRole + 3).toBool();
            auto *option = items->item(hardware);
            option->setEnabled(supported);
            option->setToolTip(supported ? QString() : QString("Windows did not report hardware volume for this device."));
            if (!supported && mixer->currentIndex() == hardware)
                mixer->setCurrentIndex(mixer->findData("software"));
            const auto available = device->currentData(Qt::UserRole + 4);
            applyOutput->setEnabled(!preview && device->currentIndex() >= 0 && (!available.isValid() || available.toBool()));
        };
        connect(device, QOverload<int>::of(&QComboBox::currentIndexChanged), this, updateWindowsMixer);
        auto *refreshOutputs = new QPushButton("Refresh outputs", this);
        audio->addRow(refreshOutputs);
        const auto readOutputs = [=] {
            refreshOutputs->setEnabled(false);
            api->get("/api/audio/devices", [=](QJsonObject o, QString error) {
            if (!guard) return;
            refreshOutputs->setEnabled(true);
            if (!error.isEmpty()) { result(o, error); return; }
            route->clear(); device->clear(); hat->clear();
            const bool pc = textValue(o["platform"]) == "pc";
            const bool windows = textValue(o["platform"]) == "windows";
            audio->labelForField(route)->setVisible(!pc && !windows);
            route->setVisible(!pc && !windows);
            audio->labelForField(hat)->setVisible(!pc && !windows);
            hat->setVisible(!pc && !windows);
            audio->labelForField(wasapiMode)->setVisible(windows);
            wasapiMode->setVisible(windows);
            if (windows && mixer->findData("software") < 0) {
                mixer->clear();
                mixer->addItem("Software (PiTunes volume)", "software");
                mixer->addItem("Hardware (device volume)", "hardware");
                mixer->addItem("None (use Windows or DAC volume)", "none");
            }
            deviceLabel->setText(pc || windows ? "Output device" : "ALSA device");
            if (pc) route->addItem("ALSA playback", "pc-alsa");
            for (const auto &v : pc ? QJsonArray{} : o["routes"].toArray()) {
                const auto r = v.toObject();
                route->addItem(r.isEmpty() ? textValue(v) : textValue(r["label"]), r.isEmpty() ? textValue(v) : textValue(r["id"]));
            }
            device->addItem(windows ? "Windows default output" : pc ? "Automatic (prefer built-in audio)" : "ALSA default", "default");
            if (windows) device->setItemData(0, boolValue(o["default_hardware_volume"]), Qt::UserRole + 3);
            for (const auto &v : o["devices"].toArray()) {
                const auto d = v.toObject();
                const auto id = textValue(d["alsa"]);
                if (id == "default") {
                    const auto resolved = d["resolved_device"].toObject();
                    if (pc && !resolved.isEmpty()) {
                        device->setItemText(0, "Automatic · " + textValue(resolved["label"]));
                        device->setItemData(0, resolved["controls"].toArray(), Qt::UserRole + 1);
                        device->setItemData(0, textValue(resolved["kind"]), Qt::UserRole + 2);
                    }
                    continue;
                }
                const auto availability = textValue(d["availability"]);
                auto label = textValue(d["label"]);
                if (windows && !availability.isEmpty()) label += " · " + availability;
                device->addItem(label, id);
                if (windows) {
                    const int item = device->count() - 1;
                    const bool available = !d.contains("available") || boolValue(d["available"]);
                    device->setItemData(item, boolValue(d["hardware_volume"]), Qt::UserRole + 3);
                    device->setItemData(item, available, Qt::UserRole + 4);
                    if (auto *items = qobject_cast<QStandardItemModel *>(device->model()))
                        items->item(item)->setEnabled(available);
                }
                device->setItemData(device->count() - 1, d["controls"].toArray(), Qt::UserRole + 1);
                device->setItemData(device->count() - 1, textValue(d["kind"]), Qt::UserRole + 2);
            }
            if (pc && device->count() == 1) result({}, "No ALSA playback devices detected. Check the hardware report.");
            for (const auto &v : o["hats"].toArray()) { const auto h = v.toObject(); hat->addItem(textValue(h["label"]), textValue(h["id"])); }
            hat->setEnabled(hat->count() > 0);
            const auto current = o["current"].toObject();
            for (auto pair : {qMakePair(route, QString("route")), qMakePair(device, QString("device")), qMakePair(hat, QString("dac_hat"))}) {
                const int i = pair.first->findData(textValue(current[pair.second])); if (i >= 0) pair.first->setCurrentIndex(i);
            }
            if (pc && device->currentIndex() == 0) {
                const auto oldDevice = textValue(current["device"]);
                const auto match = QRegularExpression("^(?:plug)?hw:(\\d+),(\\d+)$").match(oldDevice);
                if (match.hasMatch()) {
                    for (const auto &value : o["devices"].toArray()) {
                        const auto d = value.toObject();
                        if (d["card"].toInt(-1) == match.captured(1).toInt() && d["device"].toInt(-1) == match.captured(2).toInt())
                            device->setCurrentIndex(device->findData(textValue(d["alsa"])));
                    }
                }
            }
            if (windows) {
                mixer->setCurrentIndex(qMax(0, mixer->findData(textValue(current["mixer"]))));
                wasapiMode->setCurrentIndex(qMax(0, wasapiMode->findData(textValue(current["wasapi_mode"]))));
            } else mixer->setCurrentText(textValue(current["mixer"]));
            refreshControls();
            const int control = mixerControl->findData(textValue(current["mixer_control"]));
            if (control >= 0) mixerControl->setCurrentIndex(control);
            applyOutput->setEnabled(!preview && route->count() > 0);
            updateWindowsMixer();
            if (windows && !textValue(o["message"]).isEmpty()) result(o, {});
            }, 20000);
        };
        connect(refreshOutputs, &QPushButton::clicked, this, readOutputs);
        m_refreshAudio = readOutputs;
        readOutputs();
    };
#ifdef Q_OS_MACOS
    const auto setupMacAudio = [=] {
        auto *outputs = comboBox(audio);
        outputs->setObjectName("systemSoundOutput");
        audio->addRow("System sound output", outputs);
        auto *description = new QLabel("Playback on this computer follows the system sound output.");
        description->setWordWrap(true);
        audio->addRow(description);
        populateMacOutputs(outputs);
        auto *apply = button(audio, "Set system output", [=] {
            const auto device = AudioDeviceID(outputs->currentData().toUInt());
            const auto error = AudioObjectSetPropertyData(kAudioObjectSystemObject, &defaultOutput, 0, nullptr,
                                                           sizeof(device), &device);
            populateMacOutputs(outputs);
            result({}, error == noErr ? QString() : QString("Could not change the system sound output."));
        });
        apply->setEnabled(outputs->currentIndex() >= 0);
        connect(outputs, QOverload<int>::of(&QComboBox::currentIndexChanged), apply, [apply](int row) { apply->setEnabled(row >= 0); });
    };
    const auto host = api->baseUrl().host();
    if (api->isStandalone()) {
        setupMacAudio();
    } else if (host == "localhost" || QHostAddress(host).isLoopback()) {
        auto *checking = new QLabel("Checking sound output…");
        audio->addRow(checking);
        api->get("/api/system/info", [=](QJsonObject info, QString error) {
            if (!guard) return;
            audio->removeRow(checking);
            if (!error.isEmpty() || textValue(info["os"].toObject()["name"]) != "Darwin") {
                setupApplianceAudio(false);
                return;
            }
            setupMacAudio();
            setupApplianceAudio(true);
        });
    } else
#endif
    setupApplianceAudio(false);

    // Equalizer tab (right after Audio)
    auto *eqForm = page("Equalizer");
    eqForm->setSpacing(6);
    auto *eqBanner = new QLabel(this);
    eqBanner->setObjectName("eqUnsupportedBanner");
    eqBanner->setWordWrap(true);
    eqBanner->setStyleSheet("color: #c8d2e5; background: #1a202d; border: 1px solid #30394b; border-radius: 5px; padding: 6px 8px; font-size: 12px;");
    eqBanner->hide();
    eqForm->addRow(eqBanner);

    auto *eqHeaderRow = new QHBoxLayout;
    eqHeaderRow->setContentsMargins(0, 0, 0, 0);
    auto *eqHeaderLabel = new QLabel("10-band graphic equalizer", this);
    auto eqHeaderFont = eqHeaderLabel->font();
    eqHeaderFont.setWeight(QFont::DemiBold);
    eqHeaderLabel->setFont(eqHeaderFont);
    auto *eqEnableToggle = new SmoothPillButton("Off", this);
    eqEnableToggle->setObjectName("eqEnableToggle");
    eqEnableToggle->setFontPixelSize(12);
    eqEnableToggle->setFixedSize(62, 24);
    eqEnableToggle->setCheckable(true);
    eqEnableToggle->setCursor(Qt::PointingHandCursor);
    eqHeaderRow->addWidget(eqHeaderLabel);
    eqHeaderRow->addStretch();
    eqHeaderRow->addWidget(eqEnableToggle);
    eqForm->addRow(eqHeaderRow);

    auto *eqPresetCombo = comboBox(eqForm);
    eqPresetCombo->setObjectName("eqPresetCombo");
    eqForm->addRow("Preset", eqPresetCombo);

    auto *eqBandsFrame = new QFrame(this);
    eqBandsFrame->setObjectName("eqBandsContainer");
    auto *eqBandsLayout = new QHBoxLayout(eqBandsFrame);
    eqBandsLayout->setContentsMargins(5, 5, 5, 5);
    eqBandsLayout->setSpacing(2);
    auto eqBandSliders = std::make_shared<std::array<EqSlider *, kEqualizerBandCount>>();
    auto eqBandLabels = std::make_shared<std::array<QLabel *, kEqualizerBandCount>>();
    for (int i = 0; i < kEqualizerBandCount; ++i) {
        auto *col = new QVBoxLayout;
        col->setContentsMargins(0, 0, 0, 0);
        col->setSpacing(3);
        auto *valLabel = new QLabel("0", eqBandsFrame);
        valLabel->setObjectName("eqBandValue");
        valLabel->setAlignment(Qt::AlignCenter);
        valLabel->setMinimumWidth(34);
        auto *slider = new EqSlider(Qt::Vertical, eqBandsFrame);
        slider->setObjectName(QString("eqBandSlider%1").arg(i));
        slider->setRange(int(kEqualizerGainMin * 2), int(kEqualizerGainMax * 2));
        slider->setSingleStep(1);
        slider->setPageStep(2);
        slider->setValue(0);
        slider->setAccessibleName(QString("%1 Hz band").arg(EqualizerSettings::formatFrequency(kEqualizerFrequencies[i])));
        slider->setToolTip(QString("%1 Hz — double-click to reset to 0 dB").arg(EqualizerSettings::formatFrequency(kEqualizerFrequencies[i])));
        auto *freqLabel = new QLabel(EqualizerSettings::formatFrequency(kEqualizerFrequencies[i]), eqBandsFrame);
        freqLabel->setObjectName("eqBandFreq");
        freqLabel->setAlignment(Qt::AlignCenter);
        col->addWidget(valLabel, 0, Qt::AlignHCenter);
        col->addWidget(slider, 1, Qt::AlignHCenter);
        col->addWidget(freqLabel, 0, Qt::AlignHCenter);
        eqBandsLayout->addLayout(col, 1);
        (*eqBandSliders)[i] = slider;
        (*eqBandLabels)[i] = valLabel;
    }
    eqForm->addRow(eqBandsFrame);

    auto *eqPreampRow = new QHBoxLayout;
    eqPreampRow->setContentsMargins(0, 0, 0, 0);
    eqPreampRow->setSpacing(8);
    auto *eqPreampSlider = new EqSlider(Qt::Horizontal, this);
    eqPreampSlider->setObjectName("eqPreampSlider");
    eqPreampSlider->setRange(int(kEqualizerPreampMin * 2), int(kEqualizerPreampMax * 2));
    eqPreampSlider->setSingleStep(1);
    eqPreampSlider->setPageStep(2);
    eqPreampSlider->setValue(0);
    eqPreampSlider->setToolTip("Preamp gain — double-click to reset to 0 dB");
    auto *eqPreampValue = new QLabel("0 dB", this);
    eqPreampValue->setObjectName("eqPreampValue");
    eqPreampValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    eqPreampValue->setFixedWidth(52);
    eqPreampRow->addWidget(eqPreampSlider, 1);
    eqPreampRow->addWidget(eqPreampValue);
    eqForm->addRow("Preamp", eqPreampRow);

    auto *eqActionsRow = new QHBoxLayout;
    eqActionsRow->setContentsMargins(0, 0, 0, 0);
    eqActionsRow->setSpacing(6);
    auto *eqResetBtn = new QPushButton("Reset to Flat", this);
    eqResetBtn->setObjectName("eqResetBtn");
    eqResetBtn->setMinimumHeight(28);
    auto *eqSaveBtn = new QPushButton("Save preset…", this);
    eqSaveBtn->setObjectName("eqSavePresetBtn");
    eqSaveBtn->setMinimumHeight(28);
    auto *eqDeleteBtn = new QPushButton("Delete preset", this);
    eqDeleteBtn->setObjectName("eqDeletePresetBtn");
    eqDeleteBtn->setMinimumHeight(28);
    eqDeleteBtn->setEnabled(false);
    eqActionsRow->addWidget(eqResetBtn);
    eqActionsRow->addWidget(eqSaveBtn);
    eqActionsRow->addWidget(eqDeleteBtn);
    eqActionsRow->addStretch();
    eqForm->addRow(eqActionsRow);

    auto *eqHint = new QLabel("Double-click any slider to reset to 0 dB. A transparent limiter prevents clipping on strong boosts.", this);
    eqHint->setObjectName("eqHint");
    eqHint->setWordWrap(true);
    eqForm->addRow(eqHint);

    struct EqUiState {
        EqualizerSettings settings;
        bool supported = true;
        bool syncing = false;
        quint64 revision = 0;
    };
    auto eqState = std::make_shared<EqUiState>();
    auto *eqDragDebounce = new QTimer(this);
    eqDragDebounce->setSingleShot(true);
    eqDragDebounce->setInterval(35);

    const auto renderEqUi = [eqState, eqBanner, eqEnableToggle, eqPresetCombo, eqBandSliders, eqBandLabels,
                             eqPreampSlider, eqPreampValue, eqResetBtn, eqSaveBtn, eqDeleteBtn](const QString &unsupportedMsg = {}) {
        eqState->syncing = true;
        const bool supported = eqState->supported;
        const auto &s = eqState->settings;

        if (!supported) {
            eqBanner->setText(unsupportedMsg.isEmpty()
                ? QString("Equalizer is unavailable on this audio output.")
                : unsupportedMsg);
            eqBanner->show();
        } else {
            eqBanner->hide();
        }

        {
            const QSignalBlocker b(eqEnableToggle);
            eqEnableToggle->setEnabled(supported);
            eqEnableToggle->setChecked(supported && s.enabled);
            eqEnableToggle->setText((supported && s.enabled) ? "On" : "Off");
        }

        // Rebuild preset dropdown cleanly
        {
            const QSignalBlocker b(eqPresetCombo);
            eqPresetCombo->clear();
            eqPresetCombo->setEnabled(supported);
            if (s.presetId.isEmpty()) {
                eqPresetCombo->addItem("Custom (unsaved)", QString());
            }
            for (const auto &p : EqualizerSettings::builtInPresets()) {
                eqPresetCombo->addItem(p.name, p.id);
            }
            if (!s.customPresets.isEmpty()) {
                eqPresetCombo->addItem("— Custom presets —", QString("__sep__"));
                if (auto *model = qobject_cast<QStandardItemModel *>(eqPresetCombo->model())) {
                    if (auto *hdr = model->item(eqPresetCombo->count() - 1)) {
                        hdr->setEnabled(false);
                    }
                }
                for (const auto &p : s.customPresets) {
                    eqPresetCombo->addItem(p.name, p.id);
                }
            }
            const int idx = eqPresetCombo->findData(s.presetId);
            eqPresetCombo->setCurrentIndex(idx >= 0 ? idx : 0);
        }

        const bool bypassed = !supported || !s.enabled;
        for (int i = 0; i < kEqualizerBandCount; ++i) {
            auto *slider = (*eqBandSliders)[i];
            const QSignalBlocker b(slider);
            slider->setEnabled(supported);
            slider->setBypassed(bypassed);
            slider->setValue(int(std::lround(s.bands[i] * 2.0)));
            (*eqBandLabels)[i]->setText(EqualizerSettings::formatDb(s.bands[i], false));
        }

        {
            const QSignalBlocker b(eqPreampSlider);
            eqPreampSlider->setEnabled(supported);
            eqPreampSlider->setBypassed(bypassed);
            eqPreampSlider->setValue(int(std::lround(s.preamp * 2.0)));
        }
        eqPreampValue->setText(EqualizerSettings::formatDb(s.preamp, true));

        const auto *activePreset = s.findPreset(s.presetId);
        eqResetBtn->setEnabled(supported);
        eqSaveBtn->setEnabled(supported);
        eqDeleteBtn->setEnabled(supported && activePreset && !activePreset->builtIn);
        eqState->syncing = false;
    };

    const auto applyEqResponse = [guard, eqState, renderEqUi, result](const QJsonObject &o, const QString &err,
                                                                      bool showStatus, quint64 reqRev, bool syncUi) {
        if (!guard) return;
        if (!err.isEmpty()) {
            if (showStatus) result(o, err);
            return;
        }
        if (reqRev != eqState->revision) return;
        eqState->supported = !o.contains("supported") || boolValue(o["supported"]);
        if (syncUi || !eqState->supported) {
            eqState->settings = EqualizerSettings::fromJson(o);
            renderEqUi(textValue(o["message"]));
        }
        if (showStatus && !textValue(o["message"]).isEmpty() && eqState->supported) {
            result(o, {});
        }
    };

    const auto sendEqState = [api, eqState, applyEqResponse](bool persist, bool syncUi) {
        const quint64 rev = eqState->revision;
        QJsonArray bandsArr;
        for (double g : eqState->settings.bands) bandsArr.append(g);
        QJsonObject payload{
            {"enabled", eqState->settings.enabled},
            {"preamp", eqState->settings.preamp},
            {"bands", bandsArr},
            {"persist", persist}
        };
        api->post("/api/audio/equalizer", payload, [applyEqResponse, rev, syncUi](QJsonObject o, QString err) {
            applyEqResponse(o, err, false, rev, syncUi);
        });
    };

    connect(eqDragDebounce, &QTimer::timeout, this, [sendEqState] { sendEqState(false, false); });

    connect(eqEnableToggle, &QPushButton::toggled, this, [eqState, renderEqUi, sendEqState](bool on) {
        if (eqState->syncing) return;
        ++eqState->revision;
        eqState->settings.setEnabled(on);
        renderEqUi();
        sendEqState(true, true);
    });

    connect(eqPresetCombo, QOverload<int>::of(&QComboBox::activated), this, [api, eqState, eqPresetCombo, applyEqResponse](int index) {
        if (eqState->syncing) return;
        const auto id = eqPresetCombo->itemData(index).toString();
        if (id.isEmpty() || id == "__sep__") return;
        const quint64 rev = ++eqState->revision;
        api->post("/api/audio/equalizer", {{"action", "apply_preset"}, {"presetId", id}},
                  [applyEqResponse, rev](QJsonObject o, QString err) { applyEqResponse(o, err, true, rev, true); });
    });

    for (int i = 0; i < kEqualizerBandCount; ++i) {
        auto *slider = (*eqBandSliders)[i];
        auto *valLabel = (*eqBandLabels)[i];
        connect(slider, &QSlider::valueChanged, this, [eqState, valLabel, eqPresetCombo, eqDeleteBtn, eqDragDebounce, i](int steps) {
            if (eqState->syncing) return;
            ++eqState->revision;
            const double db = steps * 0.5;
            eqState->settings.setBand(i, db);
            valLabel->setText(EqualizerSettings::formatDb(db, false));
            const auto matched = eqState->settings.presetId;
            const QSignalBlocker b(eqPresetCombo);
            if (matched.isEmpty()) {
                if (eqPresetCombo->itemData(0).toString() != QString()) {
                    eqPresetCombo->insertItem(0, "Custom (unsaved)", QString());
                }
                eqPresetCombo->setCurrentIndex(0);
                eqDeleteBtn->setEnabled(false);
            } else {
                const int idx = eqPresetCombo->findData(matched);
                if (idx >= 0) eqPresetCombo->setCurrentIndex(idx);
                const auto *p = eqState->settings.findPreset(matched);
                eqDeleteBtn->setEnabled(p && !p->builtIn);
            }
            eqDragDebounce->start();
        });
        connect(slider, &QSlider::sliderReleased, this, [eqState, eqDragDebounce, sendEqState] {
            if (eqState->syncing) return;
            eqDragDebounce->stop();
            sendEqState(true, true);
        });
        slider->setResetCallback([eqState, eqDragDebounce, sendEqState] {
            if (eqState->syncing) return;
            eqDragDebounce->stop();
            sendEqState(true, true);
        });
    }

    connect(eqPreampSlider, &QSlider::valueChanged, this, [eqState, eqPreampValue, eqDragDebounce](int steps) {
        if (eqState->syncing) return;
        ++eqState->revision;
        const double db = steps * 0.5;
        eqState->settings.setPreamp(db);
        eqPreampValue->setText(EqualizerSettings::formatDb(db, true));
        eqDragDebounce->start();
    });
    connect(eqPreampSlider, &QSlider::sliderReleased, this, [eqState, eqDragDebounce, sendEqState] {
        if (eqState->syncing) return;
        eqDragDebounce->stop();
        sendEqState(true, true);
    });
    eqPreampSlider->setResetCallback([eqState, eqDragDebounce, sendEqState] {
        if (eqState->syncing) return;
        eqDragDebounce->stop();
        sendEqState(true, true);
    });

    connect(eqResetBtn, &QPushButton::clicked, this, [api, eqState, eqDragDebounce, applyEqResponse] {
        eqDragDebounce->stop();
        const quint64 rev = ++eqState->revision;
        api->post("/api/audio/equalizer", {{"action", "reset"}},
                  [applyEqResponse, rev](QJsonObject o, QString err) { applyEqResponse(o, err, true, rev, true); });
    });

    connect(eqSaveBtn, &QPushButton::clicked, this, [this, api, eqState, applyEqResponse] {
        const QString name = promptEqualizerPresetName(this);
        if (name.isEmpty()) return;
        const quint64 rev = ++eqState->revision;
        api->post("/api/audio/equalizer", {{"action", "save_preset"}, {"name", name}},
                  [applyEqResponse, rev](QJsonObject o, QString err) { applyEqResponse(o, err, true, rev, true); });
    });

    connect(eqDeleteBtn, &QPushButton::clicked, this, [this, api, eqState, applyEqResponse] {
        const auto *active = eqState->settings.findPreset(eqState->settings.presetId);
        if (!active || active->builtIn) return;
        if (QMessageBox::question(this, "Delete preset",
                QString("Delete custom preset \"%1\"?").arg(active->name)) != QMessageBox::Yes) return;
        const quint64 rev = ++eqState->revision;
        api->post("/api/audio/equalizer", {{"action", "delete_preset"}, {"id", active->id}},
                  [applyEqResponse, rev](QJsonObject o, QString err) { applyEqResponse(o, err, true, rev, true); });
    });

    renderEqUi();
    {
        const quint64 initialRev = eqState->revision;
        api->get("/api/audio/equalizer", [applyEqResponse, initialRev](QJsonObject o, QString err) {
            applyEqResponse(o, err, false, initialRev, true);
        });
    }

    if (api->isStandalone()) {
        auto *system = page("System");
        setupDisplaySettings(system);
#ifdef Q_OS_WIN
        const QString runKey = "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run";
        auto *startup = new SettingsCheckBox("Start PiTunes Native when I sign in", this);
        const QString value = '"' + QDir::toNativeSeparators(QCoreApplication::applicationFilePath()) + '"';
        startup->setChecked(QSettings(runKey, QSettings::NativeFormat).value("PiTunes Native").toString() == value);
        system->addRow(startup);
        connect(startup, &QCheckBox::toggled, this, [=](bool checked) {
            QSettings run(runKey, QSettings::NativeFormat);
            if (checked) run.setValue("PiTunes Native", value);
            else if (run.value("PiTunes Native").toString() == value) run.remove("PiTunes Native");
            run.sync();
            if (run.status() != QSettings::NoError) status->setText("Could not update Windows startup.");
        });
#endif
        selectInitialTab();
        return;
    }

    auto *network = page("Network");
    auto *netStatus = new QLabel; netStatus->setWordWrap(true); network->addRow(netStatus);
    auto *ssid = field(network, "Wi-Fi name"); auto *password = field(network, "Wi-Fi password", true);
    auto *country = field(network, "Country code"); country->setText("GB");
    const auto refreshWifi = [=] {
        api->get("/api/network/wifi/status", [guard, netStatus](QJsonObject o, QString error) {
            if (!guard) return;
            if (!error.isEmpty()) { netStatus->setText(error); return; }
            const auto diagnostics = o["diagnostics"].toObject();
            const auto iface = textValue(diagnostics["interface"]);
            const auto ip = textValue(o["ip"]);
            QString status = "Network: " + textValue(o["mode"]);
            if (!ip.isEmpty()) status += " · " + ip;
            if (!diagnostics.isEmpty()) {
                status += iface.isEmpty() ? "\nNo Wi-Fi interface detected." : "\nWi-Fi interface: " + iface;
                const auto driver = textValue(diagnostics["driver"]);
                if (!driver.isEmpty()) status += " · " + driver;
                const auto radio = textValue(diagnostics["radio"]);
                if (!radio.isEmpty()) status += " · Radio " + radio;
                if (boolValue(diagnostics["hard_blocked"])) status += "\nWi-Fi blocked by a hardware switch.";
                else if (boolValue(diagnostics["soft_blocked"])) status += "\nWi-Fi is software-blocked.";
                for (const auto &device : diagnostics["pci_devices"].toArray()) {
                    const auto observation = device.toObject();
                    const auto id = textValue(observation["id"]);
                    const auto bound = textValue(observation["driver"]);
                    if (!id.isEmpty()) status += "\nWireless PCI ID: " + id + (bound.isEmpty() ? " · no driver" : " · " + bound);
                }
                if (boolValue(diagnostics["b43_loaded"]) && !boolValue(diagnostics["b43_ucode15_present"]))
                    status += "\nb43 firmware missing. See the Atom hardware guide for offline installation.";
            }
            netStatus->setText(status);
        }, 30000);
    };
    button(network, "Refresh network status", refreshWifi);
    auto *networks = comboBox(network); network->addRow("Available networks", networks);
    connect(networks, QOverload<int>::of(&QComboBox::activated), this, [=](int) { ssid->setText(networks->currentText()); });
    auto *wifiActions = new QHBoxLayout;
    network->addRow(wifiActions);
    button(network, "Scan Wi-Fi", [=] {
        api->get("/api/network/wifi/scan", [guard, networks, result](QJsonObject o, QString error) {
            if (!guard) return;
            result(o, error);
            if (!error.isEmpty()) return;
            networks->clear(); for (const auto &v : o["networks"].toArray()) networks->addItem(textValue(v.toObject()["ssid"]));
        }, 45000);
    }, wifiActions);
    button(network, "Connect Wi-Fi", [=] {
        api->post("/api/network/wifi/connect", {{"ssid", ssid->text()}, {"password", password->text()}, {"country", country->text()}}, result);
        password->clear(); keyboard->hide();
    }, wifiActions);
    wifiActions->addStretch();
    button(network, "Start recovery hotspot", [=] { api->post("/api/network/hotspot/start", {}, result); });
    button(network, "Stop recovery hotspot", [=] { api->post("/api/network/hotspot/stop", {}, result); });

    connect(tabs, &QTabWidget::currentChanged, this, [tabs, network, refreshWifi](int index) {
        auto *scroll = qobject_cast<QScrollArea *>(tabs->widget(index));
        if ((scroll && scroll->widget() == network->parentWidget()) || tabs->widget(index) == network->parentWidget()) {
            refreshWifi();
        }
    });

    auto *system = page("System");
    setupDisplaySettings(system);
    for (const auto &name : {QString("ssh"), QString("bluetooth"), QString("airplay")}) {
        auto *choice = comboBox(system); choice->addItems({"Stopped", "Enabled"}); system->addRow(name, choice);
        connect(choice, QOverload<int>::of(&QComboBox::activated), this, [=](int i) {
            api->post("/api/services/control", {{"service", name}, {"action", i == 1 ? "start" : "stop"}}, result, 60000);
        });
        api->get("/api/services", [guard, choice, name](QJsonObject o, QString error) {
            if (!guard || !error.isEmpty()) return;
            const auto components = o["services"].toObject()[name].toArray();
            bool active = false; for (const auto &v : components) if (textValue(v.toObject()["active"]) == "active") active = true;
            choice->setCurrentIndex(active ? 1 : 0);
        }, 60000);
    }
    auto *about = new QLabel; about->setWordWrap(true); system->addRow(about);
    button(system, "About this system", [=] {
        api->get("/api/system/info", [guard, about](QJsonObject o, QString error) {
            if (!guard) return;
            const auto version = o["pitunes"].toObject();
            about->setText(error.isEmpty() ? "PiTunes Native · " + textValue(version["version"]) + "\n" + textValue(o["hostname"]) : error);
        }, 30000);
    });
    system->addRow(new QLabel("Native software updates are disabled pending installation and rollback validation."));
    for (const auto &action : {QString("reboot"), QString("shutdown")}) {
        button(system, action == "reboot" ? "Restart…" : "Shut down…", [=] {
            if (QMessageBox::question(this, "PiTunes", "Confirm " + action + "?") == QMessageBox::Yes)
                api->post("/api/system/control", {{"action", action}}, result);
        });
    }
    selectInitialTab();
}

Qt::Edges SettingsDialog::hitResizeEdges(const QPoint &pos) const {
    constexpr int margin = 6;
    Qt::Edges edges;
    if (pos.x() < margin) edges |= Qt::LeftEdge;
    else if (pos.x() >= width() - margin) edges |= Qt::RightEdge;
    if (pos.y() < margin) edges |= Qt::TopEdge;
    else if (pos.y() >= height() - margin) edges |= Qt::BottomEdge;
    return edges;
}

void SettingsDialog::updateResizeCursor(const QPoint &pos) {
    const Qt::Edges edges = hitResizeEdges(pos);
    if (!edges) {
        if (m_surface) m_surface->unsetCursor();
        return;
    }
    Qt::CursorShape shape = Qt::ArrowCursor;
    if ((edges == (Qt::LeftEdge | Qt::TopEdge)) || (edges == (Qt::RightEdge | Qt::BottomEdge)))
        shape = Qt::SizeFDiagCursor;
    else if ((edges == (Qt::RightEdge | Qt::TopEdge)) || (edges == (Qt::LeftEdge | Qt::BottomEdge)))
        shape = Qt::SizeBDiagCursor;
    else if (edges & (Qt::LeftEdge | Qt::RightEdge))
        shape = Qt::SizeHorCursor;
    else if (edges & (Qt::TopEdge | Qt::BottomEdge))
        shape = Qt::SizeVerCursor;
    if (m_surface) m_surface->setCursor(shape);
}

bool SettingsDialog::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_surface) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton) {
                const QPoint pos = mapFromGlobal(mouse->globalPos());
                const Qt::Edges edges = hitResizeEdges(pos);
                if (edges) {
                    m_activeResizeEdges = edges;
                    m_resizePressGlobal = mouse->globalPos();
                    m_resizeStartGeom = geometry();
                    auto *win = windowHandle();
                    m_manualResize = !win || !win->startSystemResize(edges);
                    return true;
                }
            }
        } else if (event->type() == QEvent::MouseMove) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (m_manualResize && (mouse->buttons() & Qt::LeftButton) && m_activeResizeEdges) {
                const QPoint delta = mouse->globalPos() - m_resizePressGlobal;
                QRect next = m_resizeStartGeom;
                if (m_activeResizeEdges & Qt::LeftEdge) {
                    const int newLeft = qMin(m_resizeStartGeom.right() - minimumWidth() + 1,
                                             m_resizeStartGeom.left() + delta.x());
                    next.setLeft(newLeft);
                } else if (m_activeResizeEdges & Qt::RightEdge) {
                    next.setWidth(qMax(minimumWidth(), m_resizeStartGeom.width() + delta.x()));
                }
                if (m_activeResizeEdges & Qt::TopEdge) {
                    const int newTop = qMin(m_resizeStartGeom.bottom() - minimumHeight() + 1,
                                            m_resizeStartGeom.top() + delta.y());
                    next.setTop(newTop);
                } else if (m_activeResizeEdges & Qt::BottomEdge) {
                    next.setHeight(qMax(minimumHeight(), m_resizeStartGeom.height() + delta.y()));
                }
                setGeometry(next);
                return true;
            }
            updateResizeCursor(mapFromGlobal(mouse->globalPos()));
        } else if (event->type() == QEvent::MouseButtonRelease) {
            if (m_manualResize) {
                m_manualResize = false;
                m_activeResizeEdges = {};
                return true;
            }
        } else if (event->type() == QEvent::Leave) {
            if (!m_manualResize && m_surface) m_surface->unsetCursor();
        }
    }
    return QDialog::eventFilter(watched, event);
}

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
bool SettingsDialog::nativeEvent(const QByteArray &eventType, void *message, qintptr *result) {
#else
bool SettingsDialog::nativeEvent(const QByteArray &eventType, void *message, long *result) {
#endif
#ifdef Q_OS_WIN
    const auto *msg = static_cast<const MSG *>(message);
    // WM_DEVICECHANGE (0x0219): refresh Windows audio outputs when a USB DAC is plugged/unplugged.
    if (msg && msg->message == 0x0219 && m_refreshAudio) {
        m_audioDeviceDebounce.start();
    }
#endif
    return QDialog::nativeEvent(eventType, message, result);
}
}
