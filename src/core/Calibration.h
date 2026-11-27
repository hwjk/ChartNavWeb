#pragma once

#include "core/Types.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace chartnav {

// A correspondence between a point on the chart image and a known geographic
// position. u/v are normalized image coordinates: (0,0) is top-left, (1,1) is
// bottom-right. Normalized coordinates are independent of the decoded texture
// resolution, so calibration survives texture-quality changes.
struct CalibrationControlPoint {
    double u = 0.0;
    double v = 0.0;
    LatLon geo{};
    std::string label;
};

// Affine georeferencing: normalized image coordinates are a linear function of
// local east/north metres around `anchor`.
//
//   u = m[0] * east + m[1] * north + m[2]
//   v = m[3] * east + m[4] * north + m[5]
struct Calibration {
    LatLon anchor{};
    std::array<double, 6> m{};
    std::vector<CalibrationControlPoint> points;
    double rmsMeters = 0.0;
    // Width / height of the source image. Needed by the two-point similarity
    // solve because normalized u and v have different metric scales on
    // non-square images.
    double imageAspect = 1.0;
    bool valid = false;

    static bool solve(const std::vector<CalibrationControlPoint>& controlPoints,
                      double imageAspect, Calibration& out, std::string& error);

    std::optional<Vec2> uvFromLatLon(const LatLon& position) const;
    std::optional<LatLon> latLonFromUv(double u, double v) const;
    std::optional<Vec2> enuFromUv(double u, double v) const;

    bool usable() const { return valid && points.size() >= 2; }
    bool quickSimilarity() const { return usable() && points.size() == 2; }
    double rms() const { return rmsMeters; }
};

}  // namespace chartnav
