#pragma once

#include "server/Telemetry.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace chartnav {

// Listens on 127.0.0.1 for the fixed-size snapshots the X-Plane plugin sends,
// and republishes them on the TelemetryHub used by the browser. Loopback-only
// binding means telemetry never leaves the machine.
class TelemetryReceiver {
public:
    TelemetryReceiver() = default;
    ~TelemetryReceiver();

    TelemetryReceiver(const TelemetryReceiver&) = delete;
    TelemetryReceiver& operator=(const TelemetryReceiver&) = delete;

    bool start(std::uint16_t port, TelemetryHub& hub, std::string& error);
    void stop();
    bool running() const { return running_.load(std::memory_order_relaxed); }

private:
    void loop();

    TelemetryHub* hub_ = nullptr;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::uintptr_t socket_ = static_cast<std::uintptr_t>(~std::uintptr_t{0});
    std::uint16_t port_ = 0;
    bool wsaStarted_ = false;
};

}  // namespace chartnav