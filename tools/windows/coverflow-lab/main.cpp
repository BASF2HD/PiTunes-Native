#include "rendering/D3dShelf.h"
#include "coverflow/CoverFlowGeometry.h"
#include <QApplication>
#include <QBackingStore>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QMessageBox>
#include <QPainter>
#include <QSaveFile>
#include <QScreen>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>
#include <QWindow>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <windows.h>
#include <psapi.h>

namespace {
constexpr int albumCount = 21;
constexpr int firstAlbum = 5;
constexpr int lastAlbum = 15;

struct Usage {
    qint64 cpu100ns = 0;
    quint64 workingSet = 0, usedRam = 0;
};

Usage usage() {
    Usage value;
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
        const auto ticks = [](FILETIME t) { return (quint64(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
        value.cpu100ns = ticks(kernel) + ticks(user);
    }
    PROCESS_MEMORY_COUNTERS memory{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) value.workingSet = memory.WorkingSetSize;
    MEMORYSTATUSEX ram{};
    ram.dwLength = sizeof(ram);
    if (GlobalMemoryStatusEx(&ram)) value.usedRam = ram.ullTotalPhys - ram.ullAvailPhys;
    return value;
}

void projected(QPainter &painter, const QImage &image, const QPolygonF &quad) {
    const QPolygonF source{QVector<QPointF>{{0, 0}, {qreal(image.width()), 0},
        {qreal(image.width()), qreal(image.height())}, {0, qreal(image.height())}}};
    QTransform transform;
    if (!QTransform::quadToQuad(source, quad, transform)) return;
    painter.save();
    painter.setWorldTransform(transform, true);
    painter.drawImage(QPoint(), image);
    painter.restore();
}

QString csvString(QString text) {
    return '"' + text.replace('"', "\"\"") + '"';
}

class Lab final : public QWindow {
public:
    Lab(QString renderer, QString output, bool smoke)
        : m_requested(std::move(renderer)), m_output(std::move(output)), m_smoke(smoke), m_store(this) {
        setSurfaceType(QSurface::RasterSurface);
        const auto desktop = screen()->availableGeometry().size();
        resize(qMin(1024, desktop.width()), qMin(500, desktop.height() - 60));
        m_timer.setSingleShot(true);
        m_timer.setTimerType(Qt::PreciseTimer);
        connect(&m_timer, &QTimer::timeout, this, [this] { render(); });
        m_clock.start();
        QFont title;
        title.setPixelSize(50);
        title.setBold(true);
        for (int i = 0; i < albumCount; ++i) {
            QImage image(512, 512, QImage::Format_RGB32);
            const auto hue = i * 47 % 360;
            QLinearGradient background(0, 0, 512, 512);
            background.setColorAt(0, QColor::fromHsv(hue, 180, 229));
            background.setColorAt(1, QColor::fromHsv((hue + 90) % 360, 220, 110));
            QPainter paper(&image);
            paper.fillRect(image.rect(), background);
            paper.setRenderHint(QPainter::Antialiasing);
            for (int ring = 7; ring >= 1; --ring) {
                const int radius = ring * 27;
                paper.setPen(QPen(QColor::fromHsv((hue + ring * 11) % 360, 120, 255, 170), 3));
                paper.drawEllipse(QPoint(256 + (i % 3 - 1) * 55, 232), radius, radius);
            }
            paper.setPen(Qt::white);
            paper.setFont(title);
            paper.drawText(QRect(0, 375, 512, 100), Qt::AlignCenter, QString("PiTunes %1").arg(i + 1, 2, 10, QLatin1Char('0')));
            paper.end();
            m_art.push_back(image);
        }
    }
protected:
    void exposeEvent(QExposeEvent *) override {
        if (isExposed() && !m_timer.isActive()) render();
        if (!isExposed()) m_timer.stop();
    }
    void resizeEvent(QResizeEvent *) override {
        m_needsDevice = true;
        if (isExposed()) m_timer.start(0);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Escape) close();
        if (event->key() == Qt::Key_F11 && !m_recording)
            visibility() == FullScreen ? showNormal() : showFullScreen();
        if (m_recording) return;
        if (event->key() == Qt::Key_F9) startBenchmark();
        if (event->key() == Qt::Key_Left) select(m_target - 1);
        if (event->key() == Qt::Key_Right) select(m_target + 1);
    }
    void wheelEvent(QWheelEvent *event) override {
        if (m_recording) return;
        const auto delta = event->angleDelta();
        m_wheel += std::abs(delta.x()) > std::abs(delta.y()) ? delta.x() : delta.y();
        if (std::abs(m_wheel) >= 120) {
            select(m_target - m_wheel / 120);
            m_wheel %= 120;
        }
    }
private:
    void select(int next) {
        next = qBound(0, next, albumCount - 1);
        if (next == m_target) return;
        const double time = elapsed();
        for (int i = 0; i < albumCount; ++i) m_from[i] = pose(i, time);
        m_start = position(time);
        m_target = next;
        m_motion = m_clock.nsecsElapsed();
        if (!m_timer.isActive()) m_timer.start(0);
    }

    double elapsed() const {
        return m_motion < 0 ? PiTunes::coverMoveDuration : (m_clock.nsecsElapsed() - m_motion) / 1.e9;
    }
    double position(double time) const {
        return m_start + (m_target - m_start) * PiTunes::coverMoveProgress(time);
    }
    PiTunes::CoverPose pose(int album, double time) const {
        const auto target = PiTunes::coverPose(album - m_target);
        return time >= PiTunes::coverMoveDuration ? target : PiTunes::animateCover(m_from[album], target, time);
    }

    void prepareDevice(QSize pixels) {
        m_needsDevice = false;
        m_pixels = pixels;
        m_accelerated = m_requested != "painter" && m_d3d.open(winId(), pixels, m_requested != "d3d9");
        setTitle(QString("PiTunes Cover Flow Lab | %1 | Arrows / wheel · F9 benchmark · F11 fullscreen")
            .arg(m_accelerated ? m_d3d.backend : "QPainter"));
    }

    QVector<D3dShelf::Card> scene(QSize pixels, double time) const {
        const double edge = qMin(pixels.width() * .46, pixels.height() * .65);
        const QPointF origin(pixels.width() * .5, pixels.height() * .012);
        const QRectF viewport{QPointF(), QSizeF(pixels)};
        QVector<D3dShelf::Card> cards;
        cards.reserve(albumCount);
        for (int i = 0; i < albumCount; ++i) {
            auto quads = PiTunes::projectCover(pose(i, time), edge, origin);
            if (quads.face.boundingRect().intersects(viewport) || quads.reflection.boundingRect().intersects(viewport))
                cards.push_back({i, std::move(quads.face), std::move(quads.reflection)});
        }
        const double centre = position(time);
        std::sort(cards.begin(), cards.end(), [centre](const auto &a, const auto &b) {
            const double left = std::abs(a.art - centre), right = std::abs(b.art - centre);
            return left != right ? left > right : a.art < b.art;
        });
        return cards;
    }

    void paint(const QVector<D3dShelf::Card> &cards) {
        if (m_reflections.isEmpty()) {
            for (const auto &image : m_art) {
                QImage reflection = image.copy(0, 256, 512, 256).mirrored(false, true);
                QPainter fadePainter(&reflection);
                QLinearGradient fade(0, 0, 0, 256);
                fade.setColorAt(0, QColor(0, 0, 0, 160));
                fade.setColorAt(.40, QColor(0, 0, 0, 177));
                fade.setColorAt(.66, QColor(0, 0, 0, 194));
                fade.setColorAt(1, Qt::black);
                fadePainter.fillRect(reflection.rect(), fade);
                fadePainter.end();
                m_reflections.push_back(reflection);
            }
        }
        m_store.resize(size());
        const QRect dirty(QPoint(), size());
        m_store.beginPaint(dirty);
        QPainter painter(m_store.paintDevice());
        painter.fillRect(dirty, Qt::black);
        painter.scale(1. / devicePixelRatio(), 1. / devicePixelRatio());
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        for (const auto &card : cards) projected(painter, m_reflections.at(card.art), card.reflection);
        for (const auto &card : cards) projected(painter, m_art.at(card.art), card.face);
        painter.end();
        m_store.endPaint();
        m_store.flush(dirty);
    }

    void render() {
        if (!isExposed() || size().isEmpty()) return;
        const auto start = m_clock.nsecsElapsed();
        const auto pixels = size() * devicePixelRatio();
        if (m_needsDevice || pixels != m_pixels) prepareDevice(pixels);
        const double time = elapsed();
        const auto cards = scene(pixels, time);
        D3dShelf::Counters counters;
        if (m_accelerated && !m_d3d.draw(cards, m_art, counters)) {
            QString previousFailure = m_d3d.failure;
            m_accelerated = m_d3d.backend.contains("9Ex") && m_d3d.open(winId(), pixels, false)
                && m_d3d.draw(cards, m_art, counters);
            if (!m_d3d.failure.isEmpty() && m_d3d.failure != previousFailure) previousFailure += "; " + m_d3d.failure;
            if (!m_accelerated) m_d3d.close();
            m_d3d.failure = previousFailure;
            setTitle(QString("PiTunes Cover Flow Lab | %1 | %2")
                .arg(m_accelerated ? m_d3d.backend : "QPainter", m_d3d.failure));
            if (m_recording && m_initialBackend != backend()) m_backendChanged = true;
        }
        if (!m_accelerated) {
            counters = {};
            paint(cards);
        }
        const auto end = m_clock.nsecsElapsed();
        ++m_paints;
        if (m_recording && m_phase == 1) {
            m_frames.push_back({start - m_phaseStart, end - start, m_lastFrame ? end - m_lastFrame : 0,
                                counters.draws, counters.textures});
            m_lastFrame = end;
        }
        if (time < PiTunes::coverMoveDuration || (m_recording && m_phase == 1)) {
            const int hz = qBound(30, qRound(screen()->refreshRate()), 60);
            const auto remaining = 1'000'000'000 / hz - (end - start);
            m_timer.start(qMax(0, int(remaining / 1'000'000)));
        } else m_motion = -1;
    }

    QString backend() const { return m_accelerated ? m_d3d.backend : QString("QPainter"); }

    struct Frame { qint64 offset, wall, interval; int draws, textures; };
    struct Phase { qint64 secondsNs; Usage first, last; int paints; };

    void startBenchmark() {
        if (!isExposed() || m_recording) return;
        m_target = firstAlbum;
        m_motion = -1;
        m_timer.stop();
        render();
        m_recording = true;
        m_initialBackend = backend();
        m_backendChanged = false;
        m_frames.clear();
        m_frames.reserve(800);
        m_lastFrame = 0;
        m_phase = 0;
        beginPhase();
        QTimer::singleShot(m_smoke ? 250 : 2000, this, [this] { endIdle(); });
    }

    void beginPhase() {
        m_before = usage();
        m_firstPaint = m_paints;
        m_phaseStart = m_clock.nsecsElapsed();
    }

    void finishPhase() {
        m_phases[m_phase] = {m_clock.nsecsElapsed() - m_phaseStart, m_before, usage(), m_paints - m_firstPaint};
    }

    void endIdle() {
        finishPhase();
        m_phase = 1;
        beginPhase();
        m_step = 0;
        advance();
        QTimer::singleShot(m_smoke ? 900 : 8000, this, [this] {
            finishPhase();
            m_phase = 2;
            m_timer.stop();
            m_motion = -1;
            render();
            beginPhase();
            QTimer::singleShot(m_smoke ? 250 : 2000, this, [this] {
                finishPhase();
                m_recording = false;
                saveBenchmark();
            });
        });
    }

    void advance() {
        if (!m_recording || m_phase != 1) return;
        const int span = lastAlbum - firstAlbum;
        const int step = ++m_step % (span * 2);
        select(firstAlbum + (step <= span ? step : span * 2 - step));
        QTimer::singleShot(200, this, [this] { advance(); });
    }

    void saveBenchmark() {
        QString path = m_output;
        if (path.isEmpty()) path = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation)
            + QString("/PiTunes-CoverFlow-%1.csv").arg(backend().replace(' ', '-'));
        QSaveFile output(path);
        bool saved = output.open(QIODevice::WriteOnly | QIODevice::Text);
        if (saved) {
            QTextStream log(&output);
            log.setCodec("UTF-8");
            log << "key,value\nbackend," << csvString(backend()) << "\nadapter," << csvString(m_d3d.adapter)
                << "\nfallback," << csvString(m_d3d.failure) << "\nbackend_changed," << m_backendChanged
                << "\nwidth," << m_pixels.width() << "\nheight," << m_pixels.height()
                << "\nrefresh_hz," << screen()->refreshRate() << "\nfixture,21 generated 512x512 covers"
                << "\ngpu_utilisation,unavailable\n";
            SYSTEM_INFO cpu{};
            GetSystemInfo(&cpu);
            log << "\nphase,seconds,process_cpu_percent,working_set_MiB,system_used_MiB,paints,fps\n";
            const char *names[] = {"idle_before", "animation", "idle_after"};
            for (int i = 0; i < 3; ++i) {
                const auto &p = m_phases[i];
                const auto seconds = p.secondsNs / 1.e9;
                const auto cpuPercent = (p.last.cpu100ns - p.first.cpu100ns) / 1.e5 / seconds / cpu.dwNumberOfProcessors;
                log << names[i] << ',' << seconds << ',' << cpuPercent << ',' << p.last.workingSet / 1048576.
                    << ',' << p.last.usedRam / 1048576. << ',' << p.paints << ',' << p.paints / seconds << '\n';
            }
            log << "\noffset_ms,render_submit_present_ms,completed_frame_interval_ms,draw_calls,texture_MiB\n";
            for (const auto &f : m_frames)
                log << f.offset / 1.e6 << ',' << f.wall / 1.e6 << ',' << f.interval / 1.e6
                    << ',' << f.draws << ',' << f.textures << '\n';
            log.flush();
            saved = log.status() == QTextStream::Ok && output.commit();
        }
        const bool smokePassed = saved && m_frames.size() > 1 && m_phases[2].paints == 0
            && (m_requested != "painter" || backend() == "QPainter");
        if (m_smoke) {
            QCoreApplication::exit(smokePassed ? 0 : 1);
            return;
        }
        QMessageBox::information(nullptr, "Cover Flow benchmark",
            saved ? QString("Saved %1\nRenderer: %2\n%3\n%4\nAnimation: %5 FPS · idle: %6 repaints")
                .arg(path, backend(), m_d3d.adapter, m_d3d.failure)
                .arg(m_phases[1].paints * 1.e9 / m_phases[1].secondsNs, 0, 'f', 1)
                .arg(m_phases[2].paints)
                : "Could not save the benchmark CSV.");
    }

    QString m_requested, m_output, m_initialBackend;
    bool m_smoke, m_accelerated = false, m_needsDevice = true, m_recording = false, m_backendChanged = false;
    QBackingStore m_store;
    D3dShelf m_d3d;
    QSize m_pixels;
    QTimer m_timer;
    QElapsedTimer m_clock;
    QVector<QImage> m_art, m_reflections;
    QVector<Frame> m_frames;
    PiTunes::CoverPose m_from[albumCount]{};
    Phase m_phases[3]{};
    Usage m_before;
    int m_target = firstAlbum, m_paints = 0, m_phase = 0, m_firstPaint = 0, m_step = 0, m_wheel = 0;
    double m_start = firstAlbum;
    qint64 m_motion = -1, m_phaseStart = 0, m_lastFrame = 0;
};
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QCommandLineParser args;
    args.addHelpOption();
    args.addOption({"renderer", "auto (9Ex → 9 → QPainter), d3d9 (skip Ex), or painter", "name", "auto"});
    args.addOption({"benchmark", "Start a benchmark and write its CSV", "path"});
    args.addOption({"smoke", "Run a short benchmark and exit with its status (CI only)"});
    args.process(app);
    const auto renderer = args.value("renderer");
    if (renderer != "auto" && renderer != "d3d9" && renderer != "painter") return 2;
    Lab window(renderer, args.value("benchmark"), args.isSet("smoke"));
    window.show();
    if (args.isSet("benchmark") || args.isSet("smoke"))
        QTimer::singleShot(600, &window, [&window] {
            QKeyEvent start(QEvent::KeyPress, Qt::Key_F9, Qt::NoModifier);
            QCoreApplication::sendEvent(&window, &start);
        });
    return app.exec();
}
