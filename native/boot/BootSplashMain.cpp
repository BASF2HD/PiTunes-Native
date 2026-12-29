// Lightweight Mac-style framebuffer boot splash driven by real startup milestones.
// Zero external libraries, zero artificial delays, zero continuous animation loops.
#include "BootSplashLayout.h"
#include "BootSplashLogo.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifdef __linux__
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#endif

namespace {

#ifdef __linux__
std::atomic<bool> g_stop{false};

void handleSignal(int) {
    g_stop.store(true);
}
#endif

std::vector<std::uint8_t> decodeLogoAlpha() {
    using namespace PiTunes::BootSplash;
    std::vector<std::uint8_t> alpha;
    alpha.reserve(static_cast<std::size_t>(kLogoWidth) * static_cast<std::size_t>(kLogoHeight));
    for (std::size_t i = 0; i + 1 < kLogoRleBytes; i += 2) {
        const std::uint8_t count = kLogoAlphaRle[i];
        const std::uint8_t value = kLogoAlphaRle[i + 1];
        alpha.insert(alpha.end(), count, value);
    }
    alpha.resize(static_cast<std::size_t>(kLogoWidth) * static_cast<std::size_t>(kLogoHeight), 0);
    return alpha;
}

std::vector<std::uint8_t> scaleLogoAlpha(const std::vector<std::uint8_t> &src, int srcW, int srcH, int dstW, int dstH) {
    std::vector<std::uint8_t> dst(static_cast<std::size_t>(dstW) * static_cast<std::size_t>(dstH), 0);
    for (int dy = 0; dy < dstH; ++dy) {
        const double sy = (dy + 0.5) * srcH / dstH - 0.5;
        const int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, srcH - 1);
        const int y1 = std::clamp(y0 + 1, 0, srcH - 1);
        const double wy = std::clamp(sy - y0, 0.0, 1.0);
        for (int dx = 0; dx < dstW; ++dx) {
            const double sx = (dx + 0.5) * srcW / dstW - 0.5;
            const int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, srcW - 1);
            const int x1 = std::clamp(x0 + 1, 0, srcW - 1);
            const double wx = std::clamp(sx - x0, 0.0, 1.0);
            const double a00 = src[static_cast<std::size_t>(y0) * srcW + x0];
            const double a10 = src[static_cast<std::size_t>(y0) * srcW + x1];
            const double a01 = src[static_cast<std::size_t>(y1) * srcW + x0];
            const double a11 = src[static_cast<std::size_t>(y1) * srcW + x1];
            const double top = a00 * (1.0 - wx) + a10 * wx;
            const double bot = a01 * (1.0 - wx) + a11 * wx;
            const int val = static_cast<int>(std::lround(top * (1.0 - wy) + bot * wy));
            dst[static_cast<std::size_t>(dy) * dstW + dx] = static_cast<std::uint8_t>(std::clamp(val, 0, 255));
        }
    }
    return dst;
}

int writeTestPpm(const std::string &path, int width, int height, int percent) {
    using namespace PiTunes::BootSplash;
    const Layout layout = computeLayout(width, height);
    const auto baseAlpha = decodeLogoAlpha();
    const auto scaledLogo = scaleLogoAlpha(baseAlpha, kLogoWidth, kLogoHeight, layout.logoW, layout.logoH);

    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(layout.width) * layout.height * 3, 0);
    for (int y = 0; y < layout.logoH; ++y) {
        const int sy = layout.logoY + y;
        if (sy < 0 || sy >= layout.height) continue;
        for (int x = 0; x < layout.logoW; ++x) {
            const int sx = layout.logoX + x;
            if (sx < 0 || sx >= layout.width) continue;
            const std::uint8_t shade = scaledLogo[static_cast<std::size_t>(y) * layout.logoW + x];
            const std::size_t off = (static_cast<std::size_t>(sy) * layout.width + sx) * 3;
            rgb[off] = rgb[off + 1] = rgb[off + 2] = shade;
        }
    }
    for (int y = 0; y < layout.barH; ++y) {
        const int sy = layout.barY + y;
        if (sy < 0 || sy >= layout.height) continue;
        for (int x = 0; x < layout.barW; ++x) {
            const int sx = layout.barX + x;
            if (sx < 0 || sx >= layout.width) continue;
            const std::uint8_t shade = progressBarShade(x, y, layout.barW, layout.barH, percent);
            const std::size_t off = (static_cast<std::size_t>(sy) * layout.width + sx) * 3;
            rgb[off] = rgb[off + 1] = rgb[off + 2] = shade;
        }
    }
    FILE *fp = std::fopen(path.c_str(), "wb");
    if (!fp) return 1;
    std::fprintf(fp, "P6\n%d %d\n255\n", layout.width, layout.height);
    const std::size_t written = std::fwrite(rgb.data(), 1, rgb.size(), fp);
    std::fclose(fp);
    return written == rgb.size() ? 0 : 1;
}

