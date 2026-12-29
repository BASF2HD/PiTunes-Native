#include "HardwareCapabilities.h"
#include <QSysInfo>
#include <QThread>
#include <QGuiApplication>
#include <QScreen>
#include <QFile>
#ifdef Q_OS_WIN
#include <windows.h>
#include <cpuid.h>
#elif defined(Q_OS_MACOS)
#include <sys/sysctl.h>
#endif

namespace PiTunes {
bool isSoftwareGraphicsRenderer(const QString &renderer) {
    const auto name = renderer.toLower();
    return name.isEmpty() || name.contains("llvmpipe") || name.contains("softpipe") ||
        name.contains("swrast") || name.contains("swiftshader") || name.contains("lavapipe") ||
        name.contains("gdi generic") || name.contains("software rasterizer") ||
        name.contains("microsoft basic render");
}

bool isLegacyFixedFunctionGlRenderer(const QString &renderer) {
    // Intel Gen3 (915/945/GMA 950/GMA 3150/Pineview/G33) has no hardware vertex
    // shaders in Mesa i915g and can hang Xorg/DRI2 under QOpenGLWidget + FBOs.
    const auto name = renderer.toLower();
    return name.contains("i915") || name.contains("915g") || name.contains("945g") ||
        name.contains("gma 900") || name.contains("gma 950") || name.contains("gma 3150") ||
        name.contains("pineview") || name.contains("g33");
}

int recommendedArtworkTierPx(const QJsonObject &capabilities, bool hardwareGpu) {
    const double physBytes = capabilities.value("physicalMemoryBytes").toDouble();
    const int cpus = capabilities.value("logicalProcessors").toInt();
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    // 4 GB Raspberry Pi 4 reports ~3792 MiB usable RAM after VideoCore/CMA reservation.
    if (hardwareGpu && physBytes >= 3.5 * kGiB && cpus >= 4) return 600;
    if (physBytes >= 2.0 * kGiB && cpus >= 2) return 420;
    return 320;
}

int recommendedMicroThumbnailPx(const QJsonObject &capabilities, bool hardwareGpu) {
    return recommendedArtworkTierPx(capabilities, hardwareGpu) >= 600 ? 256 : 64;
}

int recommendedArtworkBudgetMiB(const QJsonObject &capabilities) {
    const double availBytes = capabilities.value("availableMemoryBytes").toDouble();
    const double physBytes = capabilities.value("physicalMemoryBytes").toDouble();
    const int tierPx = recommendedArtworkTierPx(capabilities, true);
    if (tierPx >= 600) {
        const double basis = availBytes > 0 ? availBytes : physBytes;
        return qBound(48, int(basis / (32.0 * 1024.0 * 1024.0)), 96);
    }
    if (availBytes > 0) {
        return qBound(12, int(availBytes / (16.0 * 1024.0 * 1024.0)), 32);
    }
    return 12;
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
#elif defined(Q_OS_MACOS)
    uint64_t memory = 0;
    size_t size = sizeof(memory);
    if (sysctlbyname("hw.memsize", &memory, &size, nullptr, 0) == 0)
        result["physicalMemoryBytes"] = double(memory);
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
