#include "core/ChartLibrary.h"

#include "core/FileUtil.h"
#include "core/JsonFile.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <set>
#include <system_error>
#include <unordered_set>

namespace chartnav {
namespace {

constexpr std::array<const char*, 6> kCategoryKeys = {
    "taxi", "sid", "star", "app", "airport", "other",
};

// Formats a user may plausibly drop into Charts/ that the browser cannot
// decode; the self-check reports these instead of silently ignoring them.
bool isChartLikeExtension(const std::string& extension) {
    static const std::array<std::string_view, 7> kImageLike = {
        ".gif", ".webp", ".svg", ".heic", ".avif", ".jp2", ".jxl",
    };
    for (const auto ext : kImageLike) {
        if (extension == ext) {
            return true;
        }
    }
    return false;
}

constexpr std::size_t kMaxScanIssues = 40;

void noteScanIssue(ChartScanReport& report, std::string path, std::string reason) {
    if (report.issues.size() < kMaxScanIssues) {
        report.issues.push_back({std::move(path), std::move(reason)});
    }
}

std::vector<std::string> splitTokens(const std::string& text) {
    std::vector<std::string> tokens;
    std::string current;
    for (unsigned char ch : text) {
        if (std::isalnum(ch)) {
            current.push_back(static_cast<char>(std::tolower(ch)));
        } else if (!current.empty()) {
            tokens.push_back(current);
            current.clear();
        }
    }
    if (!current.empty()) {
        tokens.push_back(current);
    }
    return tokens;
}

bool isReservedWord(std::string_view token) {
    static const std::unordered_set<std::string> kReserved = {
        "sid", "star", "app", "dep", "arr", "taxi", "twy", "gnd", "ground",
        "airport", "arpt", "apd", "adm", "ad", "chart", "charts", "pdf",
        "approach", "departure", "arrival", "parking", "apron", "ramp",
        "gate", "gates", "stand",
    };
    return kReserved.contains(std::string(token));
}

bool isIcaoToken(std::string_view token) {
    if (token.size() != 4) {
        return false;
    }
    const unsigned char first = static_cast<unsigned char>(token[0]);
    if (!std::isalpha(first)) {
        return false;
    }
    for (unsigned char ch : token) {
        if (!std::isalnum(ch)) {
            return false;
        }
    }
    return !isReservedWord(token);
}

std::optional<ChartCategory> categoryForKeyword(const std::string& lower) {
    if (lower == "taxi" || lower == "twy" || lower == "ground" || lower == "gnd" ||
        lower == "apron" || lower == "ramp" || lower == "parking" || lower == "gates" ||
        lower == "gate" || lower == "stand" || lower.find("滑行") != std::string::npos ||
        lower.find("停机") != std::string::npos) {
        return ChartCategory::Taxi;
    }
    if (lower == "sid" || lower == "dep" || lower == "departure" || lower == "dparture" ||
        lower.find("离场") != std::string::npos) {
        return ChartCategory::Departure;
    }
    if (lower == "star" || lower == "arr" || lower == "arrival" || lower == "arrive" ||
        lower.find("进场") != std::string::npos) {
        return ChartCategory::Arrival;
    }
    if (lower == "app" || lower == "appr" || lower == "approach" || lower == "iap" ||
        lower.find("近进") != std::string::npos || lower.find("进近") != std::string::npos) {
        return ChartCategory::Approach;
    }
    if (lower == "airport" || lower == "arpt" || lower == "apd" || lower == "adm" ||
        lower == "ad" || lower.find("机场") != std::string::npos) {
        return ChartCategory::Airport;
    }
    return std::nullopt;
}

// Names often glue a keyword into a longer word or use Chinese ("ZBAD_TAXI2",
// "zbad停机坪"), which the token split cannot see, so substring scanning is the
// last resort. Order fixes the precedence when several keywords appear.
std::optional<ChartCategory> categoryBySubstring(const std::string& lower) {
    struct Rule {
        std::string_view needle;
        ChartCategory category;
    };
    static constexpr std::array<Rule, 14> kRules = {{
        {"departure", ChartCategory::Departure},
        {"离场", ChartCategory::Departure},
        {"arrival", ChartCategory::Arrival},
        {"进场", ChartCategory::Arrival},
        {"approach", ChartCategory::Approach},
        {"进近", ChartCategory::Approach},
        {"近进", ChartCategory::Approach},
        {"taxi", ChartCategory::Taxi},
        {"滑行", ChartCategory::Taxi},
        {"停机", ChartCategory::Taxi},
        {"apron", ChartCategory::Taxi},
        {"10-9", ChartCategory::Airport},
        {"airport", ChartCategory::Airport},
        {"机场", ChartCategory::Airport},
    }};
    for (const auto& rule : kRules) {
        if (lower.find(rule.needle) != std::string::npos) {
            return rule.category;
        }
    }
    return std::nullopt;
}

std::string stripTrailingDigits(std::string text) {
    while (!text.empty() && std::isdigit(static_cast<unsigned char>(text.back()))) {
        text.pop_back();
    }
    return text;
}

std::optional<ChartCategory> categoryForWord(std::string_view word) {
    const std::string lower = fsutil::toLowerAscii(word);
    if (auto category = categoryForKeyword(lower)) {
        return category;
    }
    // Numbered variants of the same kind of chart: TAXI2, SID1, APP2, GATE4.
    // Three characters minimum keeps bare run numbers from matching "ad" or "arr".
    const std::string base = stripTrailingDigits(lower);
    if (base.size() >= 3 && base != lower) {
        return categoryForKeyword(base);
    }
    return std::nullopt;
}

std::string normalizedIcao(std::string_view value) {
    std::string out = fsutil::trim(value);
    out = fsutil::toUpperAscii(out);
    return out;
}

bool validIcao(std::string_view value) {
    if (value.empty() || value.size() > 8) {
        return false;
    }
    for (unsigned char ch : value) {
        if (!std::isalnum(ch)) {
            return false;
        }
    }
    return true;
}

// Calibration is solved on the main thread while chartmeta.json loads and the
// fit inspects every point pair, so a hand-edited array cannot be allowed to
// grow the solve quadratically.
constexpr std::size_t kMaxCalibrationPoints = 64;

// Reads a control-point array and refits it, so a hand-edited or stale matrix is
// never trusted over the points it was derived from.
std::optional<Calibration> parseCalibration(const nlohmann::json& cal) {
    const auto pointsIt = cal.find("points");
    if (pointsIt == cal.end() || !pointsIt->is_array()) {
        return std::nullopt;
    }
    std::vector<CalibrationControlPoint> points;
    points.reserve(pointsIt->size() < kMaxCalibrationPoints ? pointsIt->size()
                                                           : kMaxCalibrationPoints);
    for (const auto& p : *pointsIt) {
        if (points.size() >= kMaxCalibrationPoints) {
            break;
        }
        if (!p.is_object()) {
            continue;
        }
        const auto uIt = p.find("u");
        const auto vIt = p.find("v");
        const auto latIt = p.find("lat");
        const auto lonIt = p.find("lon");
        if (uIt == p.end() || vIt == p.end() || latIt == p.end() || lonIt == p.end() ||
            !uIt->is_number() || !vIt->is_number() || !latIt->is_number() ||
            !lonIt->is_number()) {
            continue;
        }
        CalibrationControlPoint cp;
        cp.u = uIt->get<double>();
        cp.v = vIt->get<double>();
        cp.geo.lat = latIt->get<double>();
        cp.geo.lon = lonIt->get<double>();
        if (p.contains("label") && p["label"].is_string()) {
            cp.label = p["label"].get<std::string>();
        }
        if (std::isfinite(cp.u) && std::isfinite(cp.v) && cp.geo.isFinite()) {
            points.push_back(std::move(cp));
        }
    }
    double imageAspect = 1.0;
    if (cal.contains("image_aspect") && cal["image_aspect"].is_number()) {
        imageAspect = cal["image_aspect"].get<double>();
    }
    if (!std::isfinite(imageAspect) || imageAspect <= 0.0) {
        imageAspect = 1.0;
    }
    Calibration calibration;
    std::string solveError;
    if (points.size() < 2 ||
        !Calibration::solve(points, imageAspect, calibration, solveError)) {
        return std::nullopt;
    }
    return calibration;
}

nlohmann::json calibrationToJson(const Calibration& calibration) {
    nlohmann::json cal;
    cal["anchor_lat"] = calibration.anchor.lat;
    cal["anchor_lon"] = calibration.anchor.lon;
    cal["matrix"] = calibration.m;
    cal["rms_m"] = calibration.rmsMeters;
    cal["image_aspect"] = calibration.imageAspect;
    cal["points"] = nlohmann::json::array();
    for (const auto& p : calibration.points) {
        cal["points"].push_back({
            {"u", p.u},
            {"v", p.v},
            {"lat", p.geo.lat},
            {"lon", p.geo.lon},
            {"label", p.label},
        });
    }
    return cal;
}

}  // namespace

const char* categoryKey(ChartCategory category) {
    const auto index = static_cast<std::size_t>(category);
    return index < kCategoryKeys.size() ? kCategoryKeys[index] : "other";
}

bool categoryIsGroundPlan(ChartCategory category) {
    // Taxi charts and airport diagrams are ground plans and can show the
    // aircraft over the chart once a calibration exists.
    return category == ChartCategory::Taxi || category == ChartCategory::Airport;
}

bool categoryStoresCalibration(ChartCategory category) {
    // Only taxi charts keep a fit; one record per folder is shared by its taxi
    // charts. Every other category is fitted afresh each time it is opened.
    return category == ChartCategory::Taxi;
}

const char* categoryEnglishName(ChartCategory category) {
    switch (category) {
        case ChartCategory::Taxi: return "Taxi";
        case ChartCategory::Departure: return "Departure";
        case ChartCategory::Arrival: return "Arrival";
        case ChartCategory::Approach: return "Approach";
        case ChartCategory::Airport: return "Airport";
        case ChartCategory::Other: return "Other";
        default: return "Other";
    }
}

std::optional<ChartCategory> categoryFromKey(std::string_view key) {
    for (std::size_t i = 0; i < kCategoryKeys.size(); ++i) {
        if (key == kCategoryKeys[i]) {
            return static_cast<ChartCategory>(i);
        }
    }
    return std::nullopt;
}

void ChartLibrary::setRoot(std::filesystem::path root) {
    root_ = std::move(root);
}

void ChartLibrary::setMetadataPath(std::filesystem::path path) {
    metadataPath_ = std::move(path);
}

bool ChartLibrary::loadMetadata(std::string& error) {
    error.clear();
    metadataLoadFailed_ = false;
    if (metadataPath_.empty()) {
        metadata_.clear();
        folderCalibration_.clear();
        return true;
    }
    std::error_code ec;
    if (!std::filesystem::exists(metadataPath_, ec)) {
        metadata_.clear();
        folderCalibration_.clear();
        return true;
    }
    nlohmann::json root;
    if (!readJsonFile(metadataPath_, root, error)) {
        metadataLoadFailed_ = true;
        return false;
    }
    try {
        if (!root.is_object()) {
            error = "chartmeta.json 根节点不是对象";
            metadataLoadFailed_ = true;
            return false;
        }
        const auto chartsIt = root.find("charts");
        if (chartsIt == root.end() || !chartsIt->is_object()) {
            error = "chartmeta.json 缺少有效的 charts 对象";
            metadataLoadFailed_ = true;
            return false;
        }
        std::unordered_map<std::string, Metadata> parsed;
        for (const auto& [key, value] : chartsIt->items()) {
            if (!value.is_object()) {
                continue;
            }
            Metadata meta;
            if (value.contains("icao") && value["icao"].is_string()) {
                const std::string icao = normalizedIcao(value["icao"].get<std::string>());
                if (validIcao(icao)) {
                    meta.icao = icao;
                }
            }
            if (value.contains("category") && value["category"].is_string()) {
                if (auto category = categoryFromKey(value["category"].get<std::string>())) {
                    meta.category = *category;
                }
            }
            if (value.contains("calibration") && value["calibration"].is_object()) {
                meta.calibration = parseCalibration(value["calibration"]);
            }
            parsed[key] = std::move(meta);
        }
        std::unordered_map<std::string, FolderCalibration> parsedFolders;
        const auto foldersIt = root.find("folders");
        if (foldersIt != root.end() && foldersIt->is_object()) {
            for (const auto& [key, value] : foldersIt->items()) {
                if (!value.is_object()) {
                    continue;
                }
                if (!value.contains("calibration") || !value["calibration"].is_object()) {
                    continue;
                }
                auto calibration = parseCalibration(value["calibration"]);
                if (!calibration) {
                    continue;
                }
                FolderCalibration folder;
                folder.calibration = std::move(*calibration);
                if (value.contains("from") && value["from"].is_string()) {
                    folder.owner = value["from"].get<std::string>();
                }
                parsedFolders[key] = std::move(folder);
            }
        }
        metadata_ = std::move(parsed);
        folderCalibration_ = std::move(parsedFolders);
        return true;
    } catch (const std::exception& ex) {
        error = ex.what();
        metadataLoadFailed_ = true;
        return false;
    }
}

bool ChartLibrary::saveMetadata(std::string& error) const {
    if (metadataLoadFailed_) {
        error = "chartmeta.json 读取失败过，已拒绝覆盖原文件";
        return false;
    }
    if (metadataPath_.empty()) {
        return true;
    }
    try {
        nlohmann::json charts = nlohmann::json::object();
        for (const auto& [key, meta] : metadata_) {
            nlohmann::json value = nlohmann::json::object();
            if (meta.icao) {
                value["icao"] = *meta.icao;
            }
            if (meta.category) {
                value["category"] = categoryKey(*meta.category);
            }
            if (meta.calibration && meta.calibration->usable()) {
                value["calibration"] = calibrationToJson(*meta.calibration);
            }
            if (!value.empty()) {
                charts[key] = std::move(value);
            }
        }
        nlohmann::json folders = nlohmann::json::object();
        for (const auto& [folder, record] : folderCalibration_) {
            if (!record.calibration.usable()) {
                continue;
            }
            nlohmann::json value;
            value["calibration"] = calibrationToJson(record.calibration);
            value["from"] = record.owner;
            folders[folder] = std::move(value);
        }
        nlohmann::json root;
        // Version 2 added the "folders" map; "charts" is unchanged and still
        // holds per-chart overrides, so older builds keep reading what they know.
        root["version"] = 2;
        root["charts"] = std::move(charts);
        root["folders"] = std::move(folders);
        return writeJsonFileAtomic(metadataPath_, root, error);
    } catch (const std::exception& ex) {
        error = ex.what();
        return false;
    }
}

void ChartLibrary::scan() {
    entries_.clear();
    scanReport_ = ChartScanReport{};
    std::error_code ec;
    if (root_.empty() || !std::filesystem::exists(root_, ec) ||
        !std::filesystem::is_directory(root_, ec)) {
        scanReport_.rootMissing = true;
        rebuildIndexes();
        return;
    }

    std::vector<std::filesystem::path> files;
    std::filesystem::recursive_directory_iterator iterator(
        root_, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::recursive_directory_iterator end;
    while (!ec && iterator != end) {
        const auto& entry = *iterator;
        if (iterator.depth() >= 8) {
            iterator.disable_recursion_pending();
        }
        std::error_code fileEc;
        if (entry.is_regular_file(fileEc)) {
            ++scanReport_.filesOnDisk;
            const std::string extension = fsutil::toLowerAscii(
                fsutil::pathToUtf8(entry.path().extension()));
            if (isSupportedExtension(extension)) {
                files.push_back(entry.path());
            } else if (isChartLikeExtension(extension)) {
                ++scanReport_.unsupported;
                std::error_code relEc;
                auto relative = std::filesystem::relative(entry.path(), root_, relEc);
                noteScanIssue(scanReport_,
                              fsutil::pathToUtf8(relative.empty() ? entry.path() : relative),
                              "不支持的文件格式，请转成 PNG 或 PDF");
            }
        }
        iterator.increment(ec);
    }
    if (ec) {
        noteScanIssue(scanReport_, ".", "读取航图目录时出错");
    }

    std::sort(files.begin(), files.end());
    entries_.reserve(files.size());
    for (const auto& file : files) {
        std::error_code relEc;
        auto relative = std::filesystem::relative(file, root_, relEc);
        if (relEc) {
            relative = file.lexically_relative(root_);
        }
        if (relative.empty()) {
            noteScanIssue(scanReport_, fsutil::pathToUtf8(file), "无法解析相对路径");
            continue;
        }
        ChartEntry chart;
        chart.key = makeKey(root_, file);
        chart.path = file;
        chart.title = makeTitle(file);
        chart.pdf = fsutil::endsWithNoCase(fsutil::pathToUtf8(file.extension()), ".pdf");
        chart.icao = inferIcao(relative);
        chart.category = inferCategory(relative);

        if (auto it = metadata_.find(chart.key); it != metadata_.end()) {
            if (it->second.icao) {
                chart.icao = *it->second.icao;
            }
            if (it->second.category) {
                chart.category = *it->second.category;
                chart.categoryOverridden = true;
            }
            if (!categoryStoresCalibration(chart.category)) {
                // Drop fits saved for non-taxi charts by older versions; those
                // categories are fitted again on every open.
                it->second.calibration.reset();
            }
        }
        entries_.push_back(std::move(chart));
    }

    std::sort(entries_.begin(), entries_.end(), [](const ChartEntry& a, const ChartEntry& b) {
        if (a.icao != b.icao) {
            return a.icao < b.icao;
        }
        if (a.category != b.category) {
            return static_cast<int>(a.category) < static_cast<int>(b.category);
        }
        const std::string at = fsutil::toLowerAscii(a.title);
        const std::string bt = fsutil::toLowerAscii(b.title);
        if (at != bt) {
            return at < bt;
        }
        return a.key < b.key;
    });
    rebuildIndexes();
    // Second pass: a folder calibration is labelled with its owner chart, which
    // can only be found once every entry is indexed.
    for (ChartEntry& entry : entries_) {
        resolveCalibration(entry);
    }
    scanReport_.charts = entries_.size();
    for (const ChartEntry& entry : entries_) {
        if (!entry.icao.empty()) {
            continue;
        }
        ++scanReport_.withoutIcao;
        std::error_code relEc;
        auto relative = std::filesystem::relative(entry.path, root_, relEc);
        noteScanIssue(scanReport_,
                      fsutil::pathToUtf8(relative.empty() ? entry.path : relative),
                      "无法识别机场 ICAO，不会出现在机场列表");
    }
}

std::string ChartLibrary::folderKey(std::string_view key) {
    const std::size_t slash = key.find_last_of('/');
    if (slash == std::string_view::npos) {
        return {};
    }
    return std::string(key.substr(0, slash));
}

void ChartLibrary::resolveCalibration(ChartEntry& entry) const {
    entry.calibration.reset();
    entry.calibrationSource.clear();
    // Non-taxi charts are fitted at open time and never reuse a stored fit, not
    // even one left behind in chartmeta.json by an older version.
    if (!categoryStoresCalibration(entry.category)) {
        return;
    }
    if (auto it = metadata_.find(entry.key); it != metadata_.end()) {
        if (it->second.calibration && it->second.calibration->usable()) {
            entry.calibration = it->second.calibration;
            return;
        }
    }
    const std::string folder = folderKey(entry.key);
    if (folder.empty()) {
        return;
    }
    const auto it = folderCalibration_.find(folder);
    if (it == folderCalibration_.end()) {
        return;
    }
    entry.calibration = it->second.calibration;
    if (it->second.owner == entry.key) {
        return;
    }
    // Label the sibling with the chart the folder was solved on; if that file is
    // gone, name the folder instead.
    if (const ChartEntry* owner = find(it->second.owner); owner != nullptr) {
        entry.calibrationSource = owner->title;
    } else if (!it->second.owner.empty()) {
        entry.calibrationSource = it->second.owner;
    } else {
        entry.calibrationSource = folder;
    }
}

void ChartLibrary::rebuildIndexes() {
    keyIndex_.clear();
    groupIndex_.clear();
    icaoIndex_.clear();
    keyIndex_.reserve(entries_.size());
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const ChartEntry& entry = entries_[i];
        keyIndex_.emplace(entry.key, i);
        if (entry.icao.empty()) {
            continue;
        }
        // entries_ is already sorted by airport, category and title, so pushing
        // indices in order keeps every group list in display order.
        icaoIndex_[entry.icao].push_back(i);
        groupIndex_[entry.icao + '\1' + categoryKey(entry.category)].push_back(i);
    }
}

const ChartEntry* ChartLibrary::find(std::string_view key) const {
    const auto it = keyIndex_.find(key);
    return it == keyIndex_.end() ? nullptr : &entries_[it->second];
}

ChartEntry* ChartLibrary::find(std::string_view key) {
    const auto it = keyIndex_.find(key);
    return it == keyIndex_.end() ? nullptr : &entries_[it->second];
}

std::vector<const ChartEntry*> ChartLibrary::filtered(
    std::string_view icao, std::optional<ChartCategory> category) const {
    std::vector<const ChartEntry*> out;
    const std::string wanted = fsutil::toUpperAscii(icao);
    if (wanted.empty()) {
        out.reserve(entries_.size());
        for (const auto& entry : entries_) {
            if (!category || entry.category == *category) {
                out.push_back(&entry);
            }
        }
        return out;
    }
    if (category) {
        const auto it = groupIndex_.find(wanted + '\1' + categoryKey(*category));
        if (it == groupIndex_.end()) {
            return out;
        }
        out.reserve(it->second.size());
        for (const std::size_t index : it->second) {
            out.push_back(&entries_[index]);
        }
        return out;
    }
    const auto it = icaoIndex_.find(wanted);
    if (it == icaoIndex_.end()) {
        return out;
    }
    out.reserve(it->second.size());
    for (const std::size_t index : it->second) {
        out.push_back(&entries_[index]);
    }
    return out;
}

std::size_t ChartLibrary::count(std::string_view icao, ChartCategory category) const {
    const std::string wanted = fsutil::toUpperAscii(icao);
    if (wanted.empty()) {
        return 0;
    }
    const auto it = groupIndex_.find(wanted + '\1' + categoryKey(category));
    return it == groupIndex_.end() ? 0 : it->second.size();
}

std::vector<std::string> ChartLibrary::airports() const {
    std::set<std::string> unique;
    for (const auto& entry : entries_) {
        if (!entry.icao.empty()) {
            unique.insert(entry.icao);
        }
    }
    return {unique.begin(), unique.end()};
}

bool ChartLibrary::setCategory(std::string_view key, ChartCategory category) {
    ChartEntry* entry = find(key);
    if (!entry) {
        return false;
    }
    entry->category = category;
    entry->categoryOverridden = true;
    metadata_[entry->key].category = category;
    if (!categoryStoresCalibration(category)) {
        // Leaving the taxi category drops the stored fit so returning to taxi
        // later starts from a fresh calibration instead of a stale one.
        metadata_[entry->key].calibration.reset();
    }
    // Moving a chart into or out of the taxi category decides whether the
    // folder calibration applies to it, and changes which group it is indexed in.
    resolveCalibration(*entry);
    rebuildIndexes();
    return true;
}

bool ChartLibrary::setAirport(std::string_view key, std::string_view icao) {
    ChartEntry* entry = find(key);
    if (!entry) {
        return false;
    }
    const std::string normalized = normalizedIcao(icao);
    if (!normalized.empty() && !validIcao(normalized)) {
        return false;
    }
    entry->icao = normalized;
    if (normalized.empty()) {
        metadata_[entry->key].icao.reset();
    } else {
        metadata_[entry->key].icao = normalized;
    }
    rebuildIndexes();
    return true;
}

bool ChartLibrary::setCalibration(std::string_view key, const Calibration& calibration) {
    ChartEntry* entry = find(key);
    if (!entry || !calibration.usable() || !categoryStoresCalibration(entry->category)) {
        return false;
    }
    entry->calibration = calibration;
    entry->calibrationSource.clear();
    metadata_[entry->key].calibration = calibration;
    return true;
}

bool ChartLibrary::clearCalibration(std::string_view key) {
    ChartEntry* entry = find(key);
    if (!entry) {
        return false;
    }
    if (auto it = metadata_.find(entry->key); it != metadata_.end()) {
        it->second.calibration.reset();
    }
    // Falls back to the folder calibration if the chart had one of its own.
    resolveCalibration(*entry);
    return true;
}

bool ChartLibrary::setFolderCalibration(std::string_view key, const Calibration& calibration) {
    ChartEntry* entry = find(key);
    if (!entry || !calibration.usable()) {
        return false;
    }
    if (!categoryStoresCalibration(entry->category)) {
        return false;
    }
    const std::string folder = folderKey(entry->key);
    if (folder.empty()) {
        return setCalibration(key, calibration);
    }
    // One record per folder: drop this chart's own override so the folder is the
    // only thing that has to be kept in sync.
    if (auto it = metadata_.find(entry->key); it != metadata_.end()) {
        it->second.calibration.reset();
    }
    folderCalibration_[folder] = FolderCalibration{calibration, entry->key};
    for (ChartEntry& sibling : entries_) {
        if (folderKey(sibling.key) == folder) {
            resolveCalibration(sibling);
        }
    }
    return true;
}

bool ChartLibrary::clearFolderCalibration(std::string_view key) {
    ChartEntry* entry = find(key);
    if (!entry || !categoryStoresCalibration(entry->category)) {
        return false;
    }
    const std::string folder = folderKey(entry->key);
    if (folder.empty()) {
        return clearCalibration(key);
    }
    folderCalibration_.erase(folder);
    for (ChartEntry& sibling : entries_) {
        if (folderKey(sibling.key) == folder) {
            resolveCalibration(sibling);
        }
    }
    return true;
}

std::size_t ChartLibrary::folderCalibrationSiblings(std::string_view key) const {
    const ChartEntry* entry = find(key);
    if (!entry || !categoryStoresCalibration(entry->category)) {
        return 0;
    }
    const std::string folder = folderKey(entry->key);
    if (folder.empty()) {
        return 0;
    }
    std::size_t total = 0;
    for (const ChartEntry& sibling : entries_) {
        if (&sibling != entry && folderKey(sibling.key) == folder &&
            !sibling.calibrationSource.empty() && sibling.calibration) {
            ++total;
        }
    }
    return total;
}

std::string ChartLibrary::makeKey(const std::filesystem::path& root,
                                  const std::filesystem::path& file) {
    std::error_code ec;
    auto relative = std::filesystem::relative(file, root, ec);
    if (ec) {
        relative = file.lexically_relative(root);
    }
    std::string key = fsutil::pathToUtf8(relative);
    std::replace(key.begin(), key.end(), '\\', '/');
    return key;
}

std::string ChartLibrary::inferIcao(const std::filesystem::path& relative) {
    std::vector<std::filesystem::path> components;
    for (const auto& part : relative) {
        components.push_back(part);
    }
    if (components.empty()) {
        return {};
    }
    const std::filesystem::path filename = components.back();
    components.pop_back();

    for (const auto& folder : components) {
        const std::string text = fsutil::pathToUtf8(folder);
        for (const auto& token : splitTokens(text)) {
            if (isIcaoToken(token)) {
                return fsutil::toUpperAscii(token);
            }
        }
    }

    const std::string stem = fsutil::pathToUtf8(filename.stem());
    for (const auto& token : splitTokens(stem)) {
        if (isIcaoToken(token)) {
            return fsutil::toUpperAscii(token);
        }
    }
    return {};
}

ChartCategory ChartLibrary::inferCategory(const std::filesystem::path& relative) {
    std::vector<std::filesystem::path> components;
    for (const auto& part : relative) {
        components.push_back(part);
    }
    if (components.empty()) {
        return ChartCategory::Other;
    }
    const std::string filename = fsutil::toLowerAscii(fsutil::pathToUtf8(components.back().stem()));
    components.pop_back();

    // Category folders are the strongest signal, deepest folder first.
    for (auto it = components.rbegin(); it != components.rend(); ++it) {
        const std::string folder = fsutil::toLowerAscii(fsutil::pathToUtf8(*it));
        for (const auto& token : splitTokens(folder)) {
            if (auto category = categoryForWord(token)) {
                return *category;
            }
        }
        if (auto category = categoryBySubstring(folder)) {
            return *category;
        }
    }

    for (const auto& token : splitTokens(filename)) {
        if (auto category = categoryForWord(token)) {
            return *category;
        }
    }
    if (auto category = categoryBySubstring(filename)) {
        return *category;
    }
    return ChartCategory::Other;
}

std::string ChartLibrary::makeTitle(const std::filesystem::path& path) {
    std::string title = fsutil::pathToUtf8(path.stem());
    for (char& ch : title) {
        if (ch == '_') {
            ch = ' ';
        }
    }
    std::string out;
    out.reserve(title.size());
    bool previousSpace = false;
    for (char ch : title) {
        const bool isSpace = std::isspace(static_cast<unsigned char>(ch)) != 0;
        if (isSpace) {
            if (!previousSpace) {
                out.push_back(' ');
            }
        } else {
            out.push_back(ch);
        }
        previousSpace = isSpace;
    }
    const std::string trimmed = fsutil::trim(out);
    return trimmed.empty() ? fsutil::pathToUtf8(path.filename()) : trimmed;
}

bool ChartLibrary::isSupportedExtension(std::string_view extension) {
    static constexpr std::array<std::string_view, 7> kExtensions = {
        ".pdf", ".png", ".jpg", ".jpeg", ".bmp", ".tif", ".tiff",
    };
    for (const auto ext : kExtensions) {
        if (extension == ext) {
            return true;
        }
    }
    return false;
}

}  // namespace chartnav