int sendFifoCommand(const std::string &fifoPath, const std::string &payload) {
    const int fd = ::open(fifoPath.c_str(), O_WRONLY | O_NONBLOCK);
    if (fd < 0) return 0; // Splash daemon is not active; never block or fail boot.
    const std::string line = payload + "\n";
    (void)::write(fd, line.data(), line.size());
    ::close(fd);
    return 0;
}

#ifdef __linux__
struct Framebuffer {
    int fd = -1;
    std::uint8_t *mem = nullptr;
    std::size_t mapLen = 0;
    fb_var_screeninfo vinfo{};
    fb_fix_screeninfo finfo{};
    int bytesPerPixel = 4;

    bool openDevice(const std::string &path) {
        fd = ::open(path.c_str(), O_RDWR);
        if (fd < 0) return false;
        if (ioctl(fd, FBIOGET_FSCREENINFO, &finfo) != 0 ||
            ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) != 0) {
            closeDevice();
            return false;
        }
        if (vinfo.xres == 0 || vinfo.yres == 0 ||
            (vinfo.bits_per_pixel != 16 && vinfo.bits_per_pixel != 24 && vinfo.bits_per_pixel != 32)) {
            closeDevice();
            return false;
        }
        bytesPerPixel = static_cast<int>(vinfo.bits_per_pixel / 8);
        mapLen = static_cast<std::size_t>(finfo.line_length) * static_cast<std::size_t>(vinfo.yres_virtual > 0 ? vinfo.yres_virtual : vinfo.yres);
        if (finfo.smem_len > 0 && mapLen > finfo.smem_len) mapLen = finfo.smem_len;
        void *mapped = ::mmap(nullptr, mapLen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (mapped == MAP_FAILED) {
            closeDevice();
            return false;
        }
        mem = static_cast<std::uint8_t *>(mapped);
        return true;
    }

    void closeDevice() {
        if (mem) {
            ::munmap(mem, mapLen);
            mem = nullptr;
        }
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }

    ~Framebuffer() { closeDevice(); }

    std::uint32_t packGray(std::uint8_t shade) const {
        const auto scale = [](std::uint8_t v, std::uint32_t len) -> std::uint32_t {
            if (len == 0) return 0;
            if (len >= 8) return static_cast<std::uint32_t>(v) << (len - 8);
            return static_cast<std::uint32_t>(v) >> (8 - len);
        };
        std::uint32_t px = 0;
        px |= scale(shade, vinfo.red.length) << vinfo.red.offset;
        px |= scale(shade, vinfo.green.length) << vinfo.green.offset;
        px |= scale(shade, vinfo.blue.length) << vinfo.blue.offset;
        if (vinfo.transp.length > 0) {
            px |= ((1u << vinfo.transp.length) - 1u) << vinfo.transp.offset;
        }
        return px;
    }

