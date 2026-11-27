#include "tests/TestHarness.h"
#include "tests/Tests.h"

#include "core/Calibration.h"
#include "core/Geo.h"

using namespace chartnav;

void runCalibrationTests() {
    const LatLon anchor{37.6213, -122.3790};
    std::vector<CalibrationControlPoint> points;
    const Vec2 samples[] = {{-400.0, -300.0}, {500.0, -250.0}, {350.0, 600.0}, {-300.0, 500.0}};
    for (const Vec2& enu : samples) {
        CalibrationControlPoint point;
        point.geo = geo::latLonFromEnu(anchor, enu);
        point.u = 0.5 + enu.x / 1200.0;
        point.v = 0.5 - enu.y / 1200.0;
        point.label = "P";
        points.push_back(point);
    }

    Calibration calibration;
    std::string error;
    CHECK(Calibration::solve(points, 1.0, calibration, error));
    CHECK(error.empty());
    CHECK(calibration.usable());
    CHECK_NEAR(calibration.m[0], 1.0 / 1200.0, 1e-7);
    CHECK_NEAR(calibration.m[1], 0.0, 1e-7);
    CHECK_NEAR(calibration.m[2], 0.5 - 400.0 / 1200.0, 1e-7);
    CHECK_NEAR(calibration.m[3], 0.0, 1e-7);
    CHECK_NEAR(calibration.m[4], -1.0 / 1200.0, 1e-7);
    CHECK_NEAR(calibration.m[5], 0.5 + 300.0 / 1200.0, 1e-7);
    CHECK_NEAR(calibration.rmsMeters, 0.0, 0.01);

    const Vec2 uv = calibration.uvFromLatLon(geo::latLonFromEnu(anchor, {100.0, 200.0})).value();
    CHECK_NEAR(uv.x, 0.5 + 100.0 / 1200.0, 1e-6);
    CHECK_NEAR(uv.y, 0.5 - 200.0 / 1200.0, 1e-6);

    const LatLon restored = calibration.latLonFromUv(uv.x, uv.y).value();
    const Vec2 enu = geo::enuFromLatLon(anchor, restored);
    CHECK_NEAR(enu.x, 100.0, 1e-5);
    CHECK_NEAR(enu.y, 200.0, 1e-5);

    std::vector<CalibrationControlPoint> collinear;
    for (int i = 0; i < 4; ++i) {
        CalibrationControlPoint point;
        point.geo = geo::latLonFromEnu(anchor, {100.0 * i, 100.0 * i});
        point.u = 0.2 + 0.1 * i;
        point.v = 0.7 - 0.1 * i;
        point.label = "C";
        collinear.push_back(point);
    }
    Calibration bad;
    CHECK(!Calibration::solve(collinear, 1.0, bad, error));
    CHECK(!error.empty());

    // A near-collinear set is worse than a useless one: the fit still passes
    // exactly through every control point, so the reported RMS is 0.00 m, while
    // the implied rotation is off by degrees and extrapolates kilometres away.
    std::vector<CalibrationControlPoint> nearlyCollinear;
    for (const Vec2& sampleEnu : {Vec2{0.0, 0.0}, Vec2{1200.0, 0.0}, Vec2{600.0, 1.0}}) {
        CalibrationControlPoint point;
        point.geo = geo::latLonFromEnu(anchor, sampleEnu);
        point.u = 0.1 + sampleEnu.x / 12000.0;
        point.v = 0.5 - sampleEnu.y / 12000.0;
        point.label = "N";
        nearlyCollinear.push_back(point);
    }
    Calibration degenerate;
    CHECK(!Calibration::solve(nearlyCollinear, 1.0, degenerate, error));
    CHECK(!error.empty());

    // The same baseline with a realistic lateral spread is accepted and predicts
    // the fourth corner sensibly instead of throwing it across the airfield.
    nearlyCollinear[2].geo = geo::latLonFromEnu(anchor, Vec2{600.0, 200.0});
    nearlyCollinear[2].v = 0.5 - 200.0 / 12000.0;
    CHECK(Calibration::solve(nearlyCollinear, 1.0, degenerate, error));
    CHECK(degenerate.usable());
    const Vec2 predicted =
        degenerate.uvFromLatLon(geo::latLonFromEnu(anchor, Vec2{900.0, 100.0})).value();
    CHECK_NEAR(predicted.x, 0.1 + 900.0 / 12000.0, 0.002);
    CHECK_NEAR(predicted.y, 0.5 - 100.0 / 12000.0, 0.002);

    std::vector<CalibrationControlPoint> two(points.begin(), points.begin() + 2);
    Calibration quick;
    CHECK(Calibration::solve(two, 1.0, quick, error));
    CHECK(quick.usable());
    CHECK(quick.quickSimilarity());
    CHECK_NEAR(quick.m[0], 1.0 / 1200.0, 1e-7);
    CHECK_NEAR(quick.m[1], 0.0, 1e-7);
    CHECK_NEAR(quick.m[3], 0.0, 1e-7);
    CHECK_NEAR(quick.m[4], -1.0 / 1200.0, 1e-7);
    const auto third = quick.uvFromLatLon(points[2].geo).value();
    CHECK_NEAR(third.x, points[2].u, 1e-6);
    CHECK_NEAR(third.y, points[2].v, 1e-6);

    const double a = 0.0008;
    const double b = 0.0006;
    const double tx = 0.2;
    const double ty = 0.7;
    std::vector<CalibrationControlPoint> rotated;
    for (const Vec2 sampleEnu :
         {Vec2{-500.0, 200.0}, Vec2{700.0, -300.0}, Vec2{200.0, 450.0}}) {
        CalibrationControlPoint point;
        point.geo = geo::latLonFromEnu(anchor, sampleEnu);
        point.u = tx + a * sampleEnu.x + b * sampleEnu.y;
        point.v = ty + b * sampleEnu.x - a * sampleEnu.y;
        point.label = "R";
        rotated.push_back(point);
    }
    std::vector<CalibrationControlPoint> rotatedTwo(rotated.begin(), rotated.begin() + 2);
    Calibration rotatedQuick;
    CHECK(Calibration::solve(rotatedTwo, 1.0, rotatedQuick, error));
    CHECK(rotatedQuick.quickSimilarity());
    CHECK_NEAR(rotatedQuick.m[0], a, 1e-7);
    CHECK_NEAR(rotatedQuick.m[1], b, 1e-7);
    CHECK_NEAR(rotatedQuick.m[3], b, 1e-7);
    CHECK_NEAR(rotatedQuick.m[4], -a, 1e-7);
    const auto rotatedThird = rotatedQuick.uvFromLatLon(rotated[2].geo).value();
    CHECK_NEAR(rotatedThird.x, rotated[2].u, 1e-6);
    CHECK_NEAR(rotatedThird.y, rotated[2].v, 1e-6);

    // Non-square image: normalized v has a different metric scale than u.
    const double uScale = 0.0005;
    const double imageAspect = 2.0;
    std::vector<CalibrationControlPoint> aspectPoints;
    for (const Vec2 sampleEnu :
         {Vec2{-300.0, 150.0}, Vec2{900.0, -350.0}, Vec2{150.0, 500.0}}) {
        CalibrationControlPoint point;
        point.geo = geo::latLonFromEnu(anchor, sampleEnu);
        point.u = 0.3 + uScale * sampleEnu.x;
        point.v = 0.8 - imageAspect * uScale * sampleEnu.y;
        point.label = "A";
        aspectPoints.push_back(point);
    }
    std::vector<CalibrationControlPoint> aspectTwo(aspectPoints.begin(),
                                                   aspectPoints.begin() + 2);
    Calibration aspectQuick;
    CHECK(Calibration::solve(aspectTwo, imageAspect, aspectQuick, error));
    CHECK_NEAR(aspectQuick.m[0], uScale, 1e-7);
    CHECK_NEAR(aspectQuick.m[1], 0.0, 1e-7);
    CHECK_NEAR(aspectQuick.m[3], 0.0, 1e-7);
    CHECK_NEAR(aspectQuick.m[4], -imageAspect * uScale, 1e-7);
    CHECK_NEAR(aspectQuick.imageAspect, imageAspect, 1e-12);
    const auto aspectThird = aspectQuick.uvFromLatLon(aspectPoints[2].geo).value();
    CHECK_NEAR(aspectThird.x, aspectPoints[2].u, 1e-6);
    CHECK_NEAR(aspectThird.y, aspectPoints[2].v, 1e-6);

    std::vector<CalibrationControlPoint> tooFew(points.begin(), points.begin() + 1);
    CHECK(!Calibration::solve(tooFew, 1.0, bad, error));
}
