#include "core/AptDat.h"

#include "core/FileUtil.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <numeric>
#include <set>
#include <sstream>
#include <unordered_set>

#ifdef _WIN32
#include <windows.h>
#endif

namespace chartnav {
namespace {

// Real apt.dat rows are a few hundred bytes at most; the cap only exists so a
// file without line breaks cannot make the parser allocate one huge string.
constexpr std::size_t kMaxAptLineBytes = 64 * 1024;

// std::getline grows its target until it finds a newline. This variant reads
// into a fixed buffer instead, so the peak allocation per line is bounded.
bool readBoundedLine(std::istream& file, std::vector<char>& buffer, std::string& out) {
    out.clear();
    file.get(buffer.data(), static_cast<std::streamsize>(buffer.size()), '\n');
    const std::streamsize extracted = file.gcount();
    file.clear();
    const bool terminated = (file.get() == '\n');
    if (extracted == 0 && !terminated) {
        return false;
    }
    if (!terminated && static_cast<std::size_t>(extracted) + 1 >= buffer.size()) {
        file.setstate(std::ios::badbit);
        return false;
    }
    out.assign(buffer.data(), static_cast<std::size_t>(extracted));
    return true;
}

// scenery_packs.ini is rewritten by every scenery installer, so its entries are
// not ours to trust. Absolute paths, ".." escapes and UNC shares would make the
// sim open (and thereby authenticate to) arbitrary locations, so only packages
// that stay inside the X-Plane tree are accepted.
bool withinTree(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    std::error_code ec;
    const auto base = std::filesystem::weakly_canonical(root, ec);
    if (ec) {
        return false;
    }
    const auto probe = std::filesystem::weakly_canonical(candidate, ec);
    if (ec) {
        return false;
    }
    auto component = probe.begin();
    for (auto expected = base.begin(); expected != base.end(); ++expected, ++component) {
        if (component == probe.end()) {
            return false;
        }
        if (fsutil::toLowerAscii(fsutil::pathToUtf8(*component)) !=
            fsutil::toLowerAscii(fsutil::pathToUtf8(*expected))) {
            return false;
        }
    }
    return true;
}

struct Tokens {
    std::vector<std::string_view> values;

    std::string_view at(std::size_t index) const {
        return index < values.size() ? values[index] : std::string_view{};
    }
    bool has(std::size_t index) const { return index < values.size(); }
};

Tokens tokenize(std::string_view line) {
    Tokens out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) {
            ++i;
        }
        const std::size_t begin = i;
        while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i]))) {
            ++i;
        }
        if (i > begin) {
            out.values.push_back(line.substr(begin, i - begin));
        }
    }
    return out;
}

int rowCode(std::string_view line) {
    std::size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
        ++i;
    }
    int code = -1;
    const char* begin = line.data() + i;
    const char* end = line.data() + line.size();
    auto result = std::from_chars(begin, end, code);
    if (result.ec != std::errc{} || result.ptr == begin) {
        return -1;
    }
    if (result.ptr != end && !std::isspace(static_cast<unsigned char>(*result.ptr))) {
        return -1;
    }
    return code;
}

bool toDouble(std::string_view text, double& out) {
    if (text.empty()) {
        return false;
    }
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    auto result = std::from_chars(begin, end, out);
    return result.ec == std::errc{} && result.ptr == end && std::isfinite(out);
}

bool toInt(std::string_view text, int& out) {
    if (text.empty()) {
        return false;
    }
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    auto result = std::from_chars(begin, end, out);
    return result.ec == std::errc{} && result.ptr == end;
}

std::string join(const Tokens& tokens, std::size_t from) {
    std::string out;
    for (std::size_t i = from; i < tokens.values.size(); ++i) {
        if (!out.empty()) {
            out.push_back(' ');
        }
        out.append(tokens.values[i]);
    }
    return out;
}

std::string upper(std::string_view text) {
    return fsutil::toUpperAscii(text);
}

