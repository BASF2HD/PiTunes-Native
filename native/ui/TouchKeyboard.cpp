#include "TouchKeyboard.h"
#include <QEvent>
#include <QApplication>
#include <QKeyEvent>
#include <QTimer>
#include <QHBoxLayout>
#include <QPushButton>
#include <QVBoxLayout>
namespace PiTunes {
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
    case QEvent::MouseButtonPress:
        if (field && !field->isReadOnly() && field->property("touchKeyboardAutomatic").toBool())
            openFor(field);
        break;
    case QEvent::FocusIn:
        m_target = field;
        if (isVisible() && field) emit editing(field);
        break;
    case QEvent::FocusOut:
        QTimer::singleShot(0, this, [this] {
            if (QApplication::focusWidget() != m_target) hide();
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
