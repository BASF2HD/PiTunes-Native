#pragma once
#include <QElapsedTimer>
#include <QLineEdit>
#include <QPoint>
#include <QPointer>
#include <QWidget>

class QApplication;

namespace PiTunes {
class TouchInputController : public QObject {
    Q_OBJECT
public:
    explicit TouchInputController(QApplication *app, bool startHidden = false);
    ~TouchInputController() override;

    static TouchInputController *install(QApplication *app, bool startHidden = false);
    static bool isTouchMode();
    static bool isCursorHidden();
    static void setTouchMode(bool enabled);
    static void resetForTesting();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void hideCursor();
    void showCursor();
    void markTouchActivity();

    bool m_cursorHidden = false;
    bool m_hasMouseAnchor = false;
    QPoint m_mouseAnchor;
    QElapsedTimer m_lastTouch;
};

class TouchKeyboard : public QWidget {
    Q_OBJECT
public:
    explicit TouchKeyboard(QWidget *parent = nullptr);
    void watch(QLineEdit *field, bool automatic = true);
    void openFor(QLineEdit *field);
signals:
    void editing(QLineEdit *field);
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    QPointer<QLineEdit> m_target;
};
}
