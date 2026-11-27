#pragma once

#include "core/Types.h"

namespace chartnav::geo {

// Great-circle distance and initial true bearing. Adequate for airport-scale
// UI distances and route summaries; the navigation math itself uses a local
// ENU frame to avoid repeated trigonometric work.
double distanceMeters(const LatLon& a, const LatLon& b);
double initialBearingDeg(const LatLon& from, const LatLon& to);

// Converts between WGS-84 geodetic coordinates and a local east/north/up frame.
// The reference altitude is assumed to be sea level; for airport operations the
// resulting horizontal error is negligible.
Vec2 enuFromLatLon(const LatLon& reference, const LatLon& point);
LatLon latLonFromEnu(const LatLon& reference, const Vec2& enu);

double normalizeHeadingDeg(double heading);
// Signed shortest turn from heading to bearing, in [-180, 180].
double headingDifferenceDeg(double bearing, double heading);

double earthRadiusAt(double latitudeDeg);

}  // namespace chartnav::geo