bool validReference(const LatLon& pos) {
    return pos.isFinite() && (std::abs(pos.lat) > 1e-7 || std::abs(pos.lon) > 1e-7);
}

class BlockParser {
public:
    bool begin(const Tokens& tokens) {
        if (tokens.values.size() < 6) {
            return false;
        }
        airport_ = AirportInfo{};
        airport_.elevationFt = 0.0;
        toDouble(tokens.at(1), airport_.elevationFt);
        airport_.id = upper(tokens.at(4));
        airport_.name = join(tokens, 5);
        airport_.icao = airport_.id;
        active_ = true;
        return true;
    }

    void consume(std::string_view line) {
        if (!active_) {
            return;
        }
        const Tokens tokens = tokenize(line);
        if (!tokens.has(0)) {
            return;
        }
        int code = -1;
        if (!toInt(tokens.at(0), code)) {
            return;
        }
        switch (code) {
            case 100: parseRunway(tokens, false); break;
            case 101: parseRunway(tokens, true); break;
            case 102: parseHelipad(tokens); break;
            case 1201: parseTaxiNode(tokens); break;
            case 1202: parseTaxiEdge(tokens); break;
            case 1300: parseGate(tokens); break;
            case 1302: parseMetadata(tokens); break;
            default: break;
        }
    }

    std::optional<AirportInfo> finish() {
        if (!active_) {
            return std::nullopt;
        }
        active_ = false;
        if (airport_.icao.empty()) {
            airport_.icao = airport_.id;
        }
        if (!airport_.hasDatum) {
            std::vector<LatLon> points;
            for (const auto& runway : airport_.runways) {
                for (const auto& end : runway.ends) {
                    if (validReference(end.position)) {
                        points.push_back(end.position);
                    }
                }
            }
            for (const auto& pad : airport_.helipads) {
                if (validReference(pad.position)) {
                    points.push_back(pad.position);
                }
            }
            if (points.empty()) {
                for (const auto& gate : airport_.gates) {
                    if (validReference(gate.position)) {
                        points.push_back(gate.position);
                    }
                }
            }
            if (points.empty()) {
                for (const auto& node : airport_.taxiNodes) {
                    if (validReference(node.position)) {
                        points.push_back(node.position);
                    }
                }
            }
            if (!points.empty()) {
                double lat = 0.0;
                double lon = 0.0;
                for (const auto& point : points) {
                    lat += point.lat;
                    lon += point.lon;
                }
                airport_.datum = {lat / static_cast<double>(points.size()),
                                  lon / static_cast<double>(points.size())};
                airport_.hasDatum = true;
            }
        }
        if (!airport_.valid()) {
            return std::nullopt;
        }
        return std::move(airport_);
    }

private:
    void parseMetadata(const Tokens& tokens) {
        if (!tokens.has(1)) {
            return;
        }
        const std::string_view key = tokens.at(1);
        const std::string value = join(tokens, 2);
        if (key == "icao_code" && !value.empty()) {
            airport_.icao = upper(value);
        } else if (key == "datum_lat") {
            double lat = 0.0;
            if (toDouble(tokens.at(2), lat)) {
                airport_.datum.lat = lat;
                airport_.hasDatum = true;
            }
        } else if (key == "datum_lon") {
            double lon = 0.0;
            if (toDouble(tokens.at(2), lon)) {
                airport_.datum.lon = lon;
                airport_.hasDatum = true;
            }
        }
    }

    void parseRunway(const Tokens& tokens, bool water) {
        Runway runway;
        runway.water = water;
        toDouble(tokens.at(1), runway.widthM);
        if (runway.widthM <= 0.0) {
            runway.widthM = 30.0;
        }
        const std::size_t base = water ? 3 : 8;
        const std::size_t stride = water ? 3 : 9;
        for (int i = 0; i < 2; ++i) {
            const std::size_t offset = base + static_cast<std::size_t>(i) * stride;
            if (!tokens.has(offset + 2)) {
                break;
            }
            RunwayEnd& end = runway.ends[static_cast<std::size_t>(i)];
            end.id = std::string(tokens.at(offset));
            toDouble(tokens.at(offset + 1), end.position.lat);
            toDouble(tokens.at(offset + 2), end.position.lon);
        }
        if (validReference(runway.ends[0].position) || validReference(runway.ends[1].position)) {
            airport_.runways.push_back(std::move(runway));
        }
    }

