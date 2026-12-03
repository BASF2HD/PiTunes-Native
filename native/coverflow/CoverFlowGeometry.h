#pragma once

#include <QPolygonF>

namespace PiTunes {
struct CoverQuads {
    QPolygonF face;
    QPolygonF reflection;
};

struct CoverPose {
    double x = 0.;
    double depth = 0.;
    double yaw = 0.;
};

// Validated Apple iTunes 10.7 dual-rate exponential animation constants
// matching NaviGlassPlayer's coverflow-engine.js.
constexpr int coverSideSlots = 8;
constexpr int coverFadeSlots = 5;
constexpr int coverActiveWindowRadius = coverSideSlots + coverFadeSlots;
constexpr double coverAnimDtInitialSec = 0.033;
constexpr double coverAnimDtMinSec = 0.001;
constexpr double coverAnimDtMaxSec = 0.05;
constexpr double coverAnimRateHz = 15.0;
constexpr double coverAnimDecayAngle = 0.4000000059604645;
constexpr double coverAnimDecayFar = 0.699999988079071;
constexpr double coverAnimDecayNear = 0.4000000059604645;
constexpr double coverAnimRegimeThresholdPx = 5.0;
constexpr double coverAnimSettleAngleRad = 0.5 * 3.141592653589793 / 180.0;
constexpr double coverAnimSettlePx = 0.5;
constexpr double coverAnimSettleDepth = 0.003;
constexpr double coverFrontHandoverDepthEps = 0.008;

// Retained for tools/windows/coverflow-lab compatibility.
constexpr double coverMoveDuration = .42;

CoverPose coverPose(double distance);
// Same pose as coverPose(distance) for |distance| <= coverSideSlots. Larger
// sideSlots continue the uniform side stack to fill a wider viewport.
CoverPose coverPose(double distance, int sideSlots);
// Uniform side slots whose outer edge fits within halfViewport cover widths.
int coverVisibleSideSlots(double halfViewport);
CoverPose animateCover(const CoverPose &from, const CoverPose &to, double seconds);
double coverMoveProgress(double seconds);

double smoothCoverDelta(double currentSmooth, double dtRaw, bool firstFrame);
bool stepCoverPose(CoverPose &pose, const CoverPose &target, double dtSmooth, double coverPixels);
double coverAlpha(double poseX);
double coverEdgeFade(double poseX);
double coverEdgeFade(double poseX, int sideSlots);
bool coverDrawsBehind(int rowA, const CoverPose &poseA, int rowB, const CoverPose &poseB,
                      int selectedRow, double centerDepth);

CoverQuads projectCover(const CoverPose &pose, double pixels, const QPointF &origin);
double coverReach(double halfViewport);
} // namespace PiTunes