    void putPixel(int x, int y, std::uint32_t packed) {
        if (x < 0 || y < 0 || static_cast<unsigned>(x) >= vinfo.xres || static_cast<unsigned>(y) >= vinfo.yres) return;
        const std::size_t off = static_cast<std::size_t>(y + vinfo.yoffset) * finfo.line_length +
                                static_cast<std::size_t>(x + vinfo.xoffset) * bytesPerPixel;
        if (off + bytesPerPixel > mapLen) return;
        if (bytesPerPixel == 4) {
            std::memcpy(mem + off, &packed, 4);
        } else if (bytesPerPixel == 2) {
            const auto p16 = static_cast<std::uint16_t>(packed & 0xFFFFu);
            std::memcpy(mem + off, &p16, 2);
        } else if (bytesPerPixel == 3) {
            mem[off] = static_cast<std::uint8_t>(packed & 0xFFu);
            mem[off + 1] = static_cast<std::uint8_t>((packed >> 8) & 0xFFu);
            mem[off + 2] = static_cast<std::uint8_t>((packed >> 16) & 0xFFu);
        }
    }

    void clearBlack() {
        const std::uint32_t black = packGray(0);
        if (black == 0) {
            for (unsigned y = 0; y < vinfo.yres; ++y) {
                const std::size_t off = static_cast<std::size_t>(y + vinfo.yoffset) * finfo.line_length +
                                        static_cast<std::size_t>(vinfo.xoffset) * bytesPerPixel;
                const std::size_t rowBytes = static_cast<std::size_t>(vinfo.xres) * bytesPerPixel;
                if (off + rowBytes <= mapLen) std::memset(mem + off, 0, rowBytes);
            }
            return;
        }
        for (unsigned y = 0; y < vinfo.yres; ++y) {
            for (unsigned x = 0; x < vinfo.xres; ++x) putPixel(static_cast<int>(x), static_cast<int>(y), black);
        }
    }

    void drawProgressBar(const PiTunes::BootSplash::Layout &layout, int percent) {
        using namespace PiTunes::BootSplash;
        for (int y = 0; y < layout.barH; ++y) {
            for (int x = 0; x < layout.barW; ++x) {
                const std::uint8_t shade = progressBarShade(x, y, layout.barW, layout.barH, percent);
                putPixel(layout.barX + x, layout.barY + y, packGray(shade));
            }
        }
    }
};