    void parseHelipad(const Tokens& tokens) {
        Helipad pad;
        pad.id = std::string(tokens.at(1));
        toDouble(tokens.at(2), pad.position.lat);
        toDouble(tokens.at(3), pad.position.lon);
        toDouble(tokens.at(4), pad.heading);
        toDouble(tokens.at(5), pad.lengthM);
        toDouble(tokens.at(6), pad.widthM);
        if (validReference(pad.position)) {
            airport_.helipads.push_back(std::move(pad));
        }
    }

    void parseTaxiNode(const Tokens& tokens) {
        if (!tokens.has(4)) {
            return;
        }
        TaxiNode node;
        toDouble(tokens.at(1), node.position.lat);
        toDouble(tokens.at(2), node.position.lon);
        if (!toInt(tokens.at(4), node.id) || node.id < 0) {
            return;
        }
        node.name = join(tokens, 5);
        if (validReference(node.position)) {
            airport_.taxiNodes.push_back(std::move(node));
        }
    }

    void parseTaxiEdge(const Tokens& tokens) {
        if (!tokens.has(4)) {
            return;
        }
        TaxiEdge edge;
        if (!toInt(tokens.at(1), edge.from) || !toInt(tokens.at(2), edge.to)) {
            return;
        }
        edge.oneWay = tokens.at(3) == "oneway";
        const std::string_view type = tokens.at(4);
        edge.runway = type.starts_with("runway");
        edge.name = join(tokens, 5);
        airport_.taxiEdges.push_back(std::move(edge));
    }

    void parseGate(const Tokens& tokens) {
        if (!tokens.has(5)) {
            return;
        }
        Gate gate;
        toDouble(tokens.at(1), gate.position.lat);
        toDouble(tokens.at(2), gate.position.lon);
        gate.type = std::string(tokens.at(4));
        gate.name = join(tokens, 6);
        if (gate.name.empty()) {
            gate.name = std::string(tokens.at(5));
        }
        if (validReference(gate.position)) {
            airport_.gates.push_back(std::move(gate));
        }
    }

    AirportInfo airport_;
    bool active_ = false;
};

std::string readLine(std::istream& stream, bool& hasLine) {
    std::string line;
    hasLine = static_cast<bool>(std::getline(stream, line));
    if (hasLine && !line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    return line;
}

bool isAirportHeaderLine(std::string_view line) {
    const int code = rowCode(line);
    return code == 1 || code == 16 || code == 17;
}

std::string normalizedPathKey(const std::filesystem::path& path) {
    return fsutil::toLowerAscii(fsutil::pathToUtf8(path.lexically_normal()));
}

// ---- apt.dat index cache ---------------------------------------------------
//
// The installed scenery can carry hundreds of megabytes of apt.dat, so the
// first launch indexes it on a low-priority thread and persists the block
// offsets. Later launches validate the cache against each source's path, size
// and write time: an updated scenery package invalidates it automatically.

constexpr std::string_view kCacheMagic = "CNACIDX1";
constexpr std::uint32_t kCacheVersion = 1;
constexpr std::uint64_t kCacheMaxBytes = 256ull * 1024 * 1024;
constexpr std::uint64_t kCacheMaxRecords = 1'000'000ull;

void appendU32(std::string& out, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<char>((value >> shift) & 0xFFu));
    }
}

void appendU64(std::string& out, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        out.push_back(static_cast<char>((value >> shift) & 0xFFu));
    }
}

