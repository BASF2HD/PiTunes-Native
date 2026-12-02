#include "CoverFlowGeometry.h"

#include <algorithm>
#include <cmath>

namespace PiTunes {
namespace {
constexpr double pi = 3.141592653589793;
// Normalized Apple iTunes 10.7 Cover Flow perspective (matching NaviGlassPlayer
// normalizePerspective=true): +/-60 deg side angle, 97% outer front-edge height,
// ~66.8% inner edge height, ~60% visible width on slot +/-1, ~13.9% side step,
// and horizon 54% down from the top edge of the centre cover.
constexpr double sideAngle = 60. * pi / 180.;
constexpr double focalLength = 1.855;
constexpr double outerEdgeScale = 0.97;
constexpr double sinSideAngle = 0.8660254037844386; // sin(60 deg)
constexpr double sideDepth = focalLength * (1.0 / outerEdgeScale - 1.0) + 0.5 * sinSideAngle;
constexpr double gapInset = 0.115;
constexpr double sideStart = 1.0 - gapInset; // 0.885 in cover-width units
constexpr double sideStep = 1.0 / 7.0;       // W - trunc(6*W/7)
constexpr double outerExtra = (6.0 / 7.0) / 4.0;
constexpr double horizon = 0.54;
constexpr double reflectionGap = 0.0005;
constexpr double sideMaxOpacity = 0.800000011920929;
constexpr double edgeFadeStartAlpha = 0.30;

double perspective(double depth) {
    return focalLength / (focalLength + depth);
}

double railOffset(double distance) {
    if (distance <= 0.) return 0.;
    if (distance < 1.) {
        const double t = distance;
        return sideStart * t * t * (3. - 2. * t);
    }
    if (distance <= double(coverSideSlots)) {
        return sideStart + (distance - 1.) * sideStep;
    }
    return sideStart + double(coverSideSlots - 1) * sideStep +
           (distance - double(coverSideSlots)) * (sideStep + outerExtra);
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
    if (distance == 0.) return {};
    const double sign = distance < 0. ? -1. : 1.;
    const double absDist = std::abs(distance);
    const double t = std::min(1., absDist);
    const double turn = t * t * (3. - 2. * t);
    return {sign * railOffset(absDist), turn * sideDepth, sign * turn * sideAngle};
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

bool coverDrawsBehind(int rowA, const CoverPose &poseA, int rowB, const CoverPose &poseB,
                      int selectedRow, double centerDepth) {
    const int absRelA = std::abs(rowA - selectedRow);
    const int absRelB = std::abs(rowB - selectedRow);
    const bool handoverA = absRelA > 0 && poseA.depth < centerDepth - coverFrontHandoverDepthEps;
    const bool handoverB = absRelB > 0 && poseB.depth < centerDepth - coverFrontHandoverDepthEps;
    if (handoverA != handoverB) return !handoverA;
    if (handoverA && handoverB && poseA.depth != poseB.depth) return poseA.depth > poseB.depth;
    if (absRelA != absRelB) return absRelA > absRelB;
    const double distA = std::abs(poseA.x);
    const double distB = std::abs(poseB.x);
    if (distA != distB) return distA > distB;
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
    return {quad(0., 1.), quad(1. + reflectionGap, 1.5 + reflectionGap)};
}

double coverReach(double halfViewport) {
    const double outerStep = sideStep * outerEdgeScale;
    return 1. + std::max(0., (halfViewport - 0.5) / outerStep);
}
} // namespace PiTunes
