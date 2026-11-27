#include "core/Geo.h"

#include <array>
#include <cmath>
#include <limits>

namespace chartnav::geo {
namespace {

constexpr double kWgs84A = 6378137.0;
constexpr double kWgs84F = 1.0 / 298.257223563;
constexpr double kWgs84E2 = kWgs84F * (2.0 - kWgs84F);
constexpr double kMeanEarthRadius = 6371008.8;

struct Ecef {
    double x;
    double y;
    double z;
};

Ecef toEcef(double latDeg, double lonDeg, double height) {
    const double lat = latDeg * kDegToRad;
    const double lon = lonDeg * kDegToRad;
    const double sinLat = std::sin(lat);
    const double cosLat = std::cos(lat);
    const double n = kWgs84A / std::sqrt(1.0 - kWgs84E2 * sinLat * sinLat);
    return {
        (n + height) * cosLat * std::cos(lon),
        (n + height) * cosLat * std::sin(lon),
        (n * (1.0 - kWgs84E2) + height) * sinLat,
    };
}

LatLon fromEcef(const Ecef& p) {
    const double lon = std::atan2(p.y, p.x);
    const double horizontal = std::hypot(p.x, p.y);
    double lat = std::atan2(p.z, horizontal * (1.0 - kWgs84E2));
    for (int i = 0; i < 6; ++i) {
        const double sinLat = std::sin(lat);
        const double n = kWgs84A / std::sqrt(1.0 - kWgs84E2 * sinLat * sinLat);
        lat = std::atan2(p.z + kWgs84E2 * n * sinLat, horizontal);
    }
    return {lat * kRadToDeg, lon * kRadToDeg};
}

}  // namespace

double earthRadiusAt(double latitudeDeg) {
    const double lat = latitudeDeg * kDegToRad;
    const double sinLat = std::sin(lat);
    const double w = std::sqrt(1.0 - kWgs84E2 * sinLat * sinLat);
    const double n = kWgs84A / w;
    const double m = kWgs84A * (1.0 - kWgs84E2) / (w * w * w);
    return std::sqrt(n * m);
}

double distanceMeters(const LatLon& a, const LatLon& b) {
    const double lat1 = a.lat * kDegToRad;
    const double lat2 = b.lat * kDegToRad;
    const double dLat = lat2 - lat1;
    const double dLon = (b.lon - a.lon) * kDegToRad;
    const double sinLat = std::sin(dLat * 0.5);
    const double sinLon = std::sin(dLon * 0.5);
    const double h = sinLat * sinLat + std::cos(lat1) * std::cos(lat2) * sinLon * sinLon;
    if (!(h >= 0.0)) {
        // std::min(1.0, NaN) hands the NaN straight to asin, which would otherwise
        // report a plausible-looking 20,000 km for an invalid position.
        return std::numeric_limits<double>::quiet_NaN();
    }
    return 2.0 * kMeanEarthRadius * std::asin(std::min(1.0, std::sqrt(h)));
}

double initialBearingDeg(const LatLon& from, const LatLon& to) {
    const double lat1 = from.lat * kDegToRad;
    const double lat2 = to.lat * kDegToRad;
    const double dLon = (to.lon - from.lon) * kDegToRad;
    const double y = std::sin(dLon) * std::cos(lat2);
    const double x = std::cos(lat1) * std::sin(lat2) -
                     std::sin(lat1) * std::cos(lat2) * std::cos(dLon);
    return normalizeHeadingDeg(std::atan2(y, x) * kRadToDeg);
}

Vec2 enuFromLatLon(const LatLon& reference, const LatLon& point) {
    const Ecef ref = toEcef(reference.lat, reference.lon, 0.0);
    const Ecef pos = toEcef(point.lat, point.lon, 0.0);
    const double dx = pos.x - ref.x;
    const double dy = pos.y - ref.y;
    const double dz = pos.z - ref.z;
    const double lat = reference.lat * kDegToRad;
    const double lon = reference.lon * kDegToRad;
    const double sinLat = std::sin(lat);
    const double cosLat = std::cos(lat);
    const double sinLon = std::sin(lon);
    const double cosLon = std::cos(lon);
    return {
        -sinLon * dx + cosLon * dy,
        -sinLat * cosLon * dx - sinLat * sinLon * dy + cosLat * dz,
    };
}

LatLon latLonFromEnu(const LatLon& reference, const Vec2& enu) {
    const Ecef ref = toEcef(reference.lat, reference.lon, 0.0);
    const double lat = reference.lat * kDegToRad;
    const double lon = reference.lon * kDegToRad;
    const double sinLat = std::sin(lat);
    const double cosLat = std::cos(lat);
    const double sinLon = std::sin(lon);
    const double cosLon = std::cos(lon);
    const double dx = -sinLon * enu.x - sinLat * cosLon * enu.y;
    const double dy = cosLon * enu.x - sinLat * sinLon * enu.y;
    const double dz = cosLat * enu.y;
    return fromEcef({ref.x + dx, ref.y + dy, ref.z + dz});
}

double normalizeHeadingDeg(double heading) {
    double result = std::fmod(heading, 360.0);
    if (result < 0.0) {
        result += 360.0;
    }
    // fmod of an exact multiple yields -0.0, and adding 360.0 to a value a few
    // femtodegrees below zero rounds up to exactly 360.0; the range is [0, 360).
    if (result == 0.0 || result >= 360.0) {
        return 0.0;
    }
    return result;
}

double headingDifferenceDeg(double bearing, double heading) {
    double diff = normalizeHeadingDeg(bearing) - normalizeHeadingDeg(heading);
    if (diff > 180.0) {
        diff -= 360.0;
    } else if (diff < -180.0) {
        diff += 360.0;
    }
    return diff;
}

}  // namespace chartnav::geo
