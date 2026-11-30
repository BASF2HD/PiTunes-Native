#include "HardwareCapabilities.h"
#include <QSysInfo>
#include <QThread>
#include <QGuiApplication>
#include <QScreen>
#ifdef Q_OS_WIN
#include <windows.h>
#include <cpuid.h>
#endif

namespace PiTunes {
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
