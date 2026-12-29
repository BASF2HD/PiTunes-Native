#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace PiTunes::BootSplash {

inline constexpr double kLogoAspect = 626.0 / 235.0;
inline constexpr std::uint8_t kTrackRgb = 44; // #2C2C2E macOS-style dark track

struct Layout {
    int width = 800;
    int height = 480;
    int logoX = 0;
    int logoY = 0;
    int logoW = 336;
    int logoH = 126;
    int barX = 0;
    int barY = 0;
    int barW = 242;
    int barH = 6;
};

inline Layout computeLayout(int screenW, int screenH) {
    Layout l;
    l.width = std::max(1, screenW);
    l.height = std::max(1, screenH);
    const double maxByW = l.width * 0.42;
    const double maxByH = l.height * 0.46 * kLogoAspect;
    const int targetW = static_cast<int>(std::lround(std::min(maxByW, maxByH)));
    l.logoW = std::clamp(targetW, std::min(160, l.width - 24), std::min(420, l.width - 24));
    l.logoH = std::max(1, static_cast<int>(std::lround(l.logoW / kLogoAspect)));
    const int gap = std::max(18, static_cast<int>(std::lround(l.logoH * 0.24)));
    const int targetBarW = static_cast<int>(std::lround(l.logoW * 0.72));
    l.barW = std::clamp(targetBarW, std::min(120, l.width - 32), std::min(320, l.width - 32));
    l.barH = std::clamp(static_cast<int>(std::lround(l.height / 88.0)), 5, 8);
    const int totalH = l.logoH + gap + l.barH;
    l.logoX = (l.width - l.logoW) / 2;
    l.logoY = std::max(8, (l.height - totalH) / 2);
    l.barX = (l.width - l.barW) / 2;
    l.barY = l.logoY + l.logoH + gap;
    return l;
}

// Signed-distance coverage (0..1) of a horizontal capsule [0, w] x [0, h] at pixel center (px, py).
inline double capsuleCoverage(double px, double py, double w, double h) {
    if (w <= 0.0 || h <= 0.0) return 0.0;
    const double r = h * 0.5;
    const double cxMin = r;
    const double cxMax = std::max(r, w - r);
    const double cx = std::clamp(px, cxMin, cxMax);
    const double cy = r;
    const double dist = std::hypot(px - cx, py - cy) - r;
    return std::clamp(0.5 - dist, 0.0, 1.0);
}

// Shade (0..255 grayscale on #000000 background) at pixel (dx, dy) inside the progress bar.
inline std::uint8_t progressBarShade(int dx, int dy, int barW, int barH, int percent) {
    const double px = dx + 0.5;
    const double py = dy + 0.5;
    const double trackCov = capsuleCoverage(px, py, double(barW), double(barH));
    if (trackCov <= 0.0) return 0;
    const int clamped = std::clamp(percent, 0, 100);
    double fillCov = 0.0;
    if (clamped > 0) {
        const double fillW = std::max(double(barH), barW * (clamped / 100.0));
        fillCov = std::min(trackCov, capsuleCoverage(px, py, fillW, double(barH)));
    }
    const double trackOnly = std::max(0.0, trackCov - fillCov);
    const double value = trackOnly * kTrackRgb + fillCov * 255.0;
    return static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(value)), 0, 255));
}

} // namespace PiTunes::BootSplash
