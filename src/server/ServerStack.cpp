#include "server/ServerStack.h"

#include "core/FileUtil.h"
#include "server/Log.h"
#include "server/NetworkInfo.h"

#include <cstdint>
#include <system_error>

namespace chartnav {

ServerStack::ServerStack() = default;

ServerStack::~ServerStack() {
    stop();
}

void ServerStack::setAirportSource(std::unique_ptr<IAirportSource> source) {
    injectedAirports_ = std::move(source);
}

bool ServerStack::start(const ServerStackOptions& options, std::string& error) {
    error.clear();
    if (running_) {
        return true;
    }
    if (options.pluginRoot.empty() || options.webDir.empty()) {
        error = "插件目录无效";
        return false;
    }

    std::error_code ec;
    const std::filesystem::path chartsDir =
        options.chartsDir.empty() ? options.pluginRoot / "Charts" : options.chartsDir;
    const std::filesystem::path dataDir =
        options.dataDir.empty() ? options.pluginRoot / "Data" : options.dataDir;
    const std::filesystem::path webDir =
        options.webDir.empty() ? options.pluginRoot / "web" : options.webDir;
    const std::filesystem::path pdfiumPath = options.pdfiumPath.empty()
                                                 ? options.pluginRoot / "tools" / "pdfium.dll"
                                                 : options.pdfiumPath;
    std::filesystem::create_directories(chartsDir, ec);
    std::filesystem::create_directories(dataDir, ec);

    WebConfig config = defaultWebConfig(options.pluginRoot, pdfiumPath);
    config.chartsDir = chartsDir;
    config.dataDir = dataDir;
    config.webDir = webDir;
    config.pdfiumPath = pdfiumPath;
    config.xplaneRoot = options.xplaneRoot;
    std::string configError;
    if (!loadWebConfigFile(dataDir / "config.json", config, configError)) {
        if (!configError.empty()) {
            logWarn("%s", configError.c_str());
        }
    }
    if (options.portOverride > 0) {
        config.port = options.portOverride;
    }
    if (!std::filesystem::is_directory(config.webDir, ec)) {
        error = "找不到网页资源目录: " + fsutil::pathToUtf8(config.webDir);
        return false;
    }

    version_ = options.version;
    config_ = config;

    library_.setRoot(config.chartsDir);
    library_.setMetadataPath(config.dataDir / "chartmeta.json");
    std::string metadataError;
    if (!library_.loadMetadata(metadataError)) {
        logWarn("%s", metadataError.c_str());
    }
    library_.scan();
    logInfo("Charts: %zu files, %zu airports under %s", library_.entries().size(),
            library_.airports().size(), fsutil::pathToUtf8(config.chartsDir).c_str());

    if (injectedAirports_) {
        airports_ = std::move(injectedAirports_);
    } else if (!config.xplaneRoot.empty()) {
        airports_ = std::make_unique<AirportDatabaseSource>(
            config.xplaneRoot, config.dataDir / "apt-cache.bin");
    } else {
        error = "未指定 X-Plane 目录，也没有机场数据源";
        return false;
    }

    render_.start(config.pdfiumPath,
                  static_cast<std::size_t>(config.chartCacheMb) * 1024 * 1024);
    server_ = std::make_unique<WebServer>(config, version_, library_, render_, telemetry_,
                                          *airports_);
    if (!server_->start(error)) {
        server_.reset();
        render_.stop();
        airports_.reset();
        return false;
    }
    if (options.listenTelemetry) {
        std::string receiverError;
        if (telemetryReceiver_.start(static_cast<std::uint16_t>(config.ipcPort), telemetry_,
                                     receiverError)) {
            logInfo("Waiting for X-Plane plugin telemetry on udp://127.0.0.1:%d",
                    config.ipcPort);
        } else {
            logWarn("Telemetry listener 127.0.0.1:%d failed: %s", config.ipcPort,
                    receiverError.c_str());
        }
    }
    running_ = true;

    logBanner("ChartNav Web " + version_ + " ready");
    for (const auto& address : urls()) {
        logInfo("Open %s", address.c_str());
    }
    const auto addresses = localIPv4Addresses();
    if (!addresses.empty()) {
        if (server_->secure()) {
            logInfo("Phones (HTTPS, install %s once): %s", "Data/certs/ca.crt",
                    server_->lanUrl().c_str());
            if (server_->httpPort() > 0) {
                logInfo("Phones (HTTP, no certificate): http://%s:%d/",
                        addresses.front().c_str(), server_->httpPort());
            }
        } else {
            logInfo("Phones (HTTP, no certificate): %s", server_->lanUrl().c_str());
        }
        logInfo("Keep Windows Firewall on; run tools/Enable-ChartNavFirewall.cmd to "
                "allow the ports on the local subnet only.");
    }
    return true;
}

void ServerStack::stop() {
    telemetryReceiver_.stop();
    if (server_) {
        server_->stop();
        server_.reset();
    }
    airports_.reset();
    render_.stop();
    running_ = false;
}

bool ServerStack::running() const {
    return running_;
}

int ServerStack::port() const {
    return server_ ? server_->port() : 0;
}

std::string ServerStack::url() const {
    return server_ ? server_->url() : std::string{};
}

std::vector<std::string> ServerStack::urls() const {
    std::vector<std::string> out;
    if (!server_ || port() <= 0) {
        return out;
    }
    out.push_back(server_->url());
    const std::string scheme = server_->secure() ? "https://" : "http://";
    if (config_.bindAddress != "127.0.0.1" && config_.bindAddress != "localhost") {
        for (const auto& address : localIPv4Addresses()) {
            out.push_back(scheme + address + ":" + std::to_string(port()) + "/");
        }
    }
    if (server_->httpPort() > 0 && server_->httpPort() != port()) {
        const int plainPort = server_->httpPort();
        out.push_back("http://127.0.0.1:" + std::to_string(plainPort) + "/");
        if (config_.bindAddress != "127.0.0.1" && config_.bindAddress != "localhost") {
            for (const auto& address : localIPv4Addresses()) {
                out.push_back("http://" + address + ":" + std::to_string(plainPort) + "/");
            }
        }
    }
    return out;
}

void ServerStack::publishAircraft(const AircraftSnapshot& snapshot) {
    telemetry_.publish(snapshot);
}

}  // namespace chartnav