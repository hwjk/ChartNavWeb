#pragma once

#include "core/AptDat.h"
#include "server/AirportSource.h"

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

namespace chartnav {

class ServerStack;

// Synthetic ZBAD/ZBAA data for `chartnav_serve` so the UI can be exercised
// without X-Plane or a scenery installation.
std::vector<AirportInfo> demoAirports();
std::unique_ptr<IAirportSource> makeDemoAirportSource();

// Flies a slow orbit around ZBAD and publishes 10 Hz snapshots, mirroring what
// the X-Plane plugin sends.
class DemoWorld {
public:
    DemoWorld() = default;
    ~DemoWorld();

    DemoWorld(const DemoWorld&) = delete;
    DemoWorld& operator=(const DemoWorld&) = delete;

    void startFlight(ServerStack& stack);
    void stopFlight();

private:
    std::atomic<bool> stop_{false};
    std::thread flight_;
};

}  // namespace chartnav