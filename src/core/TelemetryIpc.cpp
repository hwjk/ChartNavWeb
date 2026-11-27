#include "core/TelemetryIpc.h"

#include "core/JsonFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <system_error>

namespace chartnav {

void setTelemetryIcao(char (&field)[8], const std::string& value) {
    std::fill(std::begin(field), std::end(field), '\0');
    const std::size_t count = std::min<std::size_t>(value.size(), sizeof(field) - 1);
    std::copy_n(value.data(), count, field);
}

std::string telemetryIcao(const char (&field)[8]) {
    std::string out;
    for (char ch : field) {
        if (ch == '\0') {
            break;
        }
        const unsigned char value = static_cast<unsigned char>(ch);
        if (value >= 0x20 && value < 0x7F) {
            out.push_back(ch);
        }
    }
    return out;
}

bool telemetryPacketToSnapshot(const TelemetryPacket& packet, AircraftSnapshot& snapshot) {
    if (packet.magic != kTelemetryMagic || packet.version != kTelemetryVersion ||
        packet.packetBytes != sizeof(TelemetryPacket)) {
        return false;
    }

    snapshot = AircraftSnapshot{};
    snapshot.latitude = packet.latitude;
    snapshot.longitude = packet.longitude;
    snapshot.headingTrueDeg =
        std::isfinite(packet.headingTrueDeg) ? packet.headingTrueDeg : 0.0f;
    snapshot.groundspeedMps =
        std::isfinite(packet.groundspeedMps) ? packet.groundspeedMps : 0.0f;
    snapshot.aglFeet = std::isfinite(packet.aglFeet) ? packet.aglFeet : 0.0f;
    snapshot.onGround = packet.onGround != 0;
    snapshot.nearestIcao = telemetryIcao(packet.nearestIcao);
    snapshot.nearestDistanceNm =
        std::isfinite(packet.nearestDistanceNm) && packet.nearestDistanceNm >= 0.0f
            ? packet.nearestDistanceNm
            : 0.0;
    snapshot.fmsDestination = telemetryIcao(packet.fmsDestination);
    snapshot.valid = packet.valid != 0 && std::isfinite(snapshot.latitude) &&
                     std::isfinite(snapshot.longitude) &&
                     std::abs(snapshot.latitude) <= 90.0 &&
                     std::abs(snapshot.longitude) <= 180.0 &&
                     (std::abs(snapshot.latitude) > 1e-7 ||
                      std::abs(snapshot.longitude) > 1e-7);
    return true;
}

int loadTelemetryPort(const std::filesystem::path& dataDir) {
    const std::filesystem::path path = dataDir / "config.json";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return kDefaultTelemetryPort;
    }
    nlohmann::json root;
    std::string error;
    if (!readJsonFile(path, root, error) || !root.is_object()) {
        return kDefaultTelemetryPort;
    }
    const int port = root.value("ipc_port", kDefaultTelemetryPort);
    return port >= 1 && port <= 65535 ? port : kDefaultTelemetryPort;
}

}  // namespace chartnav