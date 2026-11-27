#pragma once

#include "core/TelemetryIpc.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

namespace chartnav {

// Samples the aircraft at 10 Hz and sends it to the external web server over
// loopback UDP. No HTTP/HTTPS server, chart library or browser code runs in
// the plugin; everything is hosted and opened from outside the simulator.
class XpService {
public:
    XpService();
    ~XpService();

    XpService(const XpService&) = delete;
    XpService& operator=(const XpService&) = delete;

    // Called from XPluginStart: resolves paths, opens the log and finds
    // datarefs.
    bool start();
    // Called from XPluginEnable/Disable. The telemetry sender and flight loop
    // only run while enabled.
    void enable();
    void disable();
    // Called from XPluginStop.
    void stop();

    void onPlaneLoaded();

private:
    static float flightLoopCallback(float elapsedSinceLast, float elapsedSinceLastFlightLoop,
                                    int counter, void* refcon);

    void refreshDatarefs();
    void registerFlightLoop();
    void unregisterFlightLoop();
    void startTelemetrySender();
    void stopTelemetrySender();
    void sendTelemetry(const AircraftSnapshot& snapshot);
    void tick();

    std::filesystem::path moduleDirectory_;
    std::filesystem::path pluginRoot_;
    std::filesystem::path dataDirectory_;

    void* latitudeRef_ = nullptr;
    void* longitudeRef_ = nullptr;
    void* headingRef_ = nullptr;
    void* speedRef_ = nullptr;
    void* aglRef_ = nullptr;
    void* onGroundRef_ = nullptr;
    bool latitudeIsDouble_ = false;
    bool longitudeIsDouble_ = false;
    bool refsValid_ = false;

    bool enabled_ = false;
    bool flightLoopRegistered_ = false;
    bool telemetryReady_ = false;
    bool wsaStarted_ = false;
    std::uintptr_t telemetrySocket_ = static_cast<std::uintptr_t>(~std::uintptr_t{0});
    int telemetryPort_ = kDefaultTelemetryPort;
    std::uint64_t sequence_ = 0;

    std::chrono::steady_clock::time_point lastPublish_{};
    std::chrono::steady_clock::time_point lastTelemetryError_{};
    std::chrono::steady_clock::time_point lastAirport_{};
    std::chrono::steady_clock::time_point lastFms_{};
    std::string nearestIcao_;
    double nearestDistanceNm_ = 0.0;
    std::string fmsDestination_;
};

}  // namespace chartnav