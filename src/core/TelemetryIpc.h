#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <type_traits>

namespace chartnav {

// Loopback UDP link between the X-Plane plugin and the external web server.
// The plugin never hosts a server; it only sends these fixed-size snapshots to
// 127.0.0.1. Both programs are built for the same Windows x64 target.
constexpr std::uint32_t kTelemetryMagic = 0x434E5657;  // "CNVW"
constexpr std::uint16_t kTelemetryVersion = 1;
constexpr int kDefaultTelemetryPort = 9555;
constexpr int kTelemetryStaleMs = 3000;

struct AircraftSnapshot {
    bool valid = false;
    double latitude = 0.0;
    double longitude = 0.0;
    float headingTrueDeg = 0.0f;
    float groundspeedMps = 0.0f;
    float aglFeet = 0.0f;
    bool onGround = false;
    std::string nearestIcao;
    double nearestDistanceNm = 0.0;
    std::string fmsDestination;
};

#pragma pack(push, 1)
struct TelemetryPacket {
    std::uint32_t magic = kTelemetryMagic;
    std::uint16_t version = kTelemetryVersion;
    std::uint16_t packetBytes = sizeof(TelemetryPacket);
    std::uint8_t valid = 0;
    std::uint8_t onGround = 0;
    std::uint16_t reserved = 0;
    double latitude = 0.0;
    double longitude = 0.0;
    float headingTrueDeg = 0.0f;
    float groundspeedMps = 0.0f;
    float aglFeet = 0.0f;
    float nearestDistanceNm = 0.0f;
    char nearestIcao[8] = {};
    char fmsDestination[8] = {};
    std::uint64_t sequence = 0;
};
#pragma pack(pop)

static_assert(sizeof(TelemetryPacket) == 68);
static_assert(std::is_trivially_copyable_v<TelemetryPacket>);

void setTelemetryIcao(char (&field)[8], const std::string& value);
std::string telemetryIcao(const char (&field)[8]);

// Validates the header and converts the packet. Returns false only for a
// foreign or malformed datagram; an intentionally invalid aircraft position
// still converts with snapshot.valid == false.
bool telemetryPacketToSnapshot(const TelemetryPacket& packet, AircraftSnapshot& snapshot);

// Reads ipc_port from <dataDir>/config.json, falling back to the default when
// the file is missing or unreadable.
int loadTelemetryPort(const std::filesystem::path& dataDir);

}  // namespace chartnav