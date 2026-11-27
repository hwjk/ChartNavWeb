#include "tests/TestHarness.h"
#include "tests/Tests.h"

#include "core/Calibration.h"
#include "core/ChartLibrary.h"
#include "core/FileUtil.h"
#include "core/Geo.h"

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace chartnav;

namespace {

std::filesystem::path makeTempDir() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    auto path = std::filesystem::temp_directory_path() /
                ("chartnav_test_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
    return path;
}

void writeFile(const std::filesystem::path& path) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << "x";
}

Calibration makeCalibration(const LatLon& anchor, const char* label) {
    std::vector<CalibrationControlPoint> points;
    for (const Vec2 enu : {Vec2{-200.0, -100.0}, Vec2{300.0, -100.0}}) {
        CalibrationControlPoint point;
        point.geo = geo::latLonFromEnu(anchor, enu);
        point.u = 0.5 + enu.x / 1000.0;
        point.v = 0.5 - enu.y / 1000.0;
        point.label = label;
        points.push_back(point);
    }
    Calibration calibration;
    std::string error;
    if (!Calibration::solve(points, 1.4, calibration, error)) {
        return Calibration{};
    }
    return calibration;
}

std::string keyContaining(const ChartLibrary& library, std::string_view needle) {
    for (const ChartEntry& entry : library.entries()) {
        if (entry.key.find(needle) != std::string::npos) {
            return entry.key;
        }
    }
    return {};
}

}  // namespace

void runChartTests() {
    const auto root = makeTempDir();
    writeFile(root / "KSFO" / "TAXI" / "KSFO_TWY_A.png");
    writeFile(root / "KSFO" / "TAXI" / "KSFO_GROUND.pdf");
    writeFile(root / "KSFO" / "SID" / "KSFO_SID_1.pdf");
    writeFile(root / "KSFO" / "STAR" / "KSFO_STAR_2.pdf");
    writeFile(root / "KSFO" / "APP" / "KSFO_ILS_28L.pdf");
    writeFile(root / "KSFO" / "AIRPORT" / "KSFO_10-9.pdf");
    writeFile(root / "KSFO" / "misc" / "KSFO_10-9A.pdf");
    writeFile(root / "KOAK" / "KOAK_TAXI.png");
    writeFile(root / "KSFO" / "random.png");
    writeFile(root / "KSFO" / "unsupported.webp");

    const auto metadata = root / "meta" / "chartmeta.json";
    ChartLibrary library;
    library.setRoot(root);
    library.setMetadataPath(metadata);
    std::string error;
    CHECK(library.loadMetadata(error));
    library.scan();

    // The startup self-check accounts for every file on disk.
    const ChartScanReport& report = library.scanReport();
    CHECK_EQ(report.filesOnDisk, 10u);
    CHECK_EQ(report.charts, 9u);
    CHECK_EQ(report.unsupported, 1u);
    CHECK_EQ(report.withoutIcao, 0u);
    CHECK(!report.rootMissing);
    CHECK_EQ(report.issues.size(), 1u);
    if (!report.issues.empty()) {
        CHECK(report.issues[0].path.find("unsupported.webp") != std::string::npos);
    }

    ChartLibrary missingRoot;
    missingRoot.setRoot(root / "does-not-exist");
    missingRoot.scan();
    CHECK(missingRoot.scanReport().rootMissing);
    CHECK_EQ(missingRoot.scanReport().charts, 0u);

    CHECK_EQ(library.entries().size(), 9u);
    CHECK_EQ(library.count("KSFO", ChartCategory::Taxi), 2u);
    CHECK_EQ(library.count("KSFO", ChartCategory::Departure), 1u);
    CHECK_EQ(library.count("KSFO", ChartCategory::Arrival), 1u);
    CHECK_EQ(library.count("KSFO", ChartCategory::Approach), 1u);
    CHECK_EQ(library.count("KSFO", ChartCategory::Airport), 2u);
    CHECK_EQ(library.count("KSFO", ChartCategory::Other), 1u);
    CHECK_EQ(library.count("KOAK", ChartCategory::Taxi), 1u);

    const auto taxiCharts = library.filtered("KSFO", ChartCategory::Taxi);
    CHECK_EQ(taxiCharts.size(), 2u);
    CHECK(taxiCharts[0]->pdf || taxiCharts[1]->pdf);
    CHECK_EQ(library.filtered("KSFO", std::nullopt).size(), 8u);

    const ChartEntry* chart = nullptr;
    for (const auto& entry : library.entries()) {
        if (entry.key.find("KSFO_TWY_A") != std::string::npos) {
            chart = &entry;
        }
    }
    CHECK(chart != nullptr);
    if (!chart) {
        std::filesystem::remove_all(root);
        return;
    }
    const std::string key = chart->key;
    CHECK_EQ(chart->icao, "KSFO");
    CHECK_EQ(chart->category, ChartCategory::Taxi);
    CHECK(!chart->pdf);

    CHECK(library.setCategory(key, ChartCategory::Other));
    CHECK(library.setAirport(key, "ksea"));
    CHECK_EQ(library.find(key)->icao, "KSEA");

    const LatLon base{37.6213, -122.3790};
    std::vector<CalibrationControlPoint> points;
    for (const Vec2 enu : {Vec2{-200, -100}, Vec2{300, -100}}) {
        CalibrationControlPoint point;
        point.geo = geo::latLonFromEnu(base, enu);
        point.u = 0.5 + enu.x / 1000.0;
        point.v = 0.5 - enu.y / 1000.0;
        point.label = "RWY";
        points.push_back(point);
    }
    Calibration calibration;
    std::string solveError;
    CHECK(Calibration::solve(points, 1.0, calibration, solveError));
    // Only taxi charts keep a calibration; anything else is fitted at open time.
    CHECK(!library.setCalibration(key, calibration));
    CHECK(!library.find(key)->calibration.has_value());
    const std::string groundKey = keyContaining(library, "KSFO_GROUND");
    CHECK(!groundKey.empty());
    CHECK(library.setCalibration(groundKey, calibration));
    CHECK(library.saveMetadata(error));

    ChartLibrary reloaded;
    reloaded.setRoot(root);
    reloaded.setMetadataPath(metadata);
    CHECK(reloaded.loadMetadata(error));
    reloaded.scan();
    const ChartEntry* reloadedChart = reloaded.find(key);
    CHECK(reloadedChart != nullptr);
    if (reloadedChart) {
        CHECK_EQ(reloadedChart->icao, "KSEA");
        CHECK_EQ(reloadedChart->category, ChartCategory::Other);
        CHECK(!reloadedChart->calibration.has_value());
    }
    const ChartEntry* reloadedGround = reloaded.find(groundKey);
    CHECK(reloadedGround != nullptr);
    if (reloadedGround) {
        CHECK(reloadedGround->calibration.has_value());
        CHECK_NEAR(reloadedGround->calibration->rmsMeters, 0.0, 1e-6);
    }

    std::filesystem::remove_all(root);
}

