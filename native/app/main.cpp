#include "ui/MainWindow.h"
#include "ui/TouchKeyboard.h"
#ifdef PITUNES_LOCAL_BACKEND
#include "backend/Backend.h"
#endif
#include <QApplication>
#include <QCommandLineParser>
#include <QFileInfo>
#include <QFont>
#include <QSettings>
#include <QTimer>
#include <QScreen>
#include <QSaveFile>
#include <QJsonDocument>
#include <QPointer>
#include <QThreadPool>
#ifdef Q_OS_MACOS
#include <objc/message.h>
#include <objc/objc.h>
#include <objc/runtime.h>
#include <unistd.h>
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#include <QToolButton>
#include <QMenu>
#include <QListView>
#include "ui/TrackDrawer.h"
#endif

#ifdef Q_OS_MACOS
namespace {
QPointer<QMainWindow> g_macMainWindow;
using MacReopenFn = BOOL (*)(id, SEL, id, BOOL);
using MacTerminateFn = unsigned long (*)(id, SEL, id);
MacReopenFn g_origMacReopen = nullptr;
MacTerminateFn g_origMacTerminate = nullptr;

BOOL macDockReopenHandler(id self, SEL cmd, id sender, BOOL hasVisibleWindows) {
    if (g_macMainWindow && !qApp->property("pitunesMacTerminating").toBool() &&
        (!hasVisibleWindows || !g_macMainWindow->isVisible() || g_macMainWindow->isMinimized())) {
        if (g_macMainWindow->isMinimized()) g_macMainWindow->showNormal();
        else g_macMainWindow->show();
        g_macMainWindow->raise();
        g_macMainWindow->activateWindow();
    }
    if (g_origMacReopen) return g_origMacReopen(self, cmd, sender, hasVisibleWindows);
    return YES;
}

unsigned long macTerminateHandler(id self, SEL cmd, id sender) {
    if (qApp) qApp->setProperty("pitunesMacTerminating", true);
    if (g_origMacTerminate) return g_origMacTerminate(self, cmd, sender);
    return 1UL; // NSTerminateNow
}

void installMacLifecycleHandlers(QMainWindow *window) {
    g_macMainWindow = window;
    Class nsAppClass = objc_getClass("NSApplication");
    if (!nsAppClass) return;
    const auto sendId = reinterpret_cast<id (*)(id, SEL)>(objc_msgSend);
    id nsApp = sendId(reinterpret_cast<id>(nsAppClass), sel_registerName("sharedApplication"));
    if (!nsApp) return;
    id delegate = sendId(nsApp, sel_registerName("delegate"));
    if (!delegate) return;
    Class delClass = object_getClass(delegate);
    if (!delClass) return;

    SEL reopenSel = sel_registerName("applicationShouldHandleReopen:hasVisibleWindows:");
    if (Method existing = class_getInstanceMethod(delClass, reopenSel)) {
        IMP prev = method_setImplementation(existing, reinterpret_cast<IMP>(macDockReopenHandler));
        if (prev != reinterpret_cast<IMP>(macDockReopenHandler))
            g_origMacReopen = reinterpret_cast<MacReopenFn>(prev);
    } else {
        class_addMethod(delClass, reopenSel, reinterpret_cast<IMP>(macDockReopenHandler), "B@:@B");
    }

    SEL termSel = sel_registerName("applicationShouldTerminate:");
    if (Method existing = class_getInstanceMethod(delClass, termSel)) {
        IMP prev = method_setImplementation(existing, reinterpret_cast<IMP>(macTerminateHandler));
        if (prev != reinterpret_cast<IMP>(macTerminateHandler))
            g_origMacTerminate = reinterpret_cast<MacTerminateFn>(prev);
    } else {
        class_addMethod(delClass, termSel, reinterpret_cast<IMP>(macTerminateHandler), "Q@:@");
    }
}
} // namespace
#endif

