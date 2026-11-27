#include "demo/DemoWorld.h"

#include "core/FileUtil.h"
#include "server/ServerStack.h"

#include <chrono>
#include <cmath>

namespace chartnav {
namespace {

double wrapHeading(double degrees) {
    degrees = std::fmod(degrees, 360.0);
    return degrees < 0.0 ? degrees + 360.0 : degrees;
}

int addGrid(AirportInfo& airport, LatLon southWest, int rows, int columns, double latStep,
            double lonStep, const std::string& prefix, int firstId) {
    int nextId = firstId;
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            TaxiNode node;
            node.id = nextId++;
            node.position = {southWest.lat + row * latStep, southWest.lon + column * lonStep};
            if (column == 0) {
                node.name = prefix + std::to_string(row + 1);
            }
            airport.taxiNodes.push_back(std::move(node));
        }
    }
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            const int id = firstId + row * columns + column;
            if (column + 1 < columns) {
                TaxiEdge edge;
                edge.from = id;
                edge.to = id + 1;
                edge.name = prefix + std::to_string(row + 1);
                airport.taxiEdges.push_back(std::move(edge));
            }
            if (row + 1 < rows) {
                TaxiEdge edge;
                edge.from = id;
                edge.to = id + columns;
                edge.name = prefix + std::to_string(column + 1);
                airport.taxiEdges.push_back(std::move(edge));
            }
        }
    }
    return nextId;
}

AirportInfo buildZbad() {
    AirportInfo airport;
    airport.id = "ZBAD";
    airport.icao = "ZBAD";
    airport.name = "Beijing Daxing International";
    airport.elevationFt = 98.0;
    airport.datum = {39.5098, 116.4106};
    airport.hasDatum = true;

    struct RunwaySpec {
        const char* a;
        LatLon pa;
        const char* b;
        LatLon pb;
        double width;
    };
    const RunwaySpec specs[] = {
        {"01", {39.4750, 116.4010}, "19", {39.5050, 116.4080}, 60.0},
        {"35R", {39.4700, 116.4260}, "17L", {39.4980, 116.4350}, 60.0},
        {"35L", {39.4750, 116.3880}, "17R", {39.5030, 116.3960}, 45.0},
    };
    for (const auto& spec : specs) {
        Runway runway;
        runway.widthM = spec.width;
        runway.ends[0] = {spec.a, spec.pa};
        runway.ends[1] = {spec.b, spec.pb};
        airport.runways.push_back(std::move(runway));
    }

    addGrid(airport, {39.4765, 116.3940}, 8, 10, 0.0038, 0.0044, "T", 100);
    const LatLon gateBase{39.4825, 116.4090};
    for (int i = 0; i < 8; ++i) {
        Gate gate;
        gate.name = std::to_string(101 + i);
        gate.type = "gate";
        gate.position = {gateBase.lat + (i % 2) * 0.0012, gateBase.lon + (i / 2) * 0.0022};
        airport.gates.push_back(std::move(gate));
    }
    Helipad pad;
    pad.id = "H1";
    pad.position = {39.4870, 116.4200};
    pad.heading = 0.0;
    pad.lengthM = 30.0;
    pad.widthM = 30.0;
    airport.helipads.push_back(std::move(pad));
    return airport;
}

