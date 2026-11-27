#include "plugin/XpService.h"

#include "core/FileUtil.h"
#include "core/Geo.h"
#include "core/Types.h"
#include "server/Log.h"

#include <winsock2.h>

#include "XPLMDataAccess.h"
#include "XPLMNavigation.h"
#include "XPLMProcessing.h"

#include <windows.h>

#include <cmath>
#include <vector>

namespace chartnav {
namespace {

void moduleAnchor() {}

std::filesystem::path moduleDirectory() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&moduleAnchor), &module)) {
        return std::filesystem::current_path();
    }
    std::vector<wchar_t> path(32768);
    const DWORD length =
        GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(path.data(), path.data() + length).parent_path();
}

std::string navId(XPLMNavRef ref) {
    char id[64] = {};
    XPLMGetNavAidInfo(ref, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, id, nullptr,
                      nullptr);
    return fsutil::toUpperAscii(fsutil::trim(id));
}

}  // namespace

XpService::XpService() = default;

XpService::~XpService() {
    stop();
}

bool XpService::start() {
    moduleDirectory_ = moduleDirectory();
    pluginRoot_ = moduleDirectory_.parent_path();
    dataDirectory_ = pluginRoot_ / "Data";

    logInit(dataDirectory_ / "ChartNavGround.log");
    logBanner("ChartNav Web plugin " CHARTNAV_VERSION " (X-Plane 11.20+ / 12)");
    logInfo("Module %s", fsutil::pathToUtf8(moduleDirectory_).c_str());
    logInfo("Plugin root %s", fsutil::pathToUtf8(pluginRoot_).c_str());
    telemetryPort_ = loadTelemetryPort(dataDirectory_);
    logInfo("Telemetry only: plugin sends udp://127.0.0.1:%d, no web server runs inside "
            "X-Plane",
            telemetryPort_);

    refreshDatarefs();
    return true;
}

void XpService::enable() {
    if (enabled_) {
        return;
    }
    refreshDatarefs();
    startTelemetrySender();
    if (!telemetryReady_) {
        logError("Telemetry sender unavailable; plugin stays idle");
        return;
    }
    registerFlightLoop();
    enabled_ = true;
    sendTelemetry(AircraftSnapshot{});
}

void XpService::disable() {
    if (!enabled_) {
        return;
    }
    unregisterFlightLoop();
    stopTelemetrySender();
    enabled_ = false;
}

void XpService::stop() {
    disable();
}

void XpService::onPlaneLoaded() {
    refreshDatarefs();
    lastPublish_ = {};  // publish the next flight loop tick immediately
}

void XpService::refreshDatarefs() {
    latitudeRef_ = XPLMFindDataRef("sim/flightmodel/position/latitude");
    longitudeRef_ = XPLMFindDataRef("sim/flightmodel/position/longitude");
    headingRef_ = XPLMFindDataRef("sim/flightmodel/position/true_psi");
    speedRef_ = XPLMFindDataRef("sim/flightmodel/position/groundspeed");
    aglRef_ = XPLMFindDataRef("sim/flightmodel/position/y_agl");
    onGroundRef_ = XPLMFindDataRef("sim/flightmodel/failures/onground_any");
    refsValid_ = latitudeRef_ && longitudeRef_ && headingRef_ && speedRef_ && aglRef_ &&
                 onGroundRef_;
    if (!refsValid_) {
        logWarn("Aircraft datarefs are unavailable; position updates are paused");
        return;
    }
    latitudeIsDouble_ = (XPLMGetDataRefTypes(latitudeRef_) & xplmType_Double) != 0;
    longitudeIsDouble_ = (XPLMGetDataRefTypes(longitudeRef_) & xplmType_Double) != 0;
}

void XpService::startTelemetrySender() {
    if (telemetryReady_) {
        return;
    }
    WSADATA wsa{};
    const int startup = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (startup != 0) {
        logError("Winsock init failed: %d", startup);
        return;
    }
    wsaStarted_ = true;
    const SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        logError("Telemetry socket failed: %d", WSAGetLastError());
        WSACleanup();
        wsaStarted_ = false;
        return;
    }
    telemetrySocket_ = static_cast<std::uintptr_t>(sock);
    telemetryReady_ = true;
    sequence_ = 0;
    lastTelemetryError_ = {};
    logInfo("Telemetry sender ready: udp://127.0.0.1:%d (external server: "
            "tools/chartnav_serve.exe)",
            telemetryPort_);
}

void XpService::stopTelemetrySender() {
    if (telemetryReady_) {
        closesocket(static_cast<SOCKET>(telemetrySocket_));
        telemetrySocket_ = static_cast<std::uintptr_t>(~std::uintptr_t{0});
        telemetryReady_ = false;
        logInfo("Telemetry sender stopped");
    }
    if (wsaStarted_) {
        WSACleanup();
        wsaStarted_ = false;
    }
}