class ByteReader {
public:
    explicit ByteReader(std::string_view data) : data_(data) {}

    bool u32(std::uint32_t& value) {
        if (data_.size() - position_ < 4) {
            return false;
        }
        value = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            value |= static_cast<std::uint32_t>(
                         static_cast<unsigned char>(data_[position_++]))
                     << shift;
        }
        return true;
    }

    bool u64(std::uint64_t& value) {
        if (data_.size() - position_ < 8) {
            return false;
        }
        value = 0;
        for (int shift = 0; shift < 64; shift += 8) {
            value |= static_cast<std::uint64_t>(
                         static_cast<unsigned char>(data_[position_++]))
                     << shift;
        }
        return true;
    }

    bool i32(std::int32_t& value) {
        std::uint32_t raw = 0;
        if (!u32(raw)) {
            return false;
        }
        value = static_cast<std::int32_t>(raw);
        return true;
    }

    bool i64(std::int64_t& value) {
        std::uint64_t raw = 0;
        if (!u64(raw)) {
            return false;
        }
        value = static_cast<std::int64_t>(raw);
        return true;
    }

    bool bytes(std::uint32_t length, std::string& out) {
        if (length > data_.size() - position_) {
            return false;
        }
        out.assign(data_.data() + position_, length);
        position_ += length;
        return true;
    }

    bool atEnd() const { return position_ == data_.size(); }

private:
    std::string_view data_;
    std::size_t position_ = 0;
};

std::uint64_t fnv1a64(std::string_view data) {
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char byte : data) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    return hash;
}

}  // namespace

LatLon AirportInfo::effectiveReference() const {
    if (hasDatum && datum.isFinite()) {
        return datum;
    }
    for (const auto& runway : runways) {
        for (const auto& end : runway.ends) {
            if (validReference(end.position)) {
                return end.position;
            }
        }
    }
    for (const auto& pad : helipads) {
        if (validReference(pad.position)) {
            return pad.position;
        }
    }
    for (const auto& gate : gates) {
        if (validReference(gate.position)) {
            return gate.position;
        }
    }
    for (const auto& node : taxiNodes) {
        if (validReference(node.position)) {
            return node.position;
        }
    }
    return {};
}

std::vector<std::pair<std::string, LatLon>> AirportInfo::calibrationReferences() const {
    std::vector<std::pair<std::string, LatLon>> out;
    if (hasDatum && validReference(datum)) {
        out.emplace_back("机场基准", datum);
    }
    for (const auto& runway : runways) {
        for (const auto& end : runway.ends) {
            if (!validReference(end.position)) {
                continue;
            }
            std::string label = "跑道 ";
            label += end.id.empty() ? "?" : end.id;
            out.emplace_back(label, end.position);
        }
    }
    for (const auto& pad : helipads) {
        if (validReference(pad.position)) {
            out.emplace_back("直升坪 " + pad.id, pad.position);
        }
    }
    if (out.size() < 3) {
        std::size_t added = 0;
        for (const auto& gate : gates) {
            if (!validReference(gate.position) || gate.name.empty()) {
                continue;
            }
            out.emplace_back("机位 " + gate.name, gate.position);
            if (++added >= 8) {
                break;
            }
        }
    }
    return out;
}

std::vector<AirportInfo> parseAptDatText(std::string_view text) {
    std::vector<AirportInfo> airports;
    BlockParser parser;
    bool hasCurrent = false;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        std::size_t end = text.find('\n', begin);
        const bool last = end == std::string_view::npos;
        if (last) {
            end = text.size();
        }
        std::string_view line = text.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (isAirportHeaderLine(line)) {
            if (hasCurrent) {
                if (auto airport = parser.finish()) {
                    airports.push_back(std::move(*airport));
                }
            }
            parser = BlockParser{};
            hasCurrent = parser.begin(tokenize(line));
        } else if (hasCurrent) {
            parser.consume(line);
        }
        if (last) {
            break;
        }
        begin = end + 1;
    }
    if (hasCurrent) {
        if (auto airport = parser.finish()) {
            airports.push_back(std::move(*airport));
        }
    }
    return airports;
}

