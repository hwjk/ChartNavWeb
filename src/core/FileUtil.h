#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace chartnav::fsutil {

std::string pathToUtf8(const std::filesystem::path& path);
std::filesystem::path pathFromUtf8(std::string_view text);
std::string toLowerAscii(std::string_view text);
std::string toUpperAscii(std::string_view text);
std::string trim(std::string_view text);
bool endsWithNoCase(std::string_view text, std::string_view suffix);

}  // namespace chartnav::fsutil