void XpService::sendTelemetry(const AircraftSnapshot& snapshot) {
    if (!telemetryReady_) {
        return;
    }

    TelemetryPacket packet{};
    packet.valid = snapshot.valid ? 1 : 0;
    packet.onGround = snapshot.onGround ? 1 : 0;
    packet.latitude = snapshot.latitude;
    packet.longitude = snapshot.longitude;
    packet.headingTrueDeg = snapshot.headingTrueDeg;
    packet.groundspeedMps = snapshot.groundspeedMps;
    packet.aglFeet = snapshot.aglFeet;
    packet.nearestDistanceNm = static_cast<float>(snapshot.nearestDistanceNm);
    setTelemetryIcao(packet.nearestIcao, snapshot.nearestIcao);
    setTelemetryIcao(packet.fmsDestination, snapshot.fmsDestination);
    packet.sequence = ++sequence_;

    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(static_cast<u_short>(telemetryPort_));
    target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int sent =
        sendto(static_cast<SOCKET>(telemetrySocket_), reinterpret_cast<const char*>(&packet),
               static_cast<int>(sizeof(packet)), 0,
               reinterpret_cast<const sockaddr*>(&target), static_cast<int>(sizeof(target)));
    if (sent == SOCKET_ERROR) {
        const auto now = std::chrono::steady_clock::now();
        if (lastTelemetryError_.time_since_epoch().count() == 0 ||
            now - lastTelemetryError_ >= std::chrono::seconds(30)) {
            lastTelemetryError_ = now;
            logWarn("Telemetry send failed (Winsock error %d); is tools/chartnav_serve.exe "
                    "running?",
                    WSAGetLastError());
        }
    }
}

void XpService::registerFlightLoop() {
    if (flightLoopRegistered_) {
        return;
    }
    XPLMRegisterFlightLoopCallback(flightLoopCallback, 0.1f, this);
    flightLoopRegistered_ = true;
}

void XpService::unregisterFlightLoop() {
    if (!flightLoopRegistered_) {
        return;
    }
    XPLMUnregisterFlightLoopCallback(flightLoopCallback, this);
    flightLoopRegistered_ = false;
}

void XpService::tick() {
    const auto now = std::chrono::steady_clock::now();
    if (now - lastPublish_ < std::chrono::milliseconds(100)) {
        return;
    }
    lastPublish_ = now;

    AircraftSnapshot snapshot;
    if (refsValid_) {
        snapshot.latitude = latitudeIsDouble_ ? XPLMGetDatad(latitudeRef_)
                                              : XPLMGetDataf(latitudeRef_);
        snapshot.longitude = longitudeIsDouble_ ? XPLMGetDatad(longitudeRef_)
                                                : XPLMGetDataf(longitudeRef_);
        snapshot.headingTrueDeg = XPLMGetDataf(headingRef_);
        snapshot.groundspeedMps = XPLMGetDataf(speedRef_);
        snapshot.aglFeet = XPLMGetDataf(aglRef_) * 3.280839895f;
        snapshot.onGround = XPLMGetDatai(onGroundRef_) != 0;
        snapshot.valid = std::isfinite(snapshot.latitude) &&
                         std::isfinite(snapshot.longitude) &&
                         std::abs(snapshot.latitude) <= 90.0 &&
                         std::abs(snapshot.longitude) <= 180.0 &&
                         (std::abs(snapshot.latitude) > 1e-7 ||
                          std::abs(snapshot.longitude) > 1e-7);
    }

    if (snapshot.valid && now - lastAirport_ >= std::chrono::seconds(1)) {
        lastAirport_ = now;
        float lat = static_cast<float>(snapshot.latitude);
        float lon = static_cast<float>(snapshot.longitude);
        const XPLMNavRef ref =
            XPLMFindNavAid(nullptr, nullptr, &lat, &lon, nullptr, xplm_Nav_Airport);
        nearestIcao_.clear();
        nearestDistanceNm_ = 0.0;
        if (ref != XPLM_NAV_NOT_FOUND) {
            float navLat = 0.0f;
            float navLon = 0.0f;
            XPLMGetNavAidInfo(ref, nullptr, &navLat, &navLon, nullptr, nullptr, nullptr,
                              nullptr, nullptr, nullptr);
            const double distanceNm =
                geo::distanceMeters({snapshot.latitude, snapshot.longitude},
                                    {navLat, navLon}) /
                kMetersPerNm;
            const std::string icao = navId(ref);
            if (distanceNm <= 30.0 && !icao.empty()) {
                nearestIcao_ = icao;
                nearestDistanceNm_ = distanceNm;
            }
        }
    }

    if (now - lastFms_ >= std::chrono::seconds(2)) {
        lastFms_ = now;
        fmsDestination_.clear();
        const XPLMNavRef gps = XPLMGetGPSDestination();
        if (gps != XPLM_NAV_NOT_FOUND &&
            XPLMGetGPSDestinationType() == xplm_Nav_Airport) {
            fmsDestination_ = navId(gps);
        }
        if (fmsDestination_.empty()) {
            const int count = XPLMCountFMSEntries();
            for (int index = count - 1; index >= 0; --index) {
                XPLMNavType type = xplm_Nav_Unknown;
                char id[64] = {};
                XPLMGetFMSEntryInfo(index, &type, id, nullptr, nullptr, nullptr, nullptr);
                if ((type & xplm_Nav_Airport) == 0) {
                    continue;
                }
                const std::string candidate = fsutil::toUpperAscii(fsutil::trim(id));
                if (!candidate.empty()) {
                    fmsDestination_ = candidate;
                    break;
                }
            }
        }
    }

    snapshot.nearestIcao = nearestIcao_;
    snapshot.nearestDistanceNm = nearestDistanceNm_;
    snapshot.fmsDestination = fmsDestination_;
    sendTelemetry(snapshot);
}

float XpService::flightLoopCallback(float elapsedSinceLast, float elapsedSinceLastFlightLoop,
                                    int counter, void* refcon) {
    (void)elapsedSinceLast;
    (void)elapsedSinceLastFlightLoop;
    (void)counter;
    auto* service = static_cast<XpService*>(refcon);
    if (service) {
        try {
            service->tick();
        } catch (const std::exception& ex) {
            logError("Exception in flight loop: %s", ex.what());
        } catch (...) {
            logError("Unhandled exception in flight loop");
        }
    }
    return 0.1f;
}

}  // namespace chartnav