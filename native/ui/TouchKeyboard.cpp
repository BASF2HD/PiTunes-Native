#include "TouchKeyboard.h"
#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
namespace PiTunes {
namespace {
QPointer<TouchInputController> g_touchController;
bool g_touchMode = false;
constexpr qint64 touchMouseGraceMs = 600;
constexpr int realMouseRevealDistancePx = 6;

QPoint mouseGlobalPos(const QMouseEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->globalPosition().toPoint();
#else
    return event->globalPos();
#endif
}
} // namespace

TouchInputController::TouchInputController(QApplication *app, bool startHidden) : QObject(app) {
    if (app) app->installEventFilter(this);
    if (startHidden) hideCursor();
}

TouchInputController::~TouchInputController() {
    showCursor();
    if (g_touchController == this) g_touchController = nullptr;
}

TouchInputController *TouchInputController::install(QApplication *app, bool startHidden) {
    if (!app) return nullptr;
    if (g_touchController) {
        if (startHidden) g_touchController->hideCursor();
        return g_touchController;
    }
    g_touchController = new TouchInputController(app, startHidden);
    return g_touchController;
}

bool TouchInputController::isTouchMode() {
    return g_touchMode;
}

bool TouchInputController::isCursorHidden() {
    return g_touchController && g_touchController->m_cursorHidden;
}

void TouchInputController::setTouchMode(bool enabled) {
    g_touchMode = enabled;
    if (qApp) qApp->setProperty("pitunesTouchMode", enabled);
    if (g_touchController) {
        if (enabled) g_touchController->markTouchActivity();
        else g_touchController->showCursor();
    }
}

void TouchInputController::resetForTesting() {
    g_touchMode = false;
    if (qApp) qApp->setProperty("pitunesTouchMode", false);
    if (g_touchController) {
        g_touchController->showCursor();
        g_touchController->m_hasMouseAnchor = false;
        g_touchController->m_lastTouch.invalidate();
    }
}

void TouchInputController::hideCursor() {
    if (m_cursorHidden) return;
    QApplication::setOverrideCursor(Qt::BlankCursor);
    m_cursorHidden = true;
    m_hasMouseAnchor = false;
}

void TouchInputController::showCursor() {
    if (!m_cursorHidden) return;
    QApplication::restoreOverrideCursor();
    m_cursorHidden = false;
}

void TouchInputController::markTouchActivity() {
    g_touchMode = true;
    if (qApp) qApp->setProperty("pitunesTouchMode", true);
    m_lastTouch.restart();
    hideCursor();
}

bool TouchInputController::eventFilter(QObject *watched, QEvent *event) {
    switch (event->type()) {
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::TouchEnd:
        markTouchActivity();
        break;
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseButtonDblClick:
    case QEvent::MouseMove: {
        const auto *mouse = static_cast<const QMouseEvent *>(event);
        if (mouse->source() != Qt::MouseEventNotSynthesized) {
            markTouchActivity();
            break;
        }
        // Ignore X11/XI2 pointer-emulated core motion emitted alongside touch.
        if (m_lastTouch.isValid() && m_lastTouch.elapsed() < touchMouseGraceMs) break;
        const QPoint globalPos = mouseGlobalPos(mouse);
        if (event->type() == QEvent::MouseMove) {
            if (!m_hasMouseAnchor) {
                m_mouseAnchor = globalPos;
                m_hasMouseAnchor = true;
                break;
            }
            if ((globalPos - m_mouseAnchor).manhattanLength() < realMouseRevealDistancePx) break;
        }
        g_touchMode = false;
        if (qApp) qApp->setProperty("pitunesTouchMode", false);
        showCursor();
        m_mouseAnchor = globalPos;
        m_hasMouseAnchor = true;
        break;
    }
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

TouchKeyboard::TouchKeyboard(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this); layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(2);
    for (const QString &keys : {QString("1234567890"), QString("qwertyuiop"), QString("asdfghjkl"), QString("zxcvbnm./-_@")}) {
        auto *row = new QHBoxLayout; row->setSpacing(2); layout->addLayout(row);
        for (QChar key : keys) {
            auto *button = new QPushButton(QString(key), this); button->setFocusPolicy(Qt::NoFocus);
            button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            button->setFixedHeight(29); row->addWidget(button);
            connect(button, &QPushButton::clicked, this, [this, button] { if (m_target) m_target->insert(button->text()); });
        }
    }
    auto *row = new QHBoxLayout; layout->addLayout(row);
    for (const QString &label : {QString("Shift"), QString("Space"), QString("Backspace"), QString("Done")}) {
        auto *button = new QPushButton(label, this); button->setFocusPolicy(Qt::NoFocus);
        button->setFixedHeight(29); row->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, label] {
            if (label == "Done") { hide(); return; }
            if (!m_target) return;
            if (label == "Space") m_target->insert(" ");
            else if (label == "Backspace") m_target->backspace();
            else for (auto *key : findChildren<QPushButton *>()) {
                if (key->text().size() == 1) {
                    const auto current = key->text();
                    key->setText(current == current.toLower() ? current.toUpper() : current.toLower());
                }
            }
        });
    }
    hide();
}
void TouchKeyboard::watch(QLineEdit *field, bool automatic) {
    field->setProperty("touchKeyboardAutomatic", automatic); field->installEventFilter(this);
}
void TouchKeyboard::openFor(QLineEdit *field) {
    m_target = field;
    field->setFocus();
    show();
    emit editing(field);
}
bool TouchKeyboard::eventFilter(QObject *watched, QEvent *event) {
    auto *field = qobject_cast<QLineEdit *>(watched);
    switch (event->type()) {
    case QEvent::TouchBegin:
        if (field && !field->isReadOnly()) openFor(field);
        break;
    case QEvent::MouseButtonPress: {
        const auto *mouse = static_cast<const QMouseEvent *>(event);
        const bool touchTriggered = mouse->source() != Qt::MouseEventNotSynthesized ||
            TouchInputController::isTouchMode();
        if (field && !field->isReadOnly() &&
            (field->property("touchKeyboardAutomatic").toBool() || touchTriggered)) {
            openFor(field);
        }
        break;
    }
    case QEvent::FocusIn:
        m_target = field;
        if (isVisible() && field) emit editing(field);
        break;
    case QEvent::FocusOut:
        QTimer::singleShot(0, this, [this] {
            auto *focused = QApplication::focusWidget();
            if (focused != m_target && (!focused || !isAncestorOf(focused))) hide();
        });
        break;
    case QEvent::KeyPress: {
        const auto key = static_cast<QKeyEvent *>(event)->key();
        if (isVisible() && (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Escape)) {
            hide();
            if (key == Qt::Key_Escape) return true;
        }
        break;
    }
    default:
        break;
    }
    return QWidget::eventFilter(watched, event);
}
}
