#include "core/JsonFile.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

namespace chartnav {
namespace {

// These files live in a user-writable directory and are parsed on the main
// thread, so refuse to build a DOM out of anything implausibly large rather
// than letting the allocator thrash.
constexpr std::uintmax_t kMaxJsonFileBytes = 8ull * 1024ull * 1024ull;

// Data/ is user-writable, so the swap-in name must not be guessable in advance:
// a fixed ".tmp" file can be pre-created and held open to block persistence.
std::wstring uniqueTempSuffix() {
    std::random_device entropy;
    std::wstring out;
    out.reserve(12);
    for (int i = 0; i < 12; ++i) {
        const unsigned value = entropy() % 16u;
        out.push_back(value < 10u ? static_cast<wchar_t>(L'0' + value)
                                  : static_cast<wchar_t>(L'A' + value - 10u));
    }
    return out;
}

}  // namespace

bool readJsonFile(const std::filesystem::path& path, nlohmann::json& out, std::string& error) {
    error.clear();
    try {
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec) {
            error = "Unable to read " + path.string() + ": " + ec.message();
            return false;
        }
        if (size > kMaxJsonFileBytes) {
            error = "File too large: " + path.string();
            return false;
        }
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            error = "Unable to open " + path.string();
            return false;
        }
        std::string text(static_cast<std::size_t>(size), '\0');
        input.read(text.data(), static_cast<std::streamsize>(size));
        out = nlohmann::json::parse(text, nullptr, true, true);
        return true;
    } catch (const std::exception& ex) {
        error = ex.what();
        return false;
    }
}

bool writeJsonFileAtomic(const std::filesystem::path& path, const nlohmann::json& value,
                         std::string& error) {
    error.clear();
    try {
        std::error_code ec;
        const auto parent = path.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) {
                error = "Unable to create directory: " + ec.message();
                return false;
            }
        }
        // Data/ is user-writable, so a fixed ".tmp" name could be pre-created and
        // held open to block persistence; pick a name nobody can guess in advance.
        std::filesystem::path temp = path;
        temp += L"-";
        temp += uniqueTempSuffix();
        temp += L".tmp";
        {
            std::ofstream output(temp, std::ios::binary | std::ios::trunc);
            if (!output) {
                error = "Unable to open temporary file for " + path.string();
                return false;
            }
            const std::string text = value.dump(2);
            output.write(text.data(), static_cast<std::streamsize>(text.size()));
            output.put('\n');
            output.flush();
            if (!output) {
                error = "Failed writing " + path.string();
                return false;
            }
        }
#ifdef _WIN32
        if (!MoveFileExW(temp.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const DWORD code = GetLastError();
            std::filesystem::remove(temp, ec);
            error = "Unable to replace " + path.string() + " (Win32 error " +
                    std::to_string(code) + ")";
            return false;
        }
#else
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(temp, path, ec);
        if (ec) {
            std::filesystem::remove(temp, ec);
            error = "Unable to replace " + path.string() + ": " + ec.message();
            return false;
        }
#endif
        return true;
    } catch (const std::exception& ex) {
        error = ex.what();
        return false;
    }
}

}  // namespace chartnav
