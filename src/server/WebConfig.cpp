#include "server/WebConfig.h"

#include "core/JsonFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <system_error>

namespace chartnav {

WebConfig defaultWebConfig(const std::filesystem::path& pluginRoot,
                           const std::filesystem::path& pdfiumPath) {
    WebConfig config;
    config.pluginRoot = pluginRoot;
    config.chartsDir = pluginRoot / "Charts";
    config.dataDir = pluginRoot / "Data";
    config.webDir = pluginRoot / "web";
    config.pdfiumPath = pdfiumPath;
    return config;
}

bool loadWebConfigFile(const std::filesystem::path& path, WebConfig& config,
                       std::string& error) {
    error.clear();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        nlohmann::json root;
        root["port"] = config.port;
        root["https"] = config.https;
        root["https_port"] = config.httpsPort;
        root["ipc_port"] = config.ipcPort;
        root["http_local_only"] = config.httpLocalOnly;
        root["bind"] = config.bindAddress;
        root["chart_cache_mb"] = config.chartCacheMb;
        root["max_chart_width"] = config.maxChartWidth;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::string writeError;
        if (!writeJsonFileAtomic(path, root, writeError)) {
            error = "无法写入默认配置: " + writeError;
            return false;
        }
        return true;
    }

    nlohmann::json root;
    std::string readError;
    if (!readJsonFile(path, root, readError) || !root.is_object()) {
        error = "config.json 解析失败，沿用默认设置: " + readError;
        return false;
    }
    const int port = root.value("port", config.port);
    if (port >= 1 && port <= 65535) {
        config.port = port;
    } else {
        error = "config.json 端口无效，沿用 " + std::to_string(config.port);
        return false;
    }
    const std::string bind = root.value("bind", config.bindAddress);
    if (!bind.empty() && bind.size() <= 64) {
        config.bindAddress = bind;
    }
    config.https = root.value("https", config.https);
    config.httpLocalOnly = root.value("http_local_only", config.httpLocalOnly);
    const int httpsPort = root.value("https_port", config.httpsPort);
    if (httpsPort >= 1 && httpsPort <= 65535) {
        config.httpsPort = httpsPort;
    }
    const int ipcPort = root.value("ipc_port", config.ipcPort);
    if (ipcPort >= 1 && ipcPort <= 65535) {
        config.ipcPort = ipcPort;
    } else {
        error = "config.json IPC 端口无效，沿用 " + std::to_string(config.ipcPort);
        return false;
    }
    config.chartCacheMb = std::clamp(root.value("chart_cache_mb", config.chartCacheMb), 16, 512);
    config.maxChartWidth =
        std::clamp(root.value("max_chart_width", config.maxChartWidth), 1024, 4096);
    return true;
}

}  // namespace chartnav