int runDaemon(const std::string &fbPath, const std::string &fifoPath, int initialPct, int timeoutSec) {
    using namespace PiTunes::BootSplash;
    std::signal(SIGTERM, handleSignal);
    std::signal(SIGINT, handleSignal);
    std::signal(SIGPIPE, SIG_IGN);

    // Wait briefly for /dev/fb0 to appear as the KMS driver probes during early boot.
    Framebuffer fb;
    for (int attempt = 0; attempt < 125 && !g_stop.load(); ++attempt) {
        if (fb.openDevice(fbPath)) break;
        ::usleep(40000);
    }
    if (!fb.mem) return 0; // Headless / no framebuffer.

    const Layout layout = computeLayout(static_cast<int>(fb.vinfo.xres), static_cast<int>(fb.vinfo.yres));
    const auto baseAlpha = decodeLogoAlpha();
    const auto scaledLogo = scaleLogoAlpha(baseAlpha, kLogoWidth, kLogoHeight, layout.logoW, layout.logoH);

    int currentPct = std::clamp(initialPct, 0, 100);
    fb.clearBlack();
    for (int y = 0; y < layout.logoH; ++y) {
        for (int x = 0; x < layout.logoW; ++x) {
            const std::uint8_t shade = scaledLogo[static_cast<std::size_t>(y) * layout.logoW + x];
            if (shade > 0) fb.putPixel(layout.logoX + x, layout.logoY + y, fb.packGray(shade));
        }
    }
    fb.drawProgressBar(layout, currentPct);

    ::unlink(fifoPath.c_str());
    ::umask(0);
    if (::mkfifo(fifoPath.c_str(), 0666) != 0 && errno != EEXIST) return 0;
    const int fifoFd = ::open(fifoPath.c_str(), O_RDWR | O_NONBLOCK);
    if (fifoFd < 0) {
        ::unlink(fifoPath.c_str());
        return 0;
    }

    std::string pending;
    char buf[256];
    const int pollTimeoutMs = std::max(1, timeoutSec) * 1000;
    while (!g_stop.load()) {
        pollfd pfd{};
        pfd.fd = fifoFd;
        pfd.events = POLLIN;
        const int rc = ::poll(&pfd, 1, pollTimeoutMs);
        if (rc <= 0) {
            if (rc < 0 && errno == EINTR) continue;
            break; // Watchdog timeout reached.
        }
        if (pfd.revents & POLLIN) {
            ssize_t n = 0;
            while ((n = ::read(fifoFd, buf, sizeof(buf))) > 0) {
                pending.append(buf, static_cast<std::size_t>(n));
            }
            std::size_t nl = 0;
            while ((nl = pending.find('\n')) != std::string::npos) {
                std::string cmd = pending.substr(0, nl);
                pending.erase(0, nl + 1);
                while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == ' ' || cmd.back() == '\t')) cmd.pop_back();
                if (cmd == "quit" || cmd == "exit") {
                    g_stop.store(true);
                    break;
                }
                if (!cmd.empty()) {
                    char *end = nullptr;
                    const long val = std::strtol(cmd.c_str(), &end, 10);
                    if (end != cmd.c_str()) {
                        const int nextPct = std::clamp(static_cast<int>(val), 0, 100);
                        if (nextPct > currentPct) {
                            currentPct = nextPct;
                            fb.drawProgressBar(layout, currentPct);
                        }
                    }
                }
            }
        }
    }

    ::close(fifoFd);
    ::unlink(fifoPath.c_str());
    return 0;
}
#endif

} // namespace

int main(int argc, char **argv) {
    bool daemonMode = false;
    bool quitMode = false;
    int milestonePct = -1;
    int initialPct = 15;
    int timeoutSec = 60;
    std::string fbPath = "/dev/fb0";
    std::string fifoPath = "/run/pitunes-splash.fifo";
    std::string ppmPath;
    int ppmW = 800, ppmH = 480, ppmPct = 55;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--daemon") daemonMode = true;
        else if (arg == "--quit") quitMode = true;
        else if (arg == "--milestone" && i + 1 < argc) milestonePct = std::atoi(argv[++i]);
        else if (arg == "--initial" && i + 1 < argc) initialPct = std::atoi(argv[++i]);
        else if (arg == "--timeout" && i + 1 < argc) timeoutSec = std::atoi(argv[++i]);
        else if (arg == "--fb" && i + 1 < argc) fbPath = argv[++i];
        else if (arg == "--fifo" && i + 1 < argc) fifoPath = argv[++i];
        else if (arg == "--test-ppm" && i + 1 < argc) ppmPath = argv[++i];
        else if (arg == "--percent" && i + 1 < argc) ppmPct = std::atoi(argv[++i]);
        else if (arg == "--size" && i + 1 < argc) {
            const std::string sz = argv[++i];
            const auto xPos = sz.find('x');
            if (xPos != std::string::npos) {
                ppmW = std::max(64, std::atoi(sz.substr(0, xPos).c_str()));
                ppmH = std::max(64, std::atoi(sz.substr(xPos + 1).c_str()));
            }
        }
    }

    if (!ppmPath.empty()) return writeTestPpm(ppmPath, ppmW, ppmH, ppmPct);
    if (quitMode) return sendFifoCommand(fifoPath, "quit");
    if (milestonePct >= 0) return sendFifoCommand(fifoPath, std::to_string(std::clamp(milestonePct, 0, 100)));
#ifdef __linux__
    if (daemonMode) return runDaemon(fbPath, fifoPath, initialPct, timeoutSec);
#else
    (void)daemonMode; (void)fbPath; (void)initialPct; (void)timeoutSec;
#endif
    return 0;
}