AirportDatabase::~AirportDatabase() {
    shutdown();
}

void AirportDatabase::start(const std::filesystem::path& xplaneRoot) {
    if (worker_.joinable()) {
        return;
    }
    {
        std::lock_guard lock(statusMutex_);
        status_ = "正在索引机场数据...";
    }
    worker_ = std::jthread([this, xplaneRoot](const std::stop_token& stopToken) {
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#endif
        try {
            const auto sources = discoverSources(xplaneRoot);
            std::unordered_map<std::string, Location> index;
            index.reserve(60000);
            bool loadedFromCache = false;
            std::string cacheMessage;
            if (!cachePath_.empty()) {
                const auto cacheStarted = std::chrono::steady_clock::now();
                loadedFromCache = loadIndexCache(cachePath_, sources, index, cacheMessage);
                if (loadedFromCache) {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now() - cacheStarted)
                                             .count();
                    cacheMessage += " (" + std::to_string(elapsed) + " ms)";
                    std::lock_guard lock(statusMutex_);
                    status_ = cacheMessage;
                } else {
                    index.clear();
                }
            }
            if (!loadedFromCache) {
                std::atomic<std::size_t> count{0};
                for (const auto& source : sources) {
                    if (stopToken.stop_requested()) {
                        return;
                    }
                    {
                        std::lock_guard lock(statusMutex_);
                        status_ = "正在索引 " + fsutil::pathToUtf8(source.path.filename());
                    }
                    indexFile(source.path, source.priority, index, stopToken, count);
                }
                if (!cachePath_.empty() && !index.empty() &&
                    !stopToken.stop_requested()) {
                    saveIndexCache(cachePath_, sources, index);
                }
            }
            index_ = std::move(index);
            airportCount_.store(index_.size(), std::memory_order_relaxed);
            {
                std::lock_guard lock(statusMutex_);
                if (index_.empty()) {
                    status_ = "未找到 apt.dat 机场数据";
                } else if (loadedFromCache) {
                    status_ = cacheMessage;
                } else {
                    status_ = "已索引 " + std::to_string(index_.size()) + " 个机场";
                }
            }
            ready_.store(true, std::memory_order_release);
        } catch (const std::exception& ex) {
            {
                std::lock_guard lock(statusMutex_);
                status_ = "机场索引失败: " + std::string(ex.what());
            }
            ready_.store(true, std::memory_order_release);
        }
    });
}

void AirportDatabase::shutdown() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
}

std::string AirportDatabase::status() const {
    std::lock_guard lock(statusMutex_);
    return status_;
}