void runChartFolderCalibrationTests() {
    const auto root = makeTempDir();
    writeFile(root / "ZBAD" / "ZBAD_TAXI.png");
    writeFile(root / "ZBAD" / "ZBAD_TAXI2.png");
    writeFile(root / "ZBAD" / "ZBAD_SID_10R.pdf");
    writeFile(root / "ZBAD" / "ZBAD_10-9.pdf");

    const auto metadata = root / "meta" / "chartmeta.json";
    ChartLibrary library;
    library.setRoot(root);
    library.setMetadataPath(metadata);
    std::string error;
    CHECK(library.loadMetadata(error));
    library.scan();

    // A numbered suffix stays in the same category as the plain keyword.
    CHECK_EQ(library.count("ZBAD", ChartCategory::Taxi), 2u);
    CHECK_EQ(library.count("ZBAD", ChartCategory::Departure), 1u);
    CHECK_EQ(library.count("ZBAD", ChartCategory::Airport), 1u);
    CHECK_EQ(library.count("ZBAD", ChartCategory::Other), 0u);

    // Ground-plan classification still includes airport diagrams; the stored
    // calibration and one-per-folder sharing remain taxi-only.
    CHECK(categoryIsGroundPlan(ChartCategory::Taxi));
    CHECK(categoryIsGroundPlan(ChartCategory::Airport));
    CHECK(!categoryIsGroundPlan(ChartCategory::Departure));
    CHECK(categoryStoresCalibration(ChartCategory::Taxi));
    CHECK(!categoryStoresCalibration(ChartCategory::Airport));
    CHECK(!categoryStoresCalibration(ChartCategory::Approach));

    const std::string baseKey = keyContaining(library, "ZBAD_TAXI.png");
    const std::string twinKey = keyContaining(library, "ZBAD_TAXI2.png");
    const std::string sidKey = keyContaining(library, "SID");
    const std::string planKey = keyContaining(library, "10-9");
    CHECK(!baseKey.empty());
    CHECK(!twinKey.empty());
    CHECK(!sidKey.empty());
    CHECK(!planKey.empty());

    const LatLon zbad{31.1979, 121.3363};
    // Only taxi charts can own or receive a folder calibration.
    CHECK(!library.setFolderCalibration(planKey, makeCalibration(zbad, "RWY")));
    CHECK(!library.setFolderCalibration(sidKey, makeCalibration(zbad, "RWY")));
    CHECK(library.setFolderCalibration(baseKey, makeCalibration(zbad, "RWY")));

    // The owner chart reports its own work; other taxi charts in the folder borrow it.
    CHECK(library.find(baseKey)->calibrationSource.empty());
    CHECK_EQ(library.find(twinKey)->calibrationSource, "ZBAD TAXI");
    CHECK(library.find(twinKey)->calibration.has_value());
    CHECK_EQ(library.folderCalibrationSiblings(baseKey), 1u);
    // Airport and procedure charts always auto-fit; they never inherit taxi work.
    CHECK(!library.find(planKey)->calibration.has_value());
    CHECK(library.find(planKey)->calibrationSource.empty());
    CHECK(!library.find(sidKey)->calibration.has_value());
    CHECK_EQ(library.folderCalibrationSiblings(planKey), 0u);
    CHECK(!library.clearFolderCalibration(planKey));

    CHECK(library.saveMetadata(error));
    ChartLibrary reloaded;
    reloaded.setRoot(root);
    reloaded.setMetadataPath(metadata);
    CHECK(reloaded.loadMetadata(error));
    reloaded.scan();
    CHECK(reloaded.find(twinKey)->calibration.has_value());
    CHECK_EQ(reloaded.find(twinKey)->calibrationSource, "ZBAD TAXI");
    CHECK(reloaded.find(twinKey)->calibration->points[0].label == "RWY");
    CHECK(!reloaded.find(sidKey)->calibration.has_value());
    CHECK(!reloaded.find(planKey)->calibration.has_value());

    // A chart calibrated on its own keeps that fit instead of the folder's.
    CHECK(library.setCalibration(twinKey, makeCalibration({31.2, 121.34}, "SELF")));
    CHECK(library.find(twinKey)->calibrationSource.empty());
    CHECK(library.find(twinKey)->calibration->points[0].label == "SELF");
    CHECK_EQ(library.folderCalibrationSiblings(baseKey), 0u);
    CHECK(library.saveMetadata(error));

    ChartLibrary afterOverride;
    afterOverride.setRoot(root);
    afterOverride.setMetadataPath(metadata);
    CHECK(afterOverride.loadMetadata(error));
    afterOverride.scan();
    CHECK_EQ(afterOverride.find(twinKey)->calibration->points[0].label, "SELF");
    CHECK(afterOverride.find(twinKey)->calibrationSource.empty());
    // The folder record still serves the taxi chart that owns it.
    CHECK(afterOverride.find(baseKey)->calibration.has_value());
    CHECK(!afterOverride.find(planKey)->calibration.has_value());

    // Dropping the folder record leaves only the chart that fitted itself.
    CHECK(library.clearFolderCalibration(baseKey));
    CHECK(!library.find(planKey)->calibration.has_value());
    CHECK(!library.find(baseKey)->calibration.has_value());
    CHECK_EQ(library.find(twinKey)->calibration->points[0].label, "SELF");
    CHECK(library.find(twinKey)->calibrationSource.empty());

    // An older build could leave a per-chart fit on a non-taxi chart; it must be
    // ignored on load and dropped on the next save.
    {
        std::ofstream legacy(metadata, std::ios::binary);
        legacy << "{\"version\":2,\"charts\":{\"" << planKey
               << "\":{\"category\":\"airport\",\"calibration\":{\"image_aspect\":1.4,"
                  "\"points\":[{\"u\":0.2,\"v\":0.2,\"lat\":31.19,\"lon\":121.33,\"label\":\"A\"},"
                  "{\"u\":0.8,\"v\":0.8,\"lat\":31.2,\"lon\":121.34,\"label\":\"B\"}]}}},"
                  "\"folders\":{}}";
    }
    ChartLibrary legacyLoad;
    legacyLoad.setRoot(root);
    legacyLoad.setMetadataPath(metadata);
    CHECK(legacyLoad.loadMetadata(error));
    legacyLoad.scan();
    CHECK(!legacyLoad.find(planKey)->calibration.has_value());
    CHECK(legacyLoad.saveMetadata(error));
    ChartLibrary legacyReload;
    legacyReload.setRoot(root);
    legacyReload.setMetadataPath(metadata);
    CHECK(legacyReload.loadMetadata(error));
    legacyReload.scan();
    CHECK(!legacyReload.find(planKey)->calibration.has_value());

    std::filesystem::remove_all(root);
}
