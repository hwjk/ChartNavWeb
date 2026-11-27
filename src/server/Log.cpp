#include "server/Log.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>

namespace chartnav {
namespace {

std::mutex g_logMutex;
std::ofstream g_log;

void writeLine(const char* level, const char* format, va_list args) {
    std::lock_guard lock(g_logMutex);
    if (!g_log) {
        return;
    }
    char message[4096];
    std::vsnprintf(message, sizeof(message), format, args);

    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);
    g_log << stamp << " [" << level << "] " << message << '\n';
    g_log.flush();
}

}  // namespace

void logInit(const std::filesystem::path& path) {
    std::lock_guard lock(g_logMutex);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    g_log.open(path, std::ios::out | std::ios::trunc);
    if (g_log) {
        const std::time_t now = std::time(nullptr);
        std::tm tm{};
        localtime_s(&tm, &now);
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);
        g_log << stamp << " [INFO] ChartNav Web log opened\n";
        g_log.flush();
    }
}

void logShutdown() {
    std::lock_guard lock(g_logMutex);
    if (g_log) {
        g_log.flush();
        g_log.close();
    }
}

void logBanner(const std::string& text) {
    logInfo("%s", text.c_str());
}

void logInfo(const char* format, ...) {
    va_list args;
    va_start(args, format);
    writeLine("INFO", format, args);
    va_end(args);
}

void logWarn(const char* format, ...) {
    va_list args;
    va_start(args, format);
    writeLine("WARN", format, args);
    va_end(args);
}

void logError(const char* format, ...) {
    va_list args;
    va_start(args, format);
    writeLine("ERROR", format, args);
    va_end(args);
}

}  // namespace chartnav