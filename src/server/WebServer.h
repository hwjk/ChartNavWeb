#pragma once

#include "core/ChartLibrary.h"
#include "server/AirportSource.h"
#include "server/ChartRenderService.h"
#include "server/Telemetry.h"
#include "server/TlsCertificate.h"
#include "server/WebConfig.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <string>
#include <thread>

namespace httplib {
class Server;
class SSLServer;
}

namespace chartnav {

struct WebServerStats {
    int port = 0;
    std::uint64_t uptimeSeconds = 0;
    std::size_t sseClients = 0;
    std::size_t charts = 0;
    std::size_t airportsInDatabase = 0;
    std::size_t workingSetMb = 0;
    std::size_t privateMb = 0;
    std::uint32_t handles = 0;
    ChartRenderStats render;
};

// REST + SSE + static files for the browser UI. One instance per start:
// stopping tears the HTTP server down, and a fresh instance is created for a
// restart (X-Plane plugin disable/enable).
class WebServer {
public:
    WebServer(WebConfig config, std::string version, ChartLibrary& library,
              ChartRenderService& render, TelemetryHub& telemetry, IAirportSource& airports);
    ~WebServer();

    WebServer(const WebServer&) = delete;
    WebServer& operator=(const WebServer&) = delete;

    bool start(std::string& error);
    void stop();
    bool running() const { return running_.load(std::memory_order_acquire); }
    // Primary port: HTTPS when TLS started, otherwise HTTP.
    int port() const { return port_.load(std::memory_order_acquire); }
    int httpPort() const { return httpPort_.load(std::memory_order_acquire); }
    bool secure() const { return secure_.load(std::memory_order_acquire); }
    std::string url() const;
    std::string lanUrl() const;
    std::string httpUrl() const;
    const TlsCertificate& tls() const { return tls_; }
    const WebConfig& config() const { return config_; }
    void rescan();
    WebServerStats stats() const;

private:
    void configureServer(httplib::Server& server, bool plainIngress);
    void setupRoutes(httplib::Server& server);
    void triggerAirportIndexing();
    std::string onboardingPage() const;

    WebConfig config_;
    std::string version_;
    ChartLibrary& library_;
    ChartRenderService& render_;
    TelemetryHub& telemetry_;
    IAirportSource& airports_;

    TlsCertificate tls_;
    std::string lanIp_;
    std::unique_ptr<httplib::Server> server_;
    std::unique_ptr<httplib::SSLServer> secureServer_;
    std::thread thread_;
    std::thread secureThread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> secure_{false};
    std::atomic<int> port_{0};
    std::atomic<int> httpPort_{0};
    mutable std::shared_mutex libraryMutex_;
    std::chrono::steady_clock::time_point startedAt_;
};

}  // namespace chartnav