std::vector<AirportDatabase::SourceFile> AirportDatabase::discoverSources(
    const std::filesystem::path& xplaneRoot) {
    std::vector<SourceFile> sources;
    std::unordered_set<std::string> seen;

    auto addIfExists = [&](const std::filesystem::path& path, int priority) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) {
            return;
        }
        const auto size = std::filesystem::file_size(path, ec);
        if (ec) {
            return;
        }
        const auto mtime = std::filesystem::last_write_time(path, ec);
        if (ec) {
            return;
        }
        const std::string key = normalizedPathKey(path);
        if (!seen.insert(key).second) {
            return;
        }
        sources.push_back({path, priority, static_cast<std::uint64_t>(size),
                           static_cast<std::int64_t>(mtime.time_since_epoch().count())});
    };

    const std::filesystem::path defaultApt =
        xplaneRoot / "Resources" / "default scenery" / "default apt dat" /
        "Earth nav data" / "apt.dat";
    addIfExists(defaultApt, 0);

    const std::filesystem::path customRoot = xplaneRoot / "Custom Scenery";
    const std::filesystem::path packs = customRoot / "scenery_packs.ini";
    std::vector<std::filesystem::path> packages;
    std::error_code ec;
    if (std::filesystem::is_regular_file(packs, ec)) {
        std::ifstream ini(packs);
        std::string line;
        while (std::getline(ini, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            const std::string trimmed = fsutil::trim(line);
            constexpr std::string_view prefix = "SCENERY_PACK ";
            if (!trimmed.starts_with(prefix)) {
                continue;
            }
            std::string relative = fsutil::trim(std::string_view(trimmed).substr(prefix.size()));
            if (relative.empty()) {
                continue;
            }
            std::filesystem::path package = fsutil::pathFromUtf8(relative);
            if (package.is_relative()) {
                package = xplaneRoot / package;
            }
            if (!withinTree(xplaneRoot, package)) {
                continue;
            }
            packages.push_back(std::move(package));
        }
    } else if (std::filesystem::is_directory(customRoot, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(customRoot, ec)) {
            if (entry.is_directory()) {
                packages.push_back(entry.path());
            }
        }
        std::sort(packages.begin(), packages.end());
    }

    // scenery_packs.ini lists higher-priority packages first. Index lower
    // priority first so higher-priority airport definitions overwrite them.
    int priority = 1;
    for (auto it = packages.rbegin(); it != packages.rend(); ++it) {
        const auto apt = *it / "Earth nav data" / "apt.dat";
        addIfExists(apt, priority++);
    }
    return sources;
}

void AirportDatabase::indexFile(const std::filesystem::path& path, int priority,
                                std::unordered_map<std::string, Location>& index,
                                const std::stop_token& stopToken,
                                std::atomic<std::size_t>& count) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return;
    }
    std::string line;
    std::uint64_t offset = 0;
    std::uint64_t currentOffset = 0;
    std::string currentId;
    std::string currentIcao;
    bool inAirport = false;
    std::size_t lines = 0;

    auto flush = [&] {
        if (!inAirport) {
            return;
        }
        const Location location{path, currentOffset, priority};
        if (!currentId.empty()) {
            index.insert_or_assign(currentId, location);
                count.fetch_add(1, std::memory_order_relaxed);
        }
        if (!currentIcao.empty() && currentIcao != currentId) {
            index.insert_or_assign(currentIcao, location);
            count.fetch_add(1, std::memory_order_relaxed);
        }
        inAirport = false;
    };

    while (std::getline(file, line)) {
        if ((++lines & 0x3FFF) == 0 && stopToken.stop_requested()) {
            return;
        }
        const std::uint64_t lineStart = offset;
        offset += line.size() + 1;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const int code = rowCode(line);
        if (code == 1 || code == 16 || code == 17) {
            flush();
            const Tokens tokens = tokenize(line);
            if (tokens.values.size() >= 5) {
                currentId = upper(tokens.at(4));
                currentIcao.clear();
                currentOffset = lineStart;
                inAirport = true;
            }
        } else if (inAirport && code == 1302) {
            const Tokens tokens = tokenize(line);
            if (tokens.at(1) == "icao_code" && tokens.has(2)) {
                currentIcao = upper(tokens.at(2));
            }
        } else if (code == 99) {
            break;
        }
    }
    flush();
}

