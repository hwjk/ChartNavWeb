#pragma once

#include <filesystem>
#include <string>

namespace chartnav {

struct WebConfig {
    // Plain HTTP listener: loopback always gets the full app, and LAN clients
    // do too unless httpLocalOnly is set.
    int port = 8091;
    // TLS listener for phones. Certificates are generated under Data/certs;
    // disabling it leaves plain HTTP as the only (certificate-free) option.
    bool https = true;
    int httpsPort = 8443;
    // Loopback UDP port on which the external server receives telemetry from
    // the X-Plane plugin. The plugin reads the same key from config.json.
    int ipcPort = 9555;
    // Optional lockdown: when HTTPS is on, restrict remote HTTP clients to
    // the CA download/help page. Off by default so no certificate is needed.
    bool httpLocalOnly = false;
    // 0.0.0.0 keeps the page reachable from a phone on the same Wi-Fi.
    std::string bindAddress = "0.0.0.0";
    // Encoded chart bytes kept in RAM. Pages are re-rendered on demand after
    // eviction, so this trades CPU for memory rather than correctness.
    int chartCacheMb = 96;
    // Long edge of a rendered chart, in pixels. The client asks for less on
    // small screens; this is the ceiling.
    int maxChartWidth = 3000;
    std::filesystem::path pluginRoot;
    std::filesystem::path chartsDir;
    std::filesystem::path dataDir;
    std::filesystem::path webDir;
    std::filesystem::path pdfiumPath;
    std::filesystem::path xplaneRoot;
};

WebConfig defaultWebConfig(const std::filesystem::path& pluginRoot,
                           const std::filesystem::path& pdfiumPath);

// Reads Data/config.json when present, otherwise writes the defaults so the
// file is easy to discover and edit. A malformed file keeps the defaults and
// reports an error for the log instead of failing plugin startup.
bool loadWebConfigFile(const std::filesystem::path& path, WebConfig& config,
                       std::string& error);

}  // namespace chartnav