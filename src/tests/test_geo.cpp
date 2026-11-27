#include "tests/TestHarness.h"
#include "tests/Tests.h"

#include "core/Geo.h"

#include <cmath>

using namespace chartnav;

void runGeoTests() {
    const LatLon sfo{37.6213, -122.3790};
    const LatLon oak{37.7213, -122.2207};
    const double distance = geo::distanceMeters(sfo, oak);
    CHECK(distance > 15000.0 && distance < 20000.0);

    const Vec2 offset = geo::enuFromLatLon(sfo, oak);
    CHECK(offset.y > 0.0);
    CHECK(offset.x > 0.0);
    const LatLon roundTrip = geo::latLonFromEnu(sfo, offset);
    CHECK_NEAR(roundTrip.lat, oak.lat, 1e-6);
    CHECK_NEAR(roundTrip.lon, oak.lon, 1e-6);

    CHECK_NEAR(geo::normalizeHeadingDeg(-10.0), 350.0, 1e-9);
    CHECK_NEAR(geo::headingDifferenceDeg(10.0, 350.0), 20.0, 1e-9);
    CHECK_NEAR(geo::headingDifferenceDeg(350.0, 10.0), -20.0, 1e-9);

    // The documented range is [0, 360): fmod hands back -0.0 for exact multiples,
    // and a hair under zero rounds up to exactly 360.0 once 360 is added.
    CHECK(geo::normalizeHeadingDeg(-360.0) == 0.0);
    CHECK(geo::normalizeHeadingDeg(720.0) == 0.0);
    CHECK(geo::normalizeHeadingDeg(-1e-15) < 360.0);
    CHECK(std::signbit(geo::normalizeHeadingDeg(-360.0)) == false);

    // An invalid position must not look like a real 20,000 km separation.
    const double nanDistance = geo::distanceMeters(sfo, LatLon{std::nan(""), 0.0});
    CHECK(std::isnan(nanDistance));

    const Vec2 east{100.0, 0.0};
    const LatLon eastPoint = geo::latLonFromEnu(sfo, east);
    CHECK(eastPoint.lon > sfo.lon);
    CHECK_NEAR(eastPoint.lat, sfo.lat, 1e-8);

    const Vec2 north{0.0, 100.0};
    const LatLon northPoint = geo::latLonFromEnu(sfo, north);
    CHECK(northPoint.lat > sfo.lat);
    CHECK_NEAR(northPoint.lon, sfo.lon, 1e-9);
}