bool AirportDatabase::loadIndexCache(const std::filesystem::path& cachePath,
                                     const std::vector<SourceFile>& sources,
                                     std::unordered_map<std::string, Location>& index,
                                     std::string& message) {
    index.clear();
    message.clear();
    std::error_code ec;
    const auto fileSize = std::filesystem::file_size(cachePath, ec);
    if (ec || fileSize < 24 || fileSize > kCacheMaxBytes) {
        return false;
    }
    std::ifstream file(cachePath, std::ios::binary);
    if (!file) {
        return false;
    }
    std::string data(static_cast<std::size_t>(fileSize), '\0');
    if (!file.read(data.data(), static_cast<std::streamsize>(data.size()))) {
        return false;
    }
    if (std::string_view(data.data(), kCacheMagic.size()) != kCacheMagic) {
        return false;
    }

    const std::string_view payload(data.data(), data.size() - 8);
    ByteReader checksumReader(std::string_view(data.data() + data.size() - 8, 8));
    std::uint64_t storedChecksum = 0;
    if (!checksumReader.u64(storedChecksum) || storedChecksum != fnv1a64(payload)) {
        return false;
    }

    ByteReader reader(payload.substr(kCacheMagic.size()));
    std::uint32_t version = 0;
    std::uint32_t sourceCount = 0;
    if (!reader.u32(version) || version != kCacheVersion || !reader.u32(sourceCount) ||
        sourceCount != sources.size()) {
        return false;
    }
    for (const auto& expected : sources) {
        std::uint32_t pathLength = 0;
        if (!reader.u32(pathLength) || pathLength == 0 || pathLength > 32768) {
            return false;
        }
        std::string path;
        std::uint64_t size = 0;
        std::int64_t mtime = 0;
        std::int32_t priority = 0;
        if (!reader.bytes(pathLength, path) || !reader.u64(size) || !reader.i64(mtime) ||
            !reader.i32(priority)) {
            return false;
        }
        if (path != fsutil::pathToUtf8(expected.path) || size != expected.size ||
            mtime != expected.mtime || priority != expected.priority) {
            return false;
        }
    }

    std::uint64_t recordCount = 0;
    if (!reader.u64(recordCount) || recordCount > kCacheMaxRecords) {
        return false;
    }
    index.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(recordCount, 100000ull)));
    for (std::uint64_t i = 0; i < recordCount; ++i) {
        std::uint32_t keyLength = 0;
        if (!reader.u32(keyLength) || keyLength == 0 || keyLength > 128) {
            return false;
        }
        std::string key;
        std::uint32_t sourceIndex = 0;
        std::uint64_t offset = 0;
        std::int32_t priority = 0;
        if (!reader.bytes(keyLength, key) || !reader.u32(sourceIndex) ||
            !reader.u64(offset) || !reader.i32(priority)) {
            return false;
        }
        for (const char c : key) {
            if (c < 33 || c > 126) {
                return false;
            }
        }
        if (sourceIndex >= sources.size()) {
            return false;
        }
        index.insert_or_assign(std::move(key),
                               Location{sources[sourceIndex].path, offset, priority});
    }
    if (!reader.atEnd()) {
        return false;
    }
    message = "已从缓存加载 " + std::to_string(index.size()) + " 个机场";
    return true;
}

void AirportDatabase::saveIndexCache(const std::filesystem::path& cachePath,
                                     const std::vector<SourceFile>& sources,
                                     const std::unordered_map<std::string, Location>& index) {
    if (cachePath.empty() || index.empty() || sources.empty()) {
        return;
    }
    std::unordered_map<std::string, std::uint32_t> sourceByPath;
    sourceByPath.reserve(sources.size());
    for (std::size_t i = 0; i < sources.size(); ++i) {
        sourceByPath.emplace(normalizedPathKey(sources[i].path),
                             static_cast<std::uint32_t>(i));
    }

    std::string records;
    records.reserve(index.size() * 24);
    std::uint64_t recordCount = 0;
    for (const auto& [key, location] : index) {
        const auto it = sourceByPath.find(normalizedPathKey(location.path));
        if (it == sourceByPath.end()) {
            continue;
        }
        appendU32(records, static_cast<std::uint32_t>(key.size()));
        records.append(key);
        appendU32(records, it->second);
        appendU64(records, location.offset);
        appendU32(records, static_cast<std::uint32_t>(location.priority));
        ++recordCount;
    }

    std::string payload;
    payload.reserve(64 + sources.size() * 96 + records.size());
    payload.append(kCacheMagic);
    appendU32(payload, kCacheVersion);
    appendU32(payload, static_cast<std::uint32_t>(sources.size()));
    for (const auto& source : sources) {
        const std::string path = fsutil::pathToUtf8(source.path);
        appendU32(payload, static_cast<std::uint32_t>(path.size()));
        payload.append(path);
        appendU64(payload, source.size);
        appendU64(payload, static_cast<std::uint64_t>(source.mtime));
        appendU32(payload, static_cast<std::uint32_t>(source.priority));
    }
    appendU64(payload, recordCount);
    payload.append(records);
    appendU64(payload, fnv1a64(payload));

    std::filesystem::path tempPath = cachePath;
    tempPath += ".tmp";
    std::error_code ec;
    if (const auto parent = cachePath.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        ec.clear();
    }
    {
        std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            return;
        }
        if (!out.write(payload.data(), static_cast<std::streamsize>(payload.size()))) {
            return;
        }
    }
    std::filesystem::remove(cachePath, ec);
    ec.clear();
    std::filesystem::rename(tempPath, cachePath, ec);
}

