#include "ui/MainWindow.h"
#ifdef PITUNES_LOCAL_BACKEND
#include "backend/Backend.h"
#endif
#include <QApplication>
#include <QCommandLineParser>
#include <QFileInfo>
#include <QTimer>
#include <QScreen>
#include <QSaveFile>
#include <QJsonDocument>
#ifdef Q_OS_WIN
#include <windows.h>
#include <QToolButton>
#include <QMenu>
#include <QListView>
#include "ui/TrackDrawer.h"
#endif

int main(int argc, char **argv) {
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
#ifdef Q_OS_WIN
    QApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
#endif
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("PiTunes"); QCoreApplication::setApplicationName("PiTunes Native");
    QCoreApplication::setApplicationVersion("0.1.0");
    QCommandLineParser parser; parser.setApplicationDescription("PiTunes native Qt Widgets music appliance");
    parser.addHelpOption(); parser.addVersionOption();
    parser.addOption({"api", "API server (loopback by default)", "url", "http://127.0.0.1:8080"});
    parser.addOption({"demo", "Explicit offline UI demonstration; no audio"});
    parser.addOption({"fullscreen", "Run the player fullscreen"});
#ifdef PITUNES_LOCAL_BACKEND
    parser.addOption({"music-folder", "Use a local, USB or network music folder", "folder"});
#endif
    parser.addOption({"reduced-motion", "Disable cover transitions"});
    parser.addOption({"software", "Force CPU software rendering"});
#ifdef Q_OS_WIN
    parser.addOption({"interaction-check", "Development demo-only native mouse input smoke test"});
#endif
    parser.addOption({"render-report", "Run a development Cover Flow animation, write renderer diagnostics and exit", "path"});
    parser.addOption({"screenshot", "Write a development screenshot and exit", "path"});
    parser.addOption({"screenshot-delay", "Milliseconds before the development screenshot", "ms", "2000"});
    parser.addOption({"window-size", "Development window dimensions, for example 800x480", "WxH"});
    parser.process(app);
    if (parser.isSet("software")) qputenv("PITUNES_SOFTWARE_RENDER", "1");
    const QUrl api(parser.value("api"));
    if (!api.isValid() || !QStringList({"http", "https"}).contains(api.scheme()) || api.host().isEmpty() || !api.userInfo().isEmpty())
        parser.showHelp(2);
    app.setStyle("Fusion");

    app.setStyleSheet("QWidget{background:#000;color:#ddd;font-size:14px;}"
        "QPushButton{border:1px solid #444;border-radius:5px;padding:6px 10px;}"
        "QPushButton:hover,QPushButton:focus{border-color:#ddd;}QPushButton:checked{color:white;border-color:white;}"
        "QPushButton:disabled{color:#666;}QLineEdit,QComboBox{background:#18181b;border:1px solid #555;padding:7px;}"
        "QCheckBox{spacing:8px;color:#f2f4fb;background:transparent;}"
        "QCheckBox::indicator{width:16px;height:16px;border:1.5px solid #9aa6bf;border-radius:3px;background:#1c2230;}"
        "QCheckBox::indicator:hover{border-color:#ffffff;}"
        "QCheckBox::indicator:checked{background:#e8edf8;border-color:#ffffff;}"
        "QListView{background:#101012;border:0;}QListView::item:selected{background:#34343a;}"
        "QScrollBar:vertical{background:transparent;width:8px;margin:0;border:0;}"
        "QScrollBar:horizontal{background:transparent;height:8px;margin:0;border:0;}"
        "QScrollBar::handle{background:#626878;border-radius:3px;}"
        "QScrollBar::handle:vertical{min-height:24px;}QScrollBar::handle:horizontal{min-width:24px;}"
        "QScrollBar::handle:hover{background:#8790a2;}"
        "QScrollBar::add-page,QScrollBar::sub-page{background:transparent;}"
        "QScrollBar::add-line,QScrollBar::sub-line{width:0;height:0;border:0;}"
        "QAbstractScrollArea::corner{background:transparent;}"
        "QTabBar::tab{padding:10px;}QTabBar::tab:selected{border-bottom:2px solid white;}"
        "QSlider::groove:horizontal{height:3px;background:#555;}QSlider::handle:horizontal{background:white;width:12px;margin:-5px 0;border-radius:6px;}");
    PiTunes::ApiClient::LocalDispatch transport;
#ifdef PITUNES_LOCAL_BACKEND
    std::unique_ptr<PiTunes::Backend> backend;
    if (!parser.isSet("api") && !parser.isSet("demo")) {
        backend = std::make_unique<PiTunes::Backend>(parser.value("music-folder"));
        transport = backend->transport();
    }
#endif
    PiTunes::MainWindow window(api, parser.isSet("demo"), parser.isSet("reduced-motion"), std::move(transport));
#ifdef PITUNES_LOCAL_BACKEND
    if (backend) QObject::connect(backend.get(), &PiTunes::Backend::libraryChanged,
                                  &window, &PiTunes::MainWindow::reloadStandaloneLibrary);
#endif
    if (parser.isSet("window-size")) {
        const auto parts = parser.value("window-size").split('x');
        if (parts.size() == 2) window.resize(qBound(320, parts[0].toInt(), 3840), qBound(320, parts[1].toInt(), 2160));
    } else if (const auto *screen = QGuiApplication::primaryScreen()) {
        window.resize(window.size().boundedTo(screen->availableGeometry().size() - QSize(24, 48)));
    }
    if (parser.isSet("fullscreen")) window.showFullScreen(); else window.show();
    if (parser.isSet("screenshot")) {
        const auto path = QFileInfo(parser.value("screenshot")).absoluteFilePath();
        QTimer::singleShot(qBound(0, parser.value("screenshot-delay").toInt(), 30000), &window, [&window, path, &app] {
            const bool saved = window.grab().save(path); app.exit(saved ? 0 : 1);
        });
    }
    if (parser.isSet("render-report")) {
        auto *flow = window.findChild<PiTunes::CoverFlowWidget *>();
        const auto path = QFileInfo(parser.value("render-report")).absoluteFilePath();
        QTimer::singleShot(500, &window, [flow] { if (flow) flow->select(3); });
        QTimer::singleShot(1600, &window, [flow, path, &app, &window] {
            QSaveFile file(path);
            const bool opened = file.open(QIODevice::WriteOnly);
            const auto report = flow ? QJsonDocument(flow->renderingCapabilities()).toJson() : QByteArray("Missing Cover Flow");
            const bool written = opened && file.write(report) == report.size() && file.commit();
#ifdef Q_OS_WIN
            if (QGuiApplication::platformName() == "windows") {
                const auto at = window.mapToGlobal(QPoint());
                window.screen()->grabWindow(0, at.x(), at.y(), window.width(), window.height()).save(path + ".png");
            }
#endif
            app.exit(written && flow && flow->paintCount() > 1 ? 0 : 1);
        });
    }
#ifdef Q_OS_WIN
    if (parser.isSet("interaction-check")) {
        if (!parser.isSet("demo")) return 2;
        struct Results { bool menu = false, drawer = false, song = false; };
        auto result = std::make_shared<Results>();
        const auto click = [](QWidget *widget, QPoint point) {
            if (!widget) return;
            const auto global = widget->mapToGlobal(point);
            SetCursorPos(global.x(), global.y());
            INPUT inputs[2]{};
            inputs[0].type = inputs[1].type = INPUT_MOUSE;
            inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
            inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
            SendInput(2, inputs, sizeof(INPUT));
        };
        const auto clickButton = [&window, click](const QString &name) {
            for (auto *button : window.findChildren<QToolButton *>())
                if (button->accessibleName() == name) { click(button, button->rect().center()); return; }
        };
        QTimer::singleShot(500, &window, [clickButton] { clickButton("Songs"); });
        QTimer::singleShot(1000, &window, [result, clickButton] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            result->menu = menu != nullptr;
            if (menu) menu->close();
            clickButton("Open songs drawer");
        });
        QTimer::singleShot(1500, &window, [&window, result, click] {
            auto *drawer = window.findChild<PiTunes::TrackDrawer *>();
            result->drawer = drawer && drawer->isVisible();
            if (!result->drawer) return;
            QObject::connect(drawer, &PiTunes::TrackDrawer::playRequested, &window,
                [result](int) { result->song = true; });
            auto *list = drawer->findChild<QListView *>();
            if (list && list->model()->rowCount())
                click(list->viewport(), list->visualRect(list->model()->index(0, 0)).center());
        });
        QTimer::singleShot(2300, &window, [result, &app] {
            QSaveFile report("interaction-report.txt");
            if (report.open(QIODevice::WriteOnly)) {
                report.write(QString("native_menu=%1\nnative_drawer=%2\nnative_song=%3\n")
                    .arg(result->menu).arg(result->drawer).arg(result->song).toUtf8());
                report.commit();
            }
            app.exit(result->menu && result->drawer && result->song ? 0 : 1);
        });
    }
#endif
    return app.exec();
}
