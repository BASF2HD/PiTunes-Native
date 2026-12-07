#include "CoverFlowGeometry.h"

#include <algorithm>
#include <cmath>

namespace PiTunes {
namespace {
constexpr double pi = 3.141592653589793;
// Normalized Apple iTunes 10.7 Cover Flow perspective (matching Coverflow-research
// 9428f12 normalizePerspective=true): +/-60 deg side angle, 97% outer front-edge
// height, ~66.8% inner edge height, ~59.8% visible width on slot +/-1, ~13.9% side
// step, 54% horizon, and seamless reflection join.
constexpr double sideAngle = 60. * pi / 180.;
constexpr double focalLength = 1.855;
constexpr double depthNear = 0.5;
constexpr double depthFar = 20.0;
constexpr double outerEdgeScale = 0.97;
constexpr double sinSideAngle = 0.8660254037844386; // sin(60 deg)
constexpr double sideDepth = focalLength * (1.0 / outerEdgeScale - 1.0) + 0.5 * sinSideAngle;
constexpr double gapInset = 0.118;
constexpr double sideStart = 1.0 - gapInset; // 0.882 in cover-width units
constexpr double sideStep = 1.0 / 7.0;       // W - trunc(6*W/7)
constexpr double outerExtra = (6.0 / 7.0) / 4.0;
constexpr double horizon = 0.54;
constexpr double reflectionGap = 0.0005;
constexpr double sideMaxOpacity = 0.800000011920929;
constexpr double edgeFadeStartAlpha = 0.30;

double perspective(double depth) {
    return focalLength / (focalLength + depth);
}

double ndcDepth(double depth) {
    const double zEye = std::max(depthNear, focalLength + depth);
    return std::clamp((depthFar / (depthFar - depthNear)) * (1.0 - depthNear / zEye), 0.0, 1.0);
}

// The side stack keeps the same slot spacing for every slot up to `stackSlots`.
// Slots 1..coverSideSlots are identical for every viewport; a wider viewport
// only continues the same uniform stack before the off-stage exit spacing.
double railOffset(double distance, int stackSlots = coverSideSlots) {
    if (distance <= 0.) return 0.;
    if (distance < 1.) {
        const double t = distance;
        return sideStart * t * t * (3. - 2. * t);
    }
    if (distance <= double(stackSlots)) {
        return sideStart + (distance - 1.) * sideStep;
    }
    return sideStart + double(stackSlots - 1) * sideStep +
           (distance - double(stackSlots)) * (sideStep + outerExtra);
}

double easeOut(double seconds, double duration) {
    const double tail = 1. - std::clamp(seconds / duration, 0., 1.);
    return 1. - tail * tail * tail;
}

double blend(double from, double to, double fraction) {
    return from + (to - from) * fraction;
}
} // namespace

CoverPose coverPose(double distance) {
    return coverPose(distance, coverSideSlots);
}

CoverPose coverPose(double distance, int sideSlots) {
    if (distance == 0.) return {};
    const double sign = distance < 0. ? -1. : 1.;
    const double absDist = std::abs(distance);
    const double t = std::min(1., absDist);
    const double turn = t * t * (3. - 2. * t);
    return {sign * railOffset(absDist, std::max(coverSideSlots, sideSlots)), turn * sideDepth,
            sign * turn * sideAngle};
}

int coverVisibleSideSlots(double halfViewport) {
    // A settled side cover's outer front edge projects at
    // (railOffset + 0.5 * cos(sideAngle)) * outerEdgeScale cover widths from the
    // centre. Match Coverflow-research (9428f12) coverflow_model.hpp: expand up
    // to 24 side slots per side on ultrawide viewports.
    const double outerHalfWidth = 0.5 * std::cos(sideAngle);
    const double fit = 1. + (halfViewport / outerEdgeScale - sideStart - outerHalfWidth) / sideStep;
    if (!(fit > double(coverSideSlots))) return coverSideSlots;
    return std::min(coverMaxExpandedSideSlots, std::max(coverSideSlots, int(std::ceil(fit))));
}

double coverMoveProgress(double seconds) {
    return easeOut(seconds, coverMoveDuration);
}

CoverPose animateCover(const CoverPose &from, const CoverPose &to, double seconds) {
    const double move = coverMoveProgress(seconds);
    const double turnTail = 1. - std::clamp(seconds / .28, 0., 1.);
    const double turn = 1. - turnTail * turnTail;
    return {blend(from.x, to.x, move), blend(from.depth, to.depth, move), blend(from.yaw, to.yaw, turn)};
}

double smoothCoverDelta(double currentSmooth, double dtRaw, bool firstFrame) {
    if (firstFrame) return coverAnimDtInitialSec;
    const double safeDt = std::clamp(dtRaw > 0. ? dtRaw : 0.017, coverAnimDtMinSec, coverAnimDtMaxSec);
    return (currentSmooth * 7.0 + safeDt) * 0.125;
}

bool stepCoverPose(CoverPose &pose, const CoverPose &target, double dtSmooth, double coverPixels) {
    const double safePixels = std::max(1.0, coverPixels);
    const double tScaled = dtSmooth * coverAnimRateHz;
    const double decayAngle = std::pow(coverAnimDecayAngle, tScaled);
    const double decayNear = std::pow(coverAnimDecayNear, tScaled);
    const double decayFar = std::pow(coverAnimDecayFar, tScaled);

    const double xDiffPx = std::abs(pose.x - target.x) * safePixels;
    const double decayPos = xDiffPx <= coverAnimRegimeThresholdPx ? decayNear : decayFar;

    pose.yaw = pose.yaw * decayAngle + target.yaw * (1.0 - decayAngle);
    pose.x = pose.x * decayPos + target.x * (1.0 - decayPos);
    pose.depth = pose.depth * decayPos + target.depth * (1.0 - decayPos);

    if (std::abs(pose.yaw - target.yaw) <= coverAnimSettleAngleRad &&
        std::abs(pose.x - target.x) * safePixels <= coverAnimSettlePx &&
        std::abs(pose.depth - target.depth) <= coverAnimSettleDepth) {
        pose = target;
        return false;
    }
    return true;
}

double coverAlpha(double poseX) {
    const double x = std::abs(poseX);
    const double x1 = sideStart;
    const double xEnd = railOffset(double(coverSideSlots));
    const double xOut = railOffset(double(coverSideSlots + 1));
    const double minStackAlpha = sideMaxOpacity / double(coverSideSlots);

    if (x >= xOut) return 0.0;
    if (x > xEnd) {
        const double t = (x - xEnd) / (xOut - xEnd);
        return std::clamp(minStackAlpha * (1.0 - t), 0.0, 1.0);
    }
    if (x > x1) {
        const double t = (x - x1) / (xEnd - x1);
        return sideMaxOpacity + t * (minStackAlpha - sideMaxOpacity);
    }
    const double t = x / x1;
    return 1.0 + t * (sideMaxOpacity - 1.0);
}

double coverEdgeFade(double poseX) {
    const double alpha = coverAlpha(poseX);
    if (alpha >= edgeFadeStartAlpha) return 1.0;
    if (alpha <= 0.0) return 0.0;
    const double t = alpha / edgeFadeStartAlpha;
    return t * t * (3.0 - 2.0 * t);
}

double coverEdgeFade(double poseX, int sideSlots) {
    // Keep the same outer fade band, moved to the end of the longer stack.
    const int extra = std::max(0, sideSlots - coverSideSlots);
    if (extra == 0) return coverEdgeFade(poseX);
    const double shifted = std::abs(poseX) - double(extra) * sideStep;
    if (shifted <= sideStart) return 1.0;
    return coverEdgeFade(shifted);
}

CoverDepthMode coverDepthMode(double poseX) {
    return std::abs(poseX) < sideStart - 1e-6 ? CoverDepthMode::Less : CoverDepthMode::Always;
}

bool coverDrawsOutsideIn(int rowA, const CoverPose &poseA, int rowB, const CoverPose &poseB) {
    const double distA = std::abs(poseA.x);
    const double distB = std::abs(poseB.x);
    if (std::abs(distA - distB) > 1e-9) return distA > distB;
    if (std::abs(poseA.depth - poseB.depth) > 1e-9) return poseA.depth > poseB.depth;
    return rowA < rowB;
}

bool coverDrawsBehind(int rowA, const CoverPose &poseA, int rowB, const CoverPose &poseB,
                      int selectedRow, double centerDepth) {
    constexpr double handoverMaxYawRad = 0.5235987755982988; // 30 degrees
    const double handoverMaxX = sideStart * 0.5;
    const int absRelA = std::abs(rowA - selectedRow);
    const int absRelB = std::abs(rowB - selectedRow);
    const bool handoverA = absRelA > 0 && poseA.depth < centerDepth - coverFrontHandoverDepthEps &&
                           std::abs(poseA.yaw) < handoverMaxYawRad && std::abs(poseA.x) < handoverMaxX;
    const bool handoverB = absRelB > 0 && poseB.depth < centerDepth - coverFrontHandoverDepthEps &&
                           std::abs(poseB.yaw) < handoverMaxYawRad && std::abs(poseB.x) < handoverMaxX;
    const int tierA = handoverA ? 2 : (absRelA == 0 ? 1 : 0);
    const int tierB = handoverB ? 2 : (absRelB == 0 ? 1 : 0);
    if (tierA != tierB) return tierA < tierB;
    if (tierA == 2 && poseA.depth != poseB.depth) return poseA.depth > poseB.depth;
    // Strictly transitive outside-in order by horizontal distance from screen centre.
    const double distA = std::abs(poseA.x);
    const double distB = std::abs(poseB.x);
    if (distA != distB) return distA > distB;
    if (absRelA != absRelB) return absRelA > absRelB;
    return rowA < rowB;
}

CoverQuads projectCover(const CoverPose &pose, double pixels, const QPointF &origin) {
    const double sine = std::sin(pose.yaw);
    const double cosine = std::cos(pose.yaw);
    const auto point = [&](double x, double y) {
        const double scale = perspective(pose.depth - x * sine);
        return origin + pixels * QPointF((pose.x + x * cosine) * scale, horizon + (y - horizon) * scale);
    };
    const auto quad = [&](double top, double bottom) {
        return QPolygonF({point(-.5, top), point(.5, top), point(.5, bottom), point(-.5, bottom)});
    };
    return {quad(0., 1.), quad(1. + reflectionGap, 1.5 + reflectionGap),
            ndcDepth(pose.depth + 0.5 * sine), ndcDepth(pose.depth - 0.5 * sine)};
}

double coverReach(double halfViewport) {
    const double outerStep = sideStep * outerEdgeScale;
    return 1. + std::max(0., (halfViewport - 0.5) / outerStep);
}
} // namespace PiTunes
