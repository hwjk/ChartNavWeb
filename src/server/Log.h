#pragma once

#include <filesystem>
#include <string>

namespace chartnav {

void logInit(const std::filesystem::path& path);
void logShutdown();
// Adds a line after startup; the log is opened in truncate mode, so this keeps
// the header line from logInit.
void logBanner(const std::string& text);
void logInfo(const char* format, ...);
void logWarn(const char* format, ...);
void logError(const char* format, ...);

}  // namespace chartnav