AirportInfo buildZbaa() {
    AirportInfo airport;
    airport.id = "ZBAA";
    airport.icao = "ZBAA";
    airport.name = "Beijing Capital International";
    airport.elevationFt = 116.0;
    airport.datum = {40.0801, 116.5846};
    airport.hasDatum = true;

    struct RunwaySpec {
        const char* a;
        LatLon pa;
        const char* b;
        LatLon pb;
        double width;
    };
    const RunwaySpec specs[] = {
        {"36R", {40.0550, 116.5700}, "18L", {40.0900, 116.5760}, 60.0},
        {"36L", {40.0550, 116.6000}, "18R", {40.0900, 116.6060}, 60.0},
        {"01", {40.0640, 116.5920}, "19", {40.0880, 116.5960}, 45.0},
    };
    for (const auto& spec : specs) {
        Runway runway;
        runway.widthM = spec.width;
        runway.ends[0] = {spec.a, spec.pa};
        runway.ends[1] = {spec.b, spec.pb};
        airport.runways.push_back(std::move(runway));
    }

    addGrid(airport, {40.0620, 116.5620}, 6, 9, 0.0040, 0.0048, "A", 200);
    const LatLon gateBase{40.0740, 116.5830};
    for (int i = 0; i < 6; ++i) {
        Gate gate;
        gate.name = std::to_string(201 + i);
        gate.type = "gate";
        gate.position = {gateBase.lat, gateBase.lon + i * 0.0018};
        airport.gates.push_back(std::move(gate));
    }
    return airport;
}

class DemoAirportSource final : public IAirportSource {
public:
    DemoAirportSource() {
        for (auto& airport : demoAirports()) {
            airports_.push_back(std::make_shared<const AirportInfo>(std::move(airport)));
        }
    }

    bool ready() const override { return true; }
    std::string status() const override { return "演示机场数据 (ZBAD / ZBAA)"; }

    std::shared_ptr<const AirportInfo> get(std::string_view icao,
                                           std::string& error) override {
        const std::string key = fsutil::toUpperAscii(fsutil::trim(icao));
        for (const auto& airport : airports_) {
            if (airport->icao == key) {
                return airport;
            }
        }
        error = "apt.dat 中未找到机场 " + key;
        return nullptr;
    }

    std::size_t count() const override { return airports_.size(); }

private:
    std::vector<std::shared_ptr<const AirportInfo>> airports_;
};

}  // namespace

std::vector<AirportInfo> demoAirports() {
    std::vector<AirportInfo> airports;
    airports.push_back(buildZbad());
    airports.push_back(buildZbaa());
    return airports;
}

std::unique_ptr<IAirportSource> makeDemoAirportSource() {
    return std::make_unique<DemoAirportSource>();
}

DemoWorld::~DemoWorld() {
    stopFlight();
}

void DemoWorld::startFlight(ServerStack& stack) {
    if (flight_.joinable()) {
        return;
    }
    stop_.store(false);
    flight_ = std::thread([this, &stack] {
        using clock = std::chrono::steady_clock;
        const auto started = clock::now();
        constexpr double kCenterLat = 39.5098;
        constexpr double kCenterLon = 116.4106;
        constexpr double kRadiusNm = 1.2;
        constexpr double kDegToRadLocal = 3.14159265358979323846 / 180.0;
        const double lonScale = 1.0 / std::cos(kCenterLat * kDegToRadLocal);
        while (!stop_.load(std::memory_order_relaxed)) {
            const double seconds =
                std::chrono::duration<double>(clock::now() - started).count();
            const double angle = seconds * 0.12;
            AircraftSnapshot snapshot;
            snapshot.valid = true;
            snapshot.latitude = kCenterLat + (kRadiusNm / 60.0) * std::cos(angle);
            snapshot.longitude =
                kCenterLon + (kRadiusNm / 60.0) * std::sin(angle) * lonScale;
            const double bearing = std::atan2(std::cos(angle), -std::sin(angle)) * 180.0 /
                                   3.14159265358979323846;
            snapshot.headingTrueDeg = static_cast<float>(wrapHeading(bearing));
            snapshot.groundspeedMps = 58.0f;
            snapshot.aglFeet = 2400.0f;
            snapshot.onGround = false;
            snapshot.nearestIcao = "ZBAD";
            snapshot.nearestDistanceNm = kRadiusNm;
            snapshot.fmsDestination = "ZBAA";
            stack.publishAircraft(snapshot);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });
}

void DemoWorld::stopFlight() {
    stop_.store(true, std::memory_order_relaxed);
    if (flight_.joinable()) {
        flight_.join();
    }
}

}  // namespace chartnav