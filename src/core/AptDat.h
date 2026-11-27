#pragma once

#include "core/Types.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace chartnav {

struct RunwayEnd {
    std::string id;
    LatLon position{};
};

struct Runway {
    double widthM = 30.0;
    std::array<RunwayEnd, 2> ends{};
    bool water = false;
};

struct Helipad {
    std::string id;
    LatLon position{};
    double heading = 0.0;
    double lengthM = 0.0;
    double widthM = 0.0;
};

struct Gate {
    std::string name;
    std::string type;
    LatLon position{};
};

struct TaxiNode {
    int id = -1;
    LatLon position{};
    std::string name;
};

struct TaxiEdge {
    int from = -1;
    int to = -1;
    bool oneWay = false;
    bool runway = false;
    std::string name;
};

struct AirportInfo {
    std::string id;
    std::string icao;
    std::string name;
    double elevationFt = 0.0;
    LatLon datum{};
    bool hasDatum = false;
    std::vector<Runway> runways;
    std::vector<Helipad> helipads;
    std::vector<Gate> gates;
    std::vector<TaxiNode> taxiNodes;
    std::vector<TaxiEdge> taxiEdges;

    bool valid() const { return !id.empty() || !icao.empty(); }
    LatLon effectiveReference() const;
    std::vector<std::pair<std::string, LatLon>> calibrationReferences() const;
};

// Parses every airport block in an apt.dat text blob. Used by tests and the
// indexer; the live plugin streams individual airport blocks from disk.
std::vector<AirportInfo> parseAptDatText(std::string_view text);

class AirportDatabase {
public:
    AirportDatabase() = default;
    ~AirportDatabase();

    AirportDatabase(const AirportDatabase&) = delete;
    AirportDatabase& operator=(const AirportDatabase&) = delete;

    void start(const std::filesystem::path& xplaneRoot);
    // Optional disk cache of the apt.dat block index. Call before start();
    // without it every launch rescans the installed scenery (hundreds of MB).
    void setCachePath(const std::filesystem::path& path) { cachePath_ = path; }
    void shutdown();

    bool ready() const { return ready_.load(std::memory_order_acquire); }
    std::string status() const;
    std::size_t airportCount() const { return airportCount_.load(std::memory_order_relaxed); }

    std::shared_ptr<const AirportInfo> getAirport(std::string_view icao, std::string& error);
    void clearCache();

private:
    struct SourceFile {
        std::filesystem::path path;
        int priority = 0;
        std::uint64_t size = 0;
        std::int64_t mtime = 0;
    };
    struct Location {
        std::filesystem::path path;
        std::uint64_t offset = 0;
        int priority = 0;
    };

    static std::vector<SourceFile> discoverSources(const std::filesystem::path& xplaneRoot);
    static void indexFile(const std::filesystem::path& path, int priority,
                          std::unordered_map<std::string, Location>& index,
                          const std::stop_token& stopToken, std::atomic<std::size_t>& count);
    // A cache hit requires every source path, size and timestamp to match, so
    // an updated scenery package silently falls back to a fresh scan.
    static bool loadIndexCache(const std::filesystem::path& cachePath,
                               const std::vector<SourceFile>& sources,
                               std::unordered_map<std::string, Location>& index,
                               std::string& message);
    static void saveIndexCache(const std::filesystem::path& cachePath,
                               const std::vector<SourceFile>& sources,
                               const std::unordered_map<std::string, Location>& index);
    static std::optional<AirportInfo> readAirportAt(const Location& location,
                                                    std::string& error);
    static std::optional<AirportInfo> parseBlockLines(const std::vector<std::string>& lines,
                                                      std::string& error);

    std::jthread worker_;
    std::filesystem::path cachePath_;
    std::atomic<bool> ready_{false};
    std::atomic<std::size_t> airportCount_{0};
    mutable std::mutex statusMutex_;
    std::string status_ = "Waiting for airport database";
    std::unordered_map<std::string, Location> index_;
    std::unordered_map<std::string, std::shared_ptr<AirportInfo>> cache_;
    std::deque<std::string> cacheOrder_;
};

}  // namespace chartnav
