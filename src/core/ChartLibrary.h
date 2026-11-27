#pragma once

#include "core/Calibration.h"
#include "core/Types.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chartnav {

enum class ChartCategory : std::uint8_t {
    Taxi = 0,
    Departure,
    Arrival,
    Approach,
    Airport,
    Other,
    Count,
};

const char* categoryKey(ChartCategory category);
const char* categoryEnglishName(ChartCategory category);
std::optional<ChartCategory> categoryFromKey(std::string_view key);

// Ground-plan categories (taxi charts and airport diagrams) can show the
// aircraft over the chart once a calibration exists.
bool categoryIsGroundPlan(ChartCategory category);

// Only taxi charts keep a stored calibration. One fit per folder is shared by
// every taxi chart in it; airport diagrams and procedure charts are fitted
// afresh every time they are opened and never inherit a taxi calibration.
bool categoryStoresCalibration(ChartCategory category);

struct ChartEntry {
    std::string key;
    std::filesystem::path path;
    std::string title;
    std::string icao;
    ChartCategory category = ChartCategory::Other;
    bool pdf = false;
    bool categoryOverridden = false;
    std::optional<Calibration> calibration;
    // Title of the sibling chart `calibration` was taken from, empty when the
    // calibration belongs to this chart.
    std::string calibrationSource;
};

// One file the startup self-check could not turn into a browsable chart.
struct ChartScanIssue {
    std::string path;
    std::string reason;
};

// Result of the last scan(): every file under the charts root is accounted
// for, so the UI can tell "no charts at all" apart from "some charts were
// skipped" instead of silently showing a partial list.
struct ChartScanReport {
    std::size_t filesOnDisk = 0;
    std::size_t charts = 0;
    std::size_t withoutIcao = 0;
    std::size_t unsupported = 0;
    bool rootMissing = false;
    std::vector<ChartScanIssue> issues;
};

class ChartLibrary {
public:
    ChartLibrary() = default;

    void setRoot(std::filesystem::path root);
    const std::filesystem::path& root() const { return root_; }

    void setMetadataPath(std::filesystem::path path);
    const std::filesystem::path& metadataPath() const { return metadataPath_; }

    bool loadMetadata(std::string& error);
    bool saveMetadata(std::string& error) const;

    // Rebuilds the in-memory index from disk. Metadata overrides are preserved.
    void scan();
    const ChartScanReport& scanReport() const { return scanReport_; }

    const std::vector<ChartEntry>& entries() const { return entries_; }
    const ChartEntry* find(std::string_view key) const;
    ChartEntry* find(std::string_view key);

    std::vector<const ChartEntry*> filtered(
        std::string_view icao, std::optional<ChartCategory> category) const;
    std::size_t count(std::string_view icao, ChartCategory category) const;
    std::vector<std::string> airports() const;

    bool setCategory(std::string_view key, ChartCategory category);
    bool setAirport(std::string_view key, std::string_view icao);
    bool setCalibration(std::string_view key, const Calibration& calibration);
    bool clearCalibration(std::string_view key);

    // Saves one calibration for the folder that holds the taxi `key`. Every other
    // taxi chart in the folder without its own record uses it; no other category
    // inherits it.
    bool setFolderCalibration(std::string_view key, const Calibration& calibration);
    bool clearFolderCalibration(std::string_view key);
    // How many other taxi charts in the same folder now borrow this chart's
    // calibration.
    std::size_t folderCalibrationSiblings(std::string_view key) const;

private:
    struct Metadata {
        std::optional<std::string> icao;
        std::optional<ChartCategory> category;
        std::optional<Calibration> calibration;
    };

    struct FolderCalibration {
        Calibration calibration;
        // Chart key the calibration was solved on, so that chart is not reported
        // as borrowing its own work.
        std::string owner;
    };

    static std::string makeKey(const std::filesystem::path& root,
                               const std::filesystem::path& file);
    static std::string inferIcao(const std::filesystem::path& relative);
    static ChartCategory inferCategory(const std::filesystem::path& relative);
    static std::string makeTitle(const std::filesystem::path& path);
    static bool isSupportedExtension(std::string_view extension);
    static std::string folderKey(std::string_view key);

    // Picks this entry's calibration: its own record, else the folder's.
    void resolveCalibration(ChartEntry& entry) const;
    void rebuildIndexes();

    // Looks indexes up by string_view without building a temporary key.
    struct TransparentHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view value) const noexcept {
            return std::hash<std::string_view>{}(value);
        }
    };
    template <typename Value>
    using StringMap =
        std::unordered_map<std::string, Value, TransparentHash, std::equal_to<>>;

    std::filesystem::path root_;
    std::filesystem::path metadataPath_;
    std::vector<ChartEntry> entries_;
    ChartScanReport scanReport_;
    std::unordered_map<std::string, Metadata> metadata_;
    std::unordered_map<std::string, FolderCalibration> folderCalibration_;
    StringMap<std::size_t> keyIndex_;
    StringMap<std::vector<std::size_t>> groupIndex_;
    StringMap<std::vector<std::size_t>> icaoIndex_;
    bool metadataLoadFailed_ = false;
};

}  // namespace chartnav
