#include "HardwareCapabilities.h"
#include <QSysInfo>
#include <QThread>
#include <QGuiApplication>
#include <QScreen>
#include <QFile>
#ifdef Q_OS_WIN
#include <windows.h>
#include <cpuid.h>
#endif

namespace PiTunes {
bool isSoftwareGraphicsRenderer(const QString &renderer) {
    const auto name = renderer.toLower();
    return name.isEmpty() || name.contains("llvmpipe") || name.contains("softpipe") ||
        name.contains("swrast") || name.contains("gdi generic") || name.contains("software rasterizer");
}

QJsonObject systemCapabilities() {
    QJsonObject result{{"os", QSysInfo::prettyProductName()},
        {"cpuArchitecture", QSysInfo::currentCpuArchitecture()},
        {"logicalProcessors", QThread::idealThreadCount()}};
#ifdef Q_OS_WIN
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) {
        result["physicalMemoryBytes"] = double(memory.ullTotalPhys);
        result["availableMemoryBytes"] = double(memory.ullAvailPhys);
    }
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (__get_cpuid(1, &a, &b, &c, &d)) {
        result["sse2"] = bool(d & bit_SSE2);
        result["sse41"] = bool(c & bit_SSE4_1);
        // This reports the CPU feature, not OS support for AVX register state.
        result["avxCpuFeature"] = bool(c & bit_AVX);
    }
    if (__get_cpuid_max(0x80000000, nullptr) >= 0x80000004) {
        unsigned name[13]{};
        for (unsigned i = 0; i < 3; ++i)
            __cpuid(0x80000002 + i, name[i * 4], name[i * 4 + 1], name[i * 4 + 2], name[i * 4 + 3]);
        result["cpuModel"] = QString::fromLatin1(reinterpret_cast<const char *>(name)).trimmed();
    }
#elif defined(Q_OS_LINUX)
    QFile memory("/proc/meminfo");
    if (memory.open(QIODevice::ReadOnly)) {
        for (int i = 0; i < 200; ++i) {
            const auto line = memory.readLine();
            if (line.isEmpty()) break;
            const auto fields = line.simplified().split(' ');
            if (fields.size() < 2) continue;
            if (fields[0] == "MemTotal:") result["physicalMemoryBytes"] = fields[1].toDouble() * 1024;
            if (fields[0] == "MemAvailable:") result["availableMemoryBytes"] = fields[1].toDouble() * 1024;
        }
    }
    QFile cpu("/proc/cpuinfo");
    if (cpu.open(QIODevice::ReadOnly)) {
        for (int i = 0; i < 100; ++i) {
            const auto line = cpu.readLine();
            if (line.isEmpty()) break;
            if (line.startsWith("model name") || line.startsWith("Model\t")) {
                result["cpuModel"] = QString::fromUtf8(line.mid(line.indexOf(':') + 1)).trimmed();
                break;
            }
        }
    }
#endif
    if (const auto *screen = QGuiApplication::primaryScreen()) {
        result["displayLogicalWidth"] = screen->size().width();
        result["displayLogicalHeight"] = screen->size().height();
        result["displayDevicePixelRatio"] = screen->devicePixelRatio();
        result["refreshHz"] = screen->refreshRate();
    }
    return result;
}
}