int main(int argc, char **argv) {
#ifdef Q_OS_WIN
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
#endif
#endif
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif
#ifdef Q_OS_WIN
    QApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
#endif
    QCoreApplication::setAttribute(Qt::AA_DontShowIconsInMenus, false);
    QApplication app(argc, argv);
    QCoreApplication::setAttribute(Qt::AA_DontShowIconsInMenus, false);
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
    const bool startHiddenCursor =
#ifdef Q_OS_LINUX
        parser.isSet("fullscreen") && !parser.isSet("screenshot") && !parser.isSet("render-report");
#else
        false;
#endif
    PiTunes::TouchInputController::install(&app, startHiddenCursor);
    const QUrl api(parser.value("api"));
    if (!api.isValid() || !QStringList({"http", "https"}).contains(api.scheme()) || api.host().isEmpty() || !api.userInfo().isEmpty())
        parser.showHelp(2);
    app.setStyle("Fusion");
#ifdef Q_OS_WIN
    QFont uiFont("Segoe UI");
    uiFont.setPixelSize(12);
    // PreferNoHinting selects DirectWrite on Qt 5 (avoiding legacy GDI hinting)
    // and keeps smooth fractional typography on Qt 6 DirectWrite.
    uiFont.setHintingPreference(QFont::PreferNoHinting);
    uiFont.setStyleStrategy(QFont::PreferAntialias);
    app.setFont(uiFont);
#endif

    app.setStyleSheet("QWidget{background:#000;color:#ddd;font-size:12px;}"
        "QPushButton{border:1px solid #444;border-radius:5px;padding:5px 9px;}"
        "QPushButton:hover,QPushButton:focus{border-color:#ddd;}QPushButton:checked{color:white;border-color:white;}"
        "QPushButton:disabled{color:#666;}QLineEdit,QComboBox{background:#18181b;border:1px solid #555;padding:5px;}"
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
    int rc = 0;
    {
    PiTunes::ApiClient::LocalDispatch transport;
#ifdef PITUNES_LOCAL_BACKEND
    std::unique_ptr<PiTunes::Backend> backend;
    if (!parser.isSet("api") && !parser.isSet("demo")) {
        backend = std::make_unique<PiTunes::Backend>(parser.value("music-folder"));
        transport = backend->transport();
    }
#endif
    PiTunes::MainWindow window(api, parser.isSet("demo"), parser.isSet("reduced-motion"),
                               std::move(transport), parser.isSet("fullscreen"));
#ifdef PITUNES_LOCAL_BACKEND
    if (backend) {
        QObject::connect(backend.get(), &PiTunes::Backend::libraryChanged,
                         &window, &PiTunes::MainWindow::reloadStandaloneLibrary);
        QObject::connect(backend.get(), &PiTunes::Backend::radioUpdated,
                         &window, &PiTunes::MainWindow::reloadRadioIfVisible);
    }
#endif
    bool restoredMaximized = false;
    if (parser.isSet("window-size")) {
        const auto parts = parser.value("window-size").split('x');
        if (parts.size() == 2) window.resize(qBound(320, parts[0].toInt(), 3840), qBound(320, parts[1].toInt(), 2160));
    } else {
        bool geometryRestored = false;
#ifdef Q_OS_WIN
        if (!parser.isSet("demo") && !parser.isSet("fullscreen")) {
            QSettings preferences;
            const auto saved = preferences.value("windows/windowGeometry").toByteArray();
            if (!saved.isEmpty() && window.restoreGeometry(saved)) {
                geometryRestored = true;
                restoredMaximized = preferences.value("windows/windowMaximized", false).toBool();
            }
        }
#endif
        if (!geometryRestored) {
            if (const auto *screen = QGuiApplication::primaryScreen()) {
                window.resize(window.size().boundedTo(screen->availableGeometry().size() - QSize(24, 48)));
            }
        }
    }
    if (parser.isSet("fullscreen")) window.showFullScreen();
    else if (restoredMaximized) window.showMaximized();
    else window.show();
#ifdef Q_OS_MACOS
    if (!parser.isSet("screenshot") && !parser.isSet("render-report") &&
        QGuiApplication::platformName() == "cocoa") {
        app.setQuitOnLastWindowClosed(false);
        installMacLifecycleHandlers(&window);
    }
#endif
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
        struct Results {
            bool menu = false, drawer = false, song = false;
            bool play = false, next = false, album = false;
            quint64 paintsBeforeTransport = 0;
        };
        auto result = std::make_shared<Results>();
        auto *flow = window.findChild<PiTunes::CoverFlowWidget *>();
        const bool expectDirect3d = QGuiApplication::platformName() == "windows" &&
            !qEnvironmentVariableIsSet("PITUNES_SOFTWARE_RENDER");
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
        const auto findButton = [&window](const QString &name) -> QToolButton * {
            for (auto *button : window.findChildren<QToolButton *>())
                if (button->accessibleName() == name) return button;
            return nullptr;
        };
        const auto clickButton = [findButton, click](const QString &name) {
            if (auto *button = findButton(name)) click(button, button->rect().center());
        };
        const auto watchButton = [&window, findButton, result](const QString &name, bool Results::*clicked) {
            if (auto *button = findButton(name)) {
                QObject::connect(button, &QToolButton::clicked, &window,
                    [result, clicked] { (*result).*clicked = true; });
            }
        };
        watchButton("Play or pause", &Results::play);
        watchButton("Next song", &Results::next);
        watchButton("Next album", &Results::album);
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
        QTimer::singleShot(2150, &window, [&window, result, flow, clickButton] {
            auto *drawer = window.findChild<PiTunes::TrackDrawer *>();
            if (drawer && drawer->isVisible()) clickButton("Open songs drawer");
            if (flow) result->paintsBeforeTransport = flow->paintCount();
        });
        QTimer::singleShot(2450, &window, [clickButton] { clickButton("Play or pause"); });
        QTimer::singleShot(2700, &window, [clickButton] { clickButton("Next song"); });
        QTimer::singleShot(2950, &window, [clickButton] { clickButton("Next album"); });
        QTimer::singleShot(3700, &window, [result, flow, expectDirect3d, &app] {
            bool opaqueViewport = false;
            if (flow) {
                const auto children = flow->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly);
                for (auto *widget : children) {
                    if (!widget->isVisible() || !widget->testAttribute(Qt::WA_PaintOnScreen)) continue;
                    const auto hwnd = reinterpret_cast<HWND>(widget->internalWinId());
                    opaqueViewport = hwnd && !(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TRANSPARENT);
                    break;
                }
            }
            const bool direct3d = flow && flow->renderingCapabilities().value("initialised").toBool();
            const bool repainted = flow && flow->paintCount() > result->paintsBeforeTransport;
            QSaveFile report("interaction-report.txt");
            if (report.open(QIODevice::WriteOnly)) {
                report.write(QString("native_menu=%1\nnative_drawer=%2\nnative_song=%3\n"
                                     "native_play=%4\nnative_next=%5\nnative_album=%6\n"
                                     "direct3d=%7\nopaque_viewport=%8\ntransport_repaint=%9\n")
                    .arg(result->menu).arg(result->drawer).arg(result->song)
                    .arg(result->play).arg(result->next).arg(result->album)
                    .arg(direct3d).arg(opaqueViewport).arg(repainted).toUtf8());
                report.commit();
            }
            app.exit(result->menu && result->drawer && result->song && result->play &&
                result->next && result->album && repainted &&
                (!expectDirect3d || (direct3d && opaqueViewport)) ? 0 : 1);
        });
    }
#endif
    rc = app.exec();
    }
#ifdef Q_OS_MACOS
    if (QThreadPool::globalInstance()->activeThreadCount() > 0) _exit(rc);
#endif
    return rc;
}
