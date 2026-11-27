#pragma once

#include "core/ChartLibrary.h"
#include "server/AirportSource.h"
#include "server/ChartRenderService.h"
#include "server/Telemetry.h"
#include "server/TelemetryReceiver.h"
#include "server/WebConfig.h"
#include "server/WebServer.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace chartnav {

struct ServerStackOptions {
    std::filesystem::path pluginRoot;
    // Empty when there is no X-Plane installation to read (browse-only or demo);
    // supply a stand-in IAirportSource with setAirportSource() in that case.
    std::filesystem::path xplaneRoot;
    std::filesystem::path chartsDir;  // <pluginRoot>/Charts
    std::filesystem::path dataDir;    // <pluginRoot>/Data
    std::filesystem::path webDir;     // <pluginRoot>/web
    std::filesystem::path pdfiumPath; // tools/pdfium.dll beside the server exe
    std::string version;
    int portOverride = 0;  // 0 keeps the port from config.json
    // Live mode: receive X-Plane telemetry on the loopback IPC port. The demo
    // server leaves this off and feeds the hub directly instead.
    bool listenTelemetry = false;
};

// Owns every long-lived server object. start()/stop() may be called repeatedly;
// the chart library and telemetry state survive a stop, so a reconnecting
// phone sees data immediately.
class ServerStack {
public:
    ServerStack();
    ~ServerStack();

    ServerStack(const ServerStack&) = delete;
    ServerStack& operator=(const ServerStack&) = delete;

    bool start(const ServerStackOptions& options, std::string& error);
    void stop();
    bool running() const;

    int port() const;
    std::string url() const;
    // Loopback first, then the LAN addresses a phone can use.
    std::vector<std::string> urls() const;

    void publishAircraft(const AircraftSnapshot& snapshot);
    // Replaces the apt.dat-backed source (demo mode). Must be called before
    // start(); the stack takes ownership.
    void setAirportSource(std::unique_ptr<IAirportSource> source);

    TelemetryHub& telemetry() { return telemetry_; }
    ChartLibrary& library() { return library_; }
    ChartRenderService& render() { return render_; }
    WebServer* server() { return server_.get(); }
    const WebConfig& config() const { return config_; }

private:
    ChartLibrary library_;
    ChartRenderService render_;
    TelemetryHub telemetry_;
    TelemetryReceiver telemetryReceiver_;
    std::unique_ptr<IAirportSource> airports_;
    std::unique_ptr<WebServer> server_;
    std::unique_ptr<IAirportSource> injectedAirports_;
    WebConfig config_;
    std::string version_;
    bool running_ = false;
};

}  // namespace chartnav