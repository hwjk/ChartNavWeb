#include "core/Calibration.h"

#include "core/Geo.h"

#include <cmath>
#include <limits>

namespace chartnav {
namespace {

bool solve3x3(double matrix[3][3], double rhs0[3], double rhs1[3],
              double out0[3], double out1[3]) {
    int permutation[3] = {0, 1, 2};
    double local[3][3] = {};
    double b0[3] = {};
    double b1[3] = {};
    double largestEntry = 0.0;
    for (int i = 0; i < 3; ++i) {
        b0[i] = rhs0[i];
        b1[i] = rhs1[i];
        for (int j = 0; j < 3; ++j) {
            local[i][j] = matrix[i][j];
            largestEntry = std::max(largestEntry, std::abs(local[i][j]));
        }
    }

    for (int col = 0; col < 3; ++col) {
        int pivot = col;
        double best = std::abs(local[col][col]);
        for (int row = col + 1; row < 3; ++row) {
            const double candidate = std::abs(local[row][col]);
            if (candidate > best) {
                best = candidate;
                pivot = row;
            }
        }
        // Judge the pivot against the matrix's own magnitude: an absolute epsilon
        // means something different for every unit the caller happens to use, and
        // a genuinely collinear set then "solves" into a meaningless transform.
        if (best <= 1e-12 * largestEntry) {
            return false;
        }
        if (pivot != col) {
            for (int j = 0; j < 3; ++j) {
                std::swap(local[col][j], local[pivot][j]);
            }
            std::swap(b0[col], b0[pivot]);
            std::swap(b1[col], b1[pivot]);
            std::swap(permutation[col], permutation[pivot]);
        }
        const double diagonal = local[col][col];
        for (int row = col + 1; row < 3; ++row) {
            const double factor = local[row][col] / diagonal;
            if (std::abs(factor) < 1e-20) {
                continue;
            }
            for (int j = col; j < 3; ++j) {
                local[row][j] -= factor * local[col][j];
            }
            b0[row] -= factor * b0[col];
            b1[row] -= factor * b1[col];
        }
    }

    double x0[3] = {};
    double x1[3] = {};
    for (int row = 2; row >= 0; --row) {
        double sum0 = b0[row];
        double sum1 = b1[row];
        for (int j = row + 1; j < 3; ++j) {
            sum0 -= local[row][j] * x0[j];
            sum1 -= local[row][j] * x1[j];
        }
        x0[row] = sum0 / local[row][row];
        x1[row] = sum1 / local[row][row];
    }
    for (int i = 0; i < 3; ++i) {
        out0[i] = x0[i];
        out1[i] = x1[i];
    }
    return true;
}

}  // namespace

bool Calibration::solve(const std::vector<CalibrationControlPoint>& controlPoints,
                        double imageAspect, Calibration& out, std::string& error) {
    out = Calibration{};
    error.clear();
    if (controlPoints.size() < 2) {
        error = "至少需要两个控制点。";
        return false;
    }
    if (!std::isfinite(imageAspect) || imageAspect < 0.02 || imageAspect > 50.0) {
        error = "航图宽高比无效，无法进行两点校准。";
        return false;
    }
    for (const auto& point : controlPoints) {
        if (!point.geo.isFinite() || !std::isfinite(point.u) || !std::isfinite(point.v)) {
            error = "控制点坐标无效。";
            return false;
        }
    }

    // Two points: solve a similarity transform (uniform scale + rotation). This
    // is the fast path for airport diagrams: click both ends of a runway and
    // the image scale/orientation are derived automatically.
    if (controlPoints.size() == 2) {
        const Vec2 e1 = geo::enuFromLatLon(controlPoints[0].geo, controlPoints[0].geo);
        const Vec2 e2 = geo::enuFromLatLon(controlPoints[0].geo, controlPoints[1].geo);
        const Vec2 deltaEnu = e2 - e1;
        const double du = controlPoints[1].u - controlPoints[0].u;
        const double dv = controlPoints[1].v - controlPoints[0].v;
        const double lengthSq = deltaEnu.lengthSquared();
        if (lengthSq < 1.0) {
            error = "两个控制点距离太近；请选择相距较远的点（例如跑道两端）。";
            return false;
        }
        if (std::abs(du) < 1e-12 && std::abs(dv) < 1e-12) {
            error = "两个图像控制点不能重合。";
            return false;
        }
        // Image v increases downwards and u/v are normalized by width and
        // height separately. Convert dv to the u-normalized metric basis:
        //   u = aE + bN + tx
        //   v = r*b*E - r*a*N + ty,  r = imageWidth / imageHeight
        // This supports north-up and rotated (non-mirrored) charts and keeps
        // the physical pixel scale uniform on non-square images.
        const double dvMetric = dv / imageAspect;
        const double a = (du * deltaEnu.x - dvMetric * deltaEnu.y) / lengthSq;
        const double b = (du * deltaEnu.y + dvMetric * deltaEnu.x) / lengthSq;
        if (std::abs(a) < 1e-18 && std::abs(b) < 1e-18) {
            error = "无法计算校准比例。";
            return false;
        }
        Calibration result;
        result.anchor = controlPoints[0].geo;
        result.imageAspect = imageAspect;
        result.m = {a, b, controlPoints[0].u - a * e1.x - b * e1.y,
                    imageAspect * b, -imageAspect * a,
                    controlPoints[0].v - imageAspect * b * e1.x +
                        imageAspect * a * e1.y};
        result.points = controlPoints;
        result.rmsMeters = 0.0;
        result.valid = true;
        out = std::move(result);
        return true;
    }

    // Reject near-collinear control-point sets for the affine fit. An absolute
    // spread test is not enough: with a 1.2 km baseline and one point 1 m off the
    // line the fit still solves exactly through every control point (hence a 0.00 m
    // RMS) yet extrapolates tens of kilometres wrong between them. The spread has to
    // be judged against the baseline it rotates around.
    double maxSeparationSq = 0.0;
    std::size_t farA = 0;
    std::size_t farB = 1;
    for (std::size_t i = 0; i < controlPoints.size(); ++i) {
        for (std::size_t j = i + 1; j < controlPoints.size(); ++j) {
            const Vec2 delta = geo::enuFromLatLon(controlPoints[i].geo,
                                                 controlPoints[j].geo);
            const double lengthSq = delta.lengthSquared();
            if (lengthSq > maxSeparationSq) {
                maxSeparationSq = lengthSq;
                farA = i;
                farB = j;
            }
        }
    }
    if (maxSeparationSq < 25.0) {
        error = "控制点太近；请分散选择航图上的点。";
        return false;
    }
    const double baseline = std::sqrt(maxSeparationSq);
    const Vec2 direction = geo::enuFromLatLon(controlPoints[farA].geo,
                                              controlPoints[farB].geo);
    double maxPerpendicular = 0.0;
    for (const auto& point : controlPoints) {
        const Vec2 relative = geo::enuFromLatLon(controlPoints[farA].geo, point.geo);
        const double perpendicular = std::abs(relative.cross(direction)) /
                                    std::max(1e-9, direction.length());
        maxPerpendicular = std::max(maxPerpendicular, perpendicular);
    }
    if (maxPerpendicular < std::max(0.5, 0.10 * baseline)) {
        error = "控制点接近共线；请在航线两侧分散选点，例如同时选择滑行道或机位。";
        return false;
    }

    const LatLon anchor = controlPoints.front().geo;
    // Normalise the metres axes before forming the normal equations. Unnormalised
    // the matrix entries are in m², so the pivot and determinant thresholds inside
    // the solver compare a physical quantity against a fixed epsilon and never
    // fire.
    const double geoScale = std::max(1.0, baseline);
    double normal[3][3] = {};
    double rhsU[3] = {};
    double rhsV[3] = {};
    for (const auto& point : controlPoints) {
        const Vec2 enu = geo::enuFromLatLon(anchor, point.geo);
        const double row[3] = {enu.x / geoScale, enu.y / geoScale, 1.0};
        for (int i = 0; i < 3; ++i) {
            rhsU[i] += row[i] * point.u;
            rhsV[i] += row[i] * point.v;
            for (int j = 0; j < 3; ++j) {
                normal[i][j] += row[i] * row[j];
            }
        }
    }

    double solU[3] = {};
    double solV[3] = {};
    if (!solve3x3(normal, rhsU, rhsV, solU, solV)) {
        error = "控制点共线；请选择分布更开的点。";
        return false;
    }

    Calibration result;
    result.anchor = anchor;
    result.imageAspect = imageAspect;
    result.m = {solU[0] / geoScale, solU[1] / geoScale, solU[2],
                solV[0] / geoScale, solV[1] / geoScale, solV[2]};
    result.points = controlPoints;

    const double det = result.m[0] * result.m[4] - result.m[1] * result.m[3];
    // det is |rowU||rowV|sin(angle); a degenerate fit shows up as an almost
    // parallel pair of axes, so test it against the axes' own magnitudes.
    const double axisMagnitudeSum = result.m[0] * result.m[0] + result.m[1] * result.m[1] +
                                    result.m[3] * result.m[3] + result.m[4] * result.m[4];
    if (std::abs(det) < 1e-6 * axisMagnitudeSum) {
        error = "校准数值奇异；请增加分布更开的控制点。";
        return false;
    }

    double sumSq = 0.0;
    for (const auto& point : controlPoints) {
        const Vec2 enu = geo::enuFromLatLon(anchor, point.geo);
        const double du = point.u - (result.m[0] * enu.x + result.m[1] * enu.y + result.m[2]);
        const double dv = point.v - (result.m[3] * enu.x + result.m[4] * enu.y + result.m[5]);
        const double eastError = (result.m[4] * du - result.m[1] * dv) / det;
        const double northError = (-result.m[3] * du + result.m[0] * dv) / det;
        sumSq += eastError * eastError + northError * northError;
    }
    result.rmsMeters = std::sqrt(sumSq / static_cast<double>(controlPoints.size()));
    result.valid = true;
    out = std::move(result);
    return true;
}

std::optional<Vec2> Calibration::uvFromLatLon(const LatLon& position) const {
    if (!usable() || !position.isFinite()) {
        return std::nullopt;
    }
    const Vec2 enu = geo::enuFromLatLon(anchor, position);
    return Vec2{m[0] * enu.x + m[1] * enu.y + m[2],
                m[3] * enu.x + m[4] * enu.y + m[5]};
}

std::optional<Vec2> Calibration::enuFromUv(double u, double v) const {
    if (!usable() || !std::isfinite(u) || !std::isfinite(v)) {
        return std::nullopt;
    }
    const double det = m[0] * m[4] - m[1] * m[3];
    if (std::abs(det) < 1e-18) {
        return std::nullopt;
    }
    const double du = u - m[2];
    const double dv = v - m[5];
    return Vec2{(m[4] * du - m[1] * dv) / det,
                (-m[3] * du + m[0] * dv) / det};
}

std::optional<LatLon> Calibration::latLonFromUv(double u, double v) const {
    const auto enu = enuFromUv(u, v);
    if (!enu) {
        return std::nullopt;
    }
    return geo::latLonFromEnu(anchor, *enu);
}

}  // namespace chartnav
