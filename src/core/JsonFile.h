#pragma once

#include <filesystem>
#include <string>

#include <nlohmann/json.hpp>

namespace chartnav {

bool readJsonFile(const std::filesystem::path& path, nlohmann::json& out, std::string& error);
bool writeJsonFileAtomic(const std::filesystem::path& path, const nlohmann::json& value,
                         std::string& error);

}  // namespace chartnav