std::optional<AirportInfo> AirportDatabase::readAirportAt(const Location& location,
                                                          std::string& error) {
    std::ifstream file(location.path, std::ios::binary);
    if (!file) {
        error = "Unable to open " + fsutil::pathToUtf8(location.path);
        return std::nullopt;
    }
    file.seekg(static_cast<std::streamoff>(location.offset));
    if (!file) {
        error = "Unable to seek in " + fsutil::pathToUtf8(location.path);
        return std::nullopt;
    }

    std::vector<std::string> lines;
    std::string line;
    std::vector<char> buffer(kMaxAptLineBytes);
    bool first = true;
    while (readBoundedLine(file, buffer, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const int code = rowCode(line);
        if (!first && (code == 1 || code == 16 || code == 17 || code == 99)) {
            break;
        }
        first = false;
        lines.push_back(line);
        if (lines.size() > 1'000'000) {
            break;
        }
    }
    if (file.bad()) {
        error = "Airport block contains an over-long line";
        return std::nullopt;
    }
    if (lines.empty()) {
        error = "Airport block is empty";
        return std::nullopt;
    }
    return parseBlockLines(lines, error);
}

std::optional<AirportInfo> AirportDatabase::parseBlockLines(
    const std::vector<std::string>& lines, std::string& error) {
    if (lines.empty()) {
        error = "Empty airport block";
        return std::nullopt;
    }
    const Tokens header = tokenize(lines.front());
    BlockParser parser;
    if (!parser.begin(header)) {
        error = "Malformed airport header";
        return std::nullopt;
    }
    for (std::size_t i = 1; i < lines.size(); ++i) {
        parser.consume(lines[i]);
    }
    auto airport = parser.finish();
    if (!airport) {
        error = "No usable airport data";
        return std::nullopt;
    }
    return airport;
}

std::shared_ptr<const AirportInfo> AirportDatabase::getAirport(std::string_view icao,
                                                                std::string& error) {
    error.clear();
    if (!ready()) {
        error = "机场数据库仍在索引";
        return nullptr;
    }
    const std::string key = fsutil::toUpperAscii(fsutil::trim(icao));
    if (key.empty()) {
        error = "未选择机场";
        return nullptr;
    }
    if (auto it = cache_.find(key); it != cache_.end()) {
        return it->second;
    }
    const auto it = index_.find(key);
    if (it == index_.end()) {
        error = "apt.dat 中未找到机场 " + key;
        return nullptr;
    }
    auto airport = readAirportAt(it->second, error);
    if (!airport) {
        return nullptr;
    }
    auto shared = std::make_shared<AirportInfo>(std::move(*airport));
    cache_[key] = shared;
    cacheOrder_.push_back(key);
    while (cacheOrder_.size() > 4) {
        const std::string oldest = cacheOrder_.front();
        cacheOrder_.pop_front();
        cache_.erase(oldest);
    }
    return shared;
}

void AirportDatabase::clearCache() {
    cache_.clear();
    cacheOrder_.clear();
}

}  // namespace chartnav
