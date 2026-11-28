#include "httplib.h"

#include "server/WebServer.h"

#include "core/FileUtil.h"
#include "server/Base64Url.h"
#include "server/Log.h"
#include "server/NetworkInfo.h"

#include <nlohmann/json.hpp>

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace {

bool isLoopbackAddress(std::string_view address) {
    return address.rfind("127.", 0) == 0 || address == "::1" ||
           address.rfind("::ffff:127.", 0) == 0;
}

std::string htmlEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

int bindPreferredPort(httplib::Server& server, const std::string& host, int requested) {
    if (requested <= 0) {
        return server.bind_to_any_port(host);
    }
    int candidate = requested;
    for (int attempt = 0; attempt < 20; ++attempt, ++candidate) {
        if (candidate > 65535) {
            candidate = 1024;
        }
        if (server.bind_to_port(host, candidate)) {
            return candidate;
        }
    }
    return -1;
}

}  // namespace

namespace chartnav {
namespace {

constexpr std::string_view kJsonType = "application/json; charset=utf-8";

double roundTo(double value, int digits) {
    const double scale = std::pow(10.0, digits);
    return std::round(value * scale) / scale;
}

nlohmann::json latLonJson(const LatLon& point) {
    return nlohmann::json{{"lat", roundTo(point.lat, 7)}, {"lon", roundTo(point.lon, 7)}};
}

nlohmann::json calibrationJson(const Calibration& calibration) {
    nlohmann::json matrix = nlohmann::json::array();
    for (const double value : calibration.m) {
        matrix.push_back(value);
    }
    // The browser needs the control points themselves: a schematic taxi chart
    // is rarely to scale, so it rubber-sheets through every clicked reference
    // (runway ends, the aircraft anchor) instead of trusting the affine alone.
    nlohmann::json control = nlohmann::json::array();
    for (const auto& point : calibration.points) {
        control.push_back({{"u", point.u},
                           {"v", point.v},
                           {"lat", roundTo(point.geo.lat, 7)},
                           {"lon", roundTo(point.geo.lon, 7)},
                           {"label", point.label}});
    }
    nlohmann::json out;
    out["anchor"] = latLonJson(calibration.anchor);
    out["m"] = std::move(matrix);
    out["aspect"] = roundTo(calibration.imageAspect, 6);
    out["points"] = calibration.points.size();
    out["control"] = std::move(control);
    out["rms"] = roundTo(calibration.rmsMeters, 2);
    return out;
}

// Startup self-check payload: totals plus the files the scan could not index,
// so a typo in a folder name never looks like an empty library.
nlohmann::json libraryJson(const ChartLibrary& library) {
    const ChartScanReport& report = library.scanReport();
    nlohmann::json out;
    out["charts"] = report.charts;
    out["airports"] = library.airports().size();
    out["files"] = report.filesOnDisk;
    out["withoutIcao"] = report.withoutIcao;
    out["unsupported"] = report.unsupported;
    out["rootMissing"] = report.rootMissing;
    out["root"] = fsutil::pathToUtf8(library.root());
    nlohmann::json issues = nlohmann::json::array();
    for (const ChartScanIssue& issue : report.issues) {
        issues.push_back({{"path", issue.path}, {"reason", issue.reason}});
    }
    out["issues"] = std::move(issues);
    return out;
}

void jsonContent(httplib::Response& res, const nlohmann::json& body, int status = 200) {
    res.status = status;
    res.set_header("Cache-Control", "no-store");
    res.set_content(body.dump(), std::string(kJsonType));
}

void jsonError(httplib::Response& res, int status, std::string message) {
    nlohmann::json body;
    body["ok"] = false;
    body["error"] = std::move(message);
    jsonContent(res, body, status);
}

std::string lowerExtension(const std::filesystem::path& path) {
    return fsutil::toLowerAscii(fsutil::pathToUtf8(path.extension()));
}

const char* contentTypeFor(std::string_view relative) {
    const std::size_t dot = relative.find_last_of('.');
    const std::string ext =
        dot == std::string_view::npos ? std::string{} : fsutil::toLowerAscii(relative.substr(dot));
    if (ext == ".html") return "text/html; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "text/javascript; charset=utf-8";
    if (ext == ".json" || ext == ".webmanifest") return "application/json; charset=utf-8";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".ico") return "image/x-icon";
    if (ext == ".txt") return "text/plain; charset=utf-8";
    if (ext == ".map") return "application/json; charset=utf-8";
    return "application/octet-stream";
}

bool isAllowedStaticExtension(std::string_view extension) {
    static constexpr std::string_view kAllowed[] = {
        ".html", ".css", ".js", ".mjs", ".json", ".webmanifest",
        ".svg",  ".png", ".jpg", ".jpeg", ".ico", ".txt", ".map"};
    for (const auto candidate : kAllowed) {
        if (extension == candidate) {
            return true;
        }
    }
    return false;
}

// Strict allowlist: web assets are plain ASCII names, so anything creative in
// the URL (encoded dots, backslashes, drive letters) is rejected outright.
bool staticPathToRelative(std::string_view path, std::string& relative) {
    relative.clear();
    if (path.empty() || path.front() != '/' || path.find('\\') != std::string_view::npos ||
        path.find('%') != std::string_view::npos || path.find(':') != std::string_view::npos) {
        return false;
    }
    std::string_view rest = path.substr(1);
    if (rest.empty()) {
        relative = "index.html";
        return true;
    }
    if (rest.size() > 512) {
        return false;
    }
    std::string built;
    while (!rest.empty()) {
        const std::size_t slash = rest.find('/');
        const std::string_view segment =
            slash == std::string_view::npos ? rest : rest.substr(0, slash);
        if (segment.empty() || segment == "." || segment == "..") {
            return false;
        }
        for (const char c : segment) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
            if (!ok) {
                return false;
            }
        }
        if (!built.empty()) {
            built.push_back('/');
        }
        built.append(segment);
        if (slash == std::string_view::npos) {
            break;
        }
        rest = rest.substr(slash + 1);
    }
    const std::size_t dot = built.find_last_of('.');
    if (dot == std::string::npos || !isAllowedStaticExtension(built.substr(dot))) {
        return false;
    }
    relative = std::move(built);
    return true;
}

std::string normalizedIcao(std::string icao) {
    icao = fsutil::toUpperAscii(fsutil::trim(icao));
    if (icao.size() < 1 || icao.size() > 8) {
        return {};
    }
    for (const char c : icao) {
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
            return {};
        }
    }
    return icao;
}

nlohmann::json renderStatsJson(const ChartRenderStats& stats) {
    nlohmann::json out;
    out["cacheMb"] = roundTo(static_cast<double>(stats.cacheBytes) / (1024.0 * 1024.0), 2);
    out["cacheEntries"] = stats.cacheEntries;
    out["hits"] = stats.hits;
    out["misses"] = stats.misses;
    out["renders"] = stats.renders;
    out["failures"] = stats.failures;
    out["evictions"] = stats.evictions;
    out["pdf"] = stats.pdfAvailable;
    out["lastRenderMs"] = stats.lastRenderMs;
    out["lastWidth"] = stats.lastWidth;
    out["lastHeight"] = stats.lastHeight;
    return out;
}

}  // namespace

WebServer::WebServer(WebConfig config, std::string version, ChartLibrary& library,
                     ChartRenderService& render, TelemetryHub& telemetry,
                     IAirportSource& airports)
    : config_(std::move(config)),
      version_(std::move(version)),
      library_(library),
      render_(render),
      telemetry_(telemetry),
      airports_(airports) {}

WebServer::~WebServer() {
    stop();
}

std::string WebServer::url() const {
    const int current = port_.load();
    if (current <= 0) return {};
    return std::string(secure_.load() ? "https://127.0.0.1:" : "http://127.0.0.1:") +
           std::to_string(current) + "/";
}

std::string WebServer::httpUrl() const {
    const int current = httpPort_.load();
    if (current <= 0) return {};
    return "http://127.0.0.1:" + std::to_string(current) + "/";
}

std::string WebServer::lanUrl() const {
    const int current = port_.load();
    if (current <= 0) return {};
    const std::string host = lanIp_.empty() ? "127.0.0.1" : lanIp_;
    return std::string(secure_.load() ? "https://" : "http://") + host + ":" +
           std::to_string(current) + "/";
}

void WebServer::configureServer(httplib::Server& server, bool plainIngress) {
    server.new_task_queue = [] { return new httplib::ThreadPool(16); };
    server.set_read_timeout(10, 0);
    // SSE writes a heartbeat every 20 s, so this only cuts off dead peers.
    server.set_write_timeout(60, 0);
    server.set_idle_interval(0, 100000);
    server.set_payload_max_length(1024 * 1024);
    server.set_keep_alive_timeout(5);
    server.set_post_routing_handler([](const httplib::Request&, httplib::Response& res) {
        res.set_header("X-Content-Type-Options", "nosniff");
        res.set_header("Referrer-Policy", "no-referrer");
    });
    if (plainIngress) {
        server.set_pre_routing_handler([this](const httplib::Request& req,
                                              httplib::Response& res) {
            if (!config_.httpLocalOnly || !secure_.load() ||
                isLoopbackAddress(req.remote_addr)) {
                return httplib::Server::HandlerResponse::Unhandled;
            }
            // Remote plain-HTTP clients may fetch the public CA and read the
            // help page; everything else belongs on the encrypted listener.
            if (req.path == "/") {
                res.set_header("Cache-Control", "no-store");
                res.set_content(onboardingPage(), "text/html; charset=utf-8");
                return httplib::Server::HandlerResponse::Handled;
            }
            if (req.path == "/chartnav-ca.crt") {
                if (tls_.caPem.empty()) {
                    res.status = 404;
                    return httplib::Server::HandlerResponse::Handled;
                }
                res.set_header("Cache-Control", "no-store");
                res.set_header("Content-Disposition",
                               "attachment; filename=\"chartnav-ca.crt\"");
                res.set_content(tls_.caPem, "application/x-x509-ca-cert");
                return httplib::Server::HandlerResponse::Handled;
            }
            if (req.path == "/api/security") {
                return httplib::Server::HandlerResponse::Unhandled;
            }
            if (req.path.rfind("/api/", 0) == 0) {
                jsonError(res, 403, "请使用 HTTPS 访问");
                return httplib::Server::HandlerResponse::Handled;
            }
            const std::string target = lanUrl();
            res.status = 302;
            res.set_header("Location", target.empty() ? "/" : target);
            return httplib::Server::HandlerResponse::Handled;
        });
    }
}

bool WebServer::start(std::string& error) {
    error.clear();
    if (running_.load()) {
        return true;
    }
    startedAt_ = std::chrono::steady_clock::now();
    telemetry_.reopen();
    const auto addresses = localIPv4Addresses();
    lanIp_ = addresses.empty() ? std::string{} : addresses.front();

    bool tlsReady = false;
    if (config_.https) {
        std::string certificateError;
        tls_ = ensureLocalCertificates(config_.dataDir / "certs", certificateError);
        if (tls_.valid) {
            if (!tls_.warning.empty()) {
                logWarn("%s", tls_.warning.c_str());
            }
            httplib::SSLServer::PemMemory pem{};
            pem.cert_pem = tls_.certChainPem.c_str();
            pem.cert_pem_len = tls_.certChainPem.size();
            pem.key_pem = tls_.privateKeyPem.c_str();
            pem.key_pem_len = tls_.privateKeyPem.size();
            auto secureServer = std::make_unique<httplib::SSLServer>(pem);
            if (secureServer->is_valid()) {
                configureServer(*secureServer, false);
                setupRoutes(*secureServer);
                const int bound = bindPreferredPort(*secureServer, "0.0.0.0", config_.httpsPort);
                if (bound > 0) {
                    secureServer_ = std::move(secureServer);
                    secure_.store(true);
                    port_.store(bound);
                    tlsReady = true;
                    if (bound != config_.httpsPort) {
                        logWarn("Requested HTTPS port %d is busy; listening on %d instead",
                                config_.httpsPort, bound);
                    }
                } else {
                    logWarn("无法监听 HTTPS 端口 %d，将回退到 HTTP", config_.httpsPort);
                }
            } else {
                logWarn("TLS 初始化失败: ssl error %d", secureServer->ssl_last_error());
            }
        } else {
            logWarn("HTTPS 未启用: %s", certificateError.c_str());
        }
    }

    auto plain = std::make_unique<httplib::Server>();
    configureServer(*plain, true);
    setupRoutes(*plain);
    const std::string host = config_.bindAddress.empty() ? "0.0.0.0" : config_.bindAddress;
    const int plainBound = bindPreferredPort(*plain, host, config_.port);
    if (plainBound > 0) {
        server_ = std::move(plain);
        httpPort_.store(plainBound);
        if (plainBound != config_.port) {
            logWarn("Requested port %d is busy; listening on %d instead", config_.port,
                    plainBound);
        }
    } else if (!tlsReady) {
        error = "无法监听端口 " + std::to_string(config_.port) +
                "（被占用或被防火墙拒绝）；可在 Data/config.json 修改 port";
        secure_.store(false);
        port_.store(0);
        return false;
    } else {
        logWarn("本机 HTTP 端口 %d 不可用，仅提供 HTTPS", config_.port);
    }

    if (!tlsReady) {
        port_.store(httpPort_.load());
    }
    running_.store(true);
    if (secureServer_) {
        secureThread_ = std::thread([this] {
            secureServer_->listen_after_bind();
            secure_.store(false);
            if (!server_) {
                running_.store(false);
            }
        });
    }
    if (server_) {
        thread_ = std::thread([this] {
            server_->listen_after_bind();
            if (!secureServer_) {
                running_.store(false);
            }
        });
    }
    logInfo("ChartNav Web UI: %s", url().c_str());
    if (!lanIp_.empty()) {
        if (secure_.load()) {
            logInfo("Phone (HTTPS): %s", lanUrl().c_str());
            if (httpPort_.load() > 0) {
                logInfo("Phone (HTTP, no certificate): http://%s:%d/", lanIp_.c_str(),
                        httpPort_.load());
            }
        } else {
            logInfo("Phone (HTTP, no certificate): %s", lanUrl().c_str());
        }
    }
    if (config_.https && !tlsReady) {
        logWarn("HTTPS 不可用（证书生成或端口监听失败），已回退到 HTTP；请检查 Data/certs "
                "写入权限");
    } else if (!config_.https) {
        logInfo("HTTPS 已关闭（config.json: https=false），仅提供 HTTP");
    }
    triggerAirportIndexing();
    return true;
}

void WebServer::stop() {
    if (!server_ && !secureServer_) {
        return;
    }
    // Unblock SSE handlers first: they hold worker threads that the HTTP
    // server shutdown would otherwise wait for.
    telemetry_.closeAll();
    if (secureServer_) {
        secureServer_->stop();
    }
    if (server_) {
        server_->stop();
    }
    if (secureThread_.joinable()) {
        secureThread_.join();
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    secureServer_.reset();
    server_.reset();
    running_.store(false);
    secure_.store(false);
    port_.store(0);
    httpPort_.store(0);
}

void WebServer::triggerAirportIndexing() {
    airports_.ensureStarted();
}

void WebServer::rescan() {
    std::unique_lock lock(libraryMutex_);
    library_.scan();
    logInfo("Chart rescan: %zu charts across %zu airports", library_.entries().size(),
            library_.airports().size());
}

std::string WebServer::onboardingPage() const {
    const std::string httpsUrl = htmlEscape(lanUrl());
    const std::string caPath = "/chartnav-ca.crt";
    const int plainPort = httpPort_.load();
    const std::string ports =
        std::to_string(plainPort > 0 ? plainPort : config_.port) + " / " +
        std::to_string(port_.load());
    std::string page = R"HTML(<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ChartNav Web · 手机安全访问</title>
<style>
:root{color-scheme:dark}body{margin:0;padding:28px 20px;background:#0a0f15;color:#cfe0ec;
font:15px/1.65 system-ui,-apple-system,"Segoe UI",sans-serif}
main{max-width:560px;margin:0 auto}a{color:#2cc6e5}
h1{font-size:20px;margin:0 0 6px}p{margin:10px 0}
.url{display:block;padding:10px 12px;margin:12px 0;border-radius:8px;background:#111a24;
border:1px solid #223246;font:600 15px/1.4 Consolas,monospace;color:#e8f4fb;overflow-wrap:anywhere}
.note{font-size:12.5px;color:#7d93a6;border-top:1px solid #1a2836;margin-top:20px;padding-top:14px}
.btn{display:inline-block;padding:8px 14px;border-radius:8px;border:1px solid #2cc6e5;
color:#2cc6e5;text-decoration:none;margin:6px 8px 0 0}
</style></head><body><main>
<h1>ChartNav Web · 手机安全访问</h1>
<p>用手机打开以下 HTTPS 地址（与电脑同一 Wi-Fi）：</p>
<a class="url" href=")HTML";
    page += httpsUrl;
    page += R"HTML(">)HTML";
    page += httpsUrl;
    page += R"HTML(</a>
<p>首次使用请先下载并安装本机证书。安装后浏览器会信任本站，无需关闭电脑或手机的防火墙。</p>
<a class="btn" href=")HTML";
    page += caPath;
    page += R"HTML(" download>下载证书 chartnav-ca.crt</a>
<a class="btn" href=")HTML";
    page += httpsUrl;
    page += R"HTML(">直接打开 HTTPS</a>
<p class="note">iPhone / iPad：下载后到 设置 &gt; 通用 &gt; VPN 与设备管理 安装描述文件，
再到 设置 &gt; 通用 &gt; 关于本机 &gt; 证书信任设置 打开完全信任。<br>
Android：设置 &gt; 安全 &gt; 加密与凭据 &gt; 安装证书 &gt; CA 证书，选择下载的文件。<br>
若 HTTPS 打不开：保持 Windows 防火墙开启，运行 tools\Enable-ChartNavFirewall.cmd，
仅为专用网络和本地子网放行 TCP )HTML";
    page += ports;
    page += R"HTML(。桌面本机仍可使用 http://127.0.0.1:)HTML";
    page += std::to_string(plainPort > 0 ? plainPort : config_.port);
    page += R"HTML(/。</p>
</main></body></html>)HTML";
    return page;
}

void WebServer::setupRoutes(httplib::Server& server) {
    server.Get("/api/state", [this](const httplib::Request&, httplib::Response& res) {
        auto root = telemetry_.latestJson();
        nlohmann::json server;
        server["version"] = version_;
        server["port"] = port_.load();
        server["secure"] = secure_.load();
        server["httpsPort"] = secure_.load() ? port_.load() : 0;
        server["httpPort"] = httpPort_.load();
        server["lanUrl"] = lanUrl();
        server["caSha256"] = tls_.caSha256;
        server["bind"] = config_.bindAddress;
        server["chartsRoot"] = fsutil::pathToUtf8(config_.chartsDir);
        server["xplaneRoot"] = fsutil::pathToUtf8(config_.xplaneRoot);
        server["pdf"] = render_.pdfAvailable();
        server["uptimeSec"] = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::steady_clock::now() - startedAt_)
                                  .count();
        root["server"] = std::move(server);
        root["stats"] = renderStatsJson(render_.stats());
        root["airportIndex"] = nlohmann::json{{"ready", airports_.ready()},
                                              {"status", airports_.status()},
                                              {"count", airports_.count()}};
        {
            std::shared_lock lock(libraryMutex_);
            root["library"] = libraryJson(library_);
        }
        jsonContent(res, root);
    });

    server.Get("/api/events", [this](const httplib::Request&, httplib::Response& res) {
        std::string error;
        auto client = telemetry_.addClient(error);
        if (!client) {
            jsonError(res, 503, error);
            return;
        }
        auto* hub = &telemetry_;
        res.status = 200;
        res.set_header("Cache-Control", "no-store");
        res.set_header("X-Accel-Buffering", "no");
        res.set_chunked_content_provider(
            "text/event-stream",
            [hub, client](std::size_t, httplib::DataSink& sink) {
                std::string chunk;
                if (!hub->waitEvent(*client, chunk, std::chrono::milliseconds(20000))) {
                    return false;
                }
                return sink.write(chunk.data(), chunk.size());
            },
            [hub, client](bool) { hub->removeClient(client); });
    });

    server.Get("/api/airports", [this](const httplib::Request&, httplib::Response& res) {
        nlohmann::json airports = nlohmann::json::array();
        {
            std::shared_lock lock(libraryMutex_);
            for (const auto& icao : library_.airports()) {
                nlohmann::json counts = nlohmann::json::object();
                std::size_t total = 0;
                std::size_t calibrated = 0;
                for (int category = 0; category < static_cast<int>(ChartCategory::Count);
                     ++category) {
                    const auto value = library_.count(icao, static_cast<ChartCategory>(category));
                    counts[categoryKey(static_cast<ChartCategory>(category))] = value;
                    total += value;
                }
                for (const ChartEntry* entry : library_.filtered(icao, std::nullopt)) {
                    if (entry->calibration && categoryStoresCalibration(entry->category)) {
                        ++calibrated;
                    }
                }
                nlohmann::json item;
                item["icao"] = icao;
                item["counts"] = std::move(counts);
                item["total"] = total;
                item["calibrated"] = calibrated;
                airports.push_back(std::move(item));
            }
        }
        nlohmann::json root;
        root["airports"] = std::move(airports);
        jsonContent(res, root);
    });

    server.Get("/api/charts", [this](const httplib::Request& req, httplib::Response& res) {
        if (!req.has_param("icao")) {
            jsonError(res, 400, "缺少 icao 参数");
            return;
        }
        const std::string icao = normalizedIcao(req.get_param_value("icao"));
        if (icao.empty()) {
            jsonError(res, 400, "icao 参数无效");
            return;
        }
        nlohmann::json charts = nlohmann::json::array();
        nlohmann::json counts = nlohmann::json::object();
        std::size_t total = 0;
        {
            std::shared_lock lock(libraryMutex_);
            for (int category = 0; category < static_cast<int>(ChartCategory::Count); ++category) {
                const auto chartCategory = static_cast<ChartCategory>(category);
                const auto group = library_.filtered(icao, chartCategory);
                counts[categoryKey(chartCategory)] = group.size();
                total += group.size();
                for (const ChartEntry* entry : group) {
                    nlohmann::json chart;
                    chart["id"] = base64UrlEncode(entry->key);
                    chart["title"] = entry->title;
                    chart["file"] = fsutil::pathToUtf8(entry->path.filename());
                    const std::size_t slash = entry->key.rfind('/');
                    chart["folder"] = slash == std::string::npos
                                          ? std::string{}
                                          : entry->key.substr(0, slash);
                    chart["ext"] = lowerExtension(entry->path);
                    chart["pdf"] = entry->pdf;
                    chart["category"] = categoryKey(chartCategory);
                    chart["groundPlan"] = categoryIsGroundPlan(chartCategory);
                    chart["calibrated"] = entry->calibration.has_value();
                    chart["calibrationSource"] = entry->calibrationSource;
                    if (entry->calibration) {
                        chart["calibration"] = calibrationJson(*entry->calibration);
                    }
                    charts.push_back(std::move(chart));
                }
            }
        }
        nlohmann::json root;
        root["icao"] = icao;
        root["counts"] = std::move(counts);
        root["total"] = total;
        root["charts"] = std::move(charts);
        root["pdfAvailable"] = render_.pdfAvailable();
        jsonContent(res, root);
    });

    server.Get(R"(/api/airport/([A-Za-z0-9]{1,8}))",
                 [this](const httplib::Request& req, httplib::Response& res) {
                     const std::string icao = normalizedIcao(req.matches[1].str());
                     if (icao.empty()) {
                         jsonError(res, 400, "机场代码无效");
                         return;
                     }
                     airports_.ensureStarted();
                     if (!airports_.ready()) {
                         nlohmann::json body;
                         body["ready"] = false;
                         body["status"] = airports_.status();
                         jsonContent(res, body);
                         return;
                     }
                     std::string error;
                     const auto airport = airports_.get(icao, error);
                     if (!airport) {
                         nlohmann::json body;
                         body["ready"] = true;
                         body["error"] = error;
                         jsonContent(res, body, 404);
                         return;
                     }
                     const LatLon reference = airport->effectiveReference();
                     // apt.dat node ids are arbitrary, not indices, so nodes
                     // travel as [id, lat, lon] triples and edges reference the
                     // ids. The client builds its own lookup from them.
                     nlohmann::json nodes = nlohmann::json::array();
                     std::unordered_map<int, std::size_t> nodeIndex;
                     const std::size_t nodeLimit = std::min<std::size_t>(
                         airport->taxiNodes.size(), 40000);
                     nodeIndex.reserve(nodeLimit);
                     for (std::size_t i = 0; i < nodeLimit; ++i) {
                         const auto& node = airport->taxiNodes[i];
                         const bool inserted =
                             nodeIndex.emplace(node.id, nodes.size() / 3).second;
                         if (!inserted) {
                             continue;
                         }
                         nodes.push_back(node.id);
                         nodes.push_back(roundTo(node.position.lat, 7));
                         nodes.push_back(roundTo(node.position.lon, 7));
                     }
                     nlohmann::json edges = nlohmann::json::array();
                     nlohmann::json edgeNames = nlohmann::json::array();
                     const std::size_t edgeLimit = std::min<std::size_t>(
                         airport->taxiEdges.size(), 60000);
                     for (std::size_t i = 0; i < edgeLimit; ++i) {
                         const auto& edge = airport->taxiEdges[i];
                         const auto from = nodeIndex.find(edge.from);
                         const auto to = nodeIndex.find(edge.to);
                         if (from == nodeIndex.end() || to == nodeIndex.end()) {
                             continue;
                         }
                         edges.push_back(from->second);
                         edges.push_back(to->second);
                         edges.push_back(edge.runway ? 1 : 0);
                         edgeNames.push_back(edge.name);
                     }
                     nlohmann::json runways = nlohmann::json::array();
                     for (const auto& runway : airport->runways) {
                         nlohmann::json ends = nlohmann::json::array();
                         for (const auto& end : runway.ends) {
                             ends.push_back(nlohmann::json::array(
                                 {end.id, roundTo(end.position.lat, 7),
                                  roundTo(end.position.lon, 7)}));
                         }
                         nlohmann::json item;
                         item["width"] = roundTo(runway.widthM, 1);
                         item["water"] = runway.water;
                         item["ends"] = std::move(ends);
                         runways.push_back(std::move(item));
                     }
                     nlohmann::json helipads = nlohmann::json::array();
                     for (const auto& pad : airport->helipads) {
                         helipads.push_back(nlohmann::json::array(
                             {pad.id, roundTo(pad.position.lat, 7),
                              roundTo(pad.position.lon, 7), roundTo(pad.heading, 1),
                              roundTo(pad.lengthM, 1), roundTo(pad.widthM, 1)}));
                     }
                     nlohmann::json gates = nlohmann::json::array();
                     for (const auto& gate : airport->gates) {
                         gates.push_back(nlohmann::json::array(
                             {gate.name, gate.type, roundTo(gate.position.lat, 7),
                              roundTo(gate.position.lon, 7)}));
                     }
                     nlohmann::json body;
                     body["ready"] = true;
                     body["icao"] = airport->icao.empty() ? airport->id : airport->icao;
                     body["name"] = airport->name;
                     body["elevationFt"] = roundTo(airport->elevationFt, 0);
                     body["ref"] = latLonJson(reference);
                     body["runways"] = std::move(runways);
                     body["helipads"] = std::move(helipads);
                     body["gates"] = std::move(gates);
                     body["nodes"] = std::move(nodes);
                     body["edges"] = std::move(edges);
                     body["edgeNames"] = std::move(edgeNames);
                     jsonContent(res, body);
                 });

    server.Get("/api/references", [this](const httplib::Request& req, httplib::Response& res) {
        if (!req.has_param("icao")) {
            jsonError(res, 400, "缺少 icao 参数");
            return;
        }
        const std::string icao = normalizedIcao(req.get_param_value("icao"));
        if (icao.empty()) {
            jsonError(res, 400, "icao 参数无效");
            return;
        }
        airports_.ensureStarted();
        nlohmann::json body;
        body["icao"] = icao;
        if (!airports_.ready()) {
            body["ready"] = false;
            body["status"] = airports_.status();
            jsonContent(res, body);
            return;
        }
        std::string error;
        const auto airport = airports_.get(icao, error);
        if (!airport) {
            body["ready"] = true;
            body["error"] = error;
            jsonContent(res, body, 404);
            return;
        }
        nlohmann::json items = nlohmann::json::array();
        for (const auto& [label, position] : airport->calibrationReferences()) {
            items.push_back(nlohmann::json{
                {"label", label}, {"lat", roundTo(position.lat, 7)},
                {"lon", roundTo(position.lon, 7)}});
        }
        body["ready"] = true;
        body["name"] = airport->name;
        body["items"] = std::move(items);
        jsonContent(res, body);
    });

    server.Post("/api/calibration", [this](const httplib::Request& req,
                                             httplib::Response& res) {
        if (req.body.size() > 256 * 1024) {
            jsonError(res, 413, "校准数据过大");
            return;
        }
        auto body = nlohmann::json::parse(req.body, nullptr, false);
        if (body.is_discarded() || !body.is_object()) {
            jsonError(res, 400, "请求内容不是有效 JSON");
            return;
        }
        std::string key;
        if (!body.contains("chartId") || !body["chartId"].is_string() ||
            !base64UrlDecode(body["chartId"].get<std::string>(), key) || key.empty()) {
            jsonError(res, 400, "chartId 无效");
            return;
        }
        const double aspect = body.value("aspect", 0.0);
        if (!body.contains("points") || !body["points"].is_array()) {
            jsonError(res, 400, "缺少控制点");
            return;
        }
        const auto& rawPoints = body["points"];
        if (rawPoints.size() < 2 || rawPoints.size() > 64) {
            jsonError(res, 400, "控制点数量应为 2 到 64 个");
            return;
        }
        std::vector<CalibrationControlPoint> points;
        points.reserve(rawPoints.size());
        for (const auto& item : rawPoints) {
            if (!item.is_object()) {
                jsonError(res, 400, "控制点格式无效");
                return;
            }
            CalibrationControlPoint point;
            point.u = item.value("u", -1.0);
            point.v = item.value("v", -1.0);
            const double lat = item.value("lat", 0.0);
            const double lon = item.value("lon", 0.0);
            point.geo = LatLon{lat, lon};
            if (!point.geo.isFinite() || !std::isfinite(point.u) ||
                !std::isfinite(point.v) || point.u < -0.25 || point.u > 1.25 ||
                point.v < -0.25 || point.v > 1.25) {
                jsonError(res, 400, "控制点坐标超出范围");
                return;
            }
            std::string label = item.value("label", std::string{});
            if (label.size() > 64) {
                label.resize(64);
            }
            point.label = std::move(label);
            points.push_back(std::move(point));
        }

        {
            std::shared_lock lock(libraryMutex_);
            const ChartEntry* entry = library_.find(key);
            if (!entry) {
                jsonError(res, 404, "航图不存在，可能刚被重新扫描");
                return;
            }
            if (!categoryStoresCalibration(entry->category)) {
                jsonError(res, 400, "只有滑行图需要校准；机场平面图和程序图会自动对位");
                return;
            }
        }

        Calibration calibration;
        std::string solveError;
        if (!Calibration::solve(points, aspect, calibration, solveError)) {
            jsonError(res, 400, solveError);
            return;
        }

        std::size_t siblings = 0;
        bool saved = false;
        std::string saveError;
        {
            std::unique_lock lock(libraryMutex_);
            if (!library_.setFolderCalibration(key, calibration)) {
                jsonError(res, 404, "航图不存在，可能刚被重新扫描");
                return;
            }
            saved = library_.saveMetadata(saveError);
            siblings = library_.folderCalibrationSiblings(key);
        }
        logInfo("Calibration saved for %s: %zu points, %.1f m RMS, %zu siblings", key.c_str(),
                points.size(), calibration.rmsMeters, siblings);

        nlohmann::json out;
        out["ok"] = true;
        out["saved"] = saved;
        out["rms"] = roundTo(calibration.rmsMeters, 2);
        out["points"] = calibration.points.size();
        out["siblings"] = siblings;
        out["calibration"] = calibrationJson(calibration);
        if (!saved) {
            out["warning"] = "校准已在本次运行中生效，但写入 chartmeta.json 失败: " + saveError;
        }
        jsonContent(res, out);
    });

    server.Post("/api/calibration/clear", [this](const httplib::Request& req,
                                                   httplib::Response& res) {
        auto body = nlohmann::json::parse(req.body, nullptr, false);
        if (body.is_discarded() || !body.is_object()) {
            jsonError(res, 400, "请求内容不是有效 JSON");
            return;
        }
        std::string key;
        if (!body.contains("chartId") || !body["chartId"].is_string() ||
            !base64UrlDecode(body["chartId"].get<std::string>(), key) || key.empty()) {
            jsonError(res, 400, "chartId 无效");
            return;
        }
        bool cleared = false;
        std::string saveError;
        bool saved = false;
        {
            std::unique_lock lock(libraryMutex_);
            cleared = library_.clearFolderCalibration(key);
            if (cleared) {
                saved = library_.saveMetadata(saveError);
            }
        }
        if (!cleared) {
            jsonError(res, 404, "该目录没有已保存的校准");
            return;
        }
        nlohmann::json out;
        out["ok"] = true;
        out["saved"] = saved;
        if (!saved) {
            out["warning"] = "校准已清除，但写入 chartmeta.json 失败: " + saveError;
        }
        jsonContent(res, out);
    });

    server.Post("/api/rescan", [this](const httplib::Request&, httplib::Response& res) {
        rescan();
        nlohmann::json out;
        out["ok"] = true;
        {
            std::shared_lock lock(libraryMutex_);
            out["charts"] = library_.entries().size();
            out["airports"] = library_.airports().size();
            out["library"] = libraryJson(library_);
        }
        jsonContent(res, out);
    });

    server.Get("/api/stats", [this](const httplib::Request&, httplib::Response& res) {
        const WebServerStats current = stats();
        nlohmann::json out;
        out["port"] = current.port;
        out["uptimeSec"] = current.uptimeSeconds;
        out["sseClients"] = current.sseClients;
        out["charts"] = current.charts;
        out["aptAirports"] = current.airportsInDatabase;
        out["workingSetMb"] = current.workingSetMb;
        out["privateMb"] = current.privateMb;
        out["handles"] = current.handles;
        out["render"] = renderStatsJson(current.render);
        {
            std::shared_lock lock(libraryMutex_);
            out["library"] = libraryJson(library_);
        }
        jsonContent(res, out);
    });

    server.Get("/api/health", [](const httplib::Request&, httplib::Response& res) {
        jsonContent(res, nlohmann::json{{"ok", true}});
    });

    server.Get("/api/security", [this](const httplib::Request&, httplib::Response& res) {
        const int httpsPort = secure_.load() ? port_.load() : 0;
        const int plainPort = httpPort_.load() > 0 ? httpPort_.load() : config_.port;
        nlohmann::json out;
        out["https"] = secure_.load();
        out["httpsPort"] = httpsPort;
        out["httpPort"] = plainPort;
        out["bind"] = config_.bindAddress;
        out["lanIp"] = lanIp_;
        out["url"] = lanUrl();
        out["localUrl"] =
            "http://127.0.0.1:" + std::to_string(plainPort) + "/";
        out["httpLanUrl"] =
            lanIp_.empty() ? ""
                           : "http://" + lanIp_ + ":" + std::to_string(plainPort) + "/";
        out["httpLocalOnly"] = config_.httpLocalOnly;
        out["caUrl"] = tls_.caPem.empty() ? "" : "/chartnav-ca.crt";
        out["caHttpUrl"] = (tls_.caPem.empty() || lanIp_.empty())
                               ? ""
                               : "http://" + lanIp_ + ":" + std::to_string(plainPort) +
                                     "/chartnav-ca.crt";
        out["caSha256"] = tls_.caSha256;
        out["leafSha256"] = tls_.leafSha256;
        out["leafNotAfter"] = tls_.leafNotAfter;
        out["sans"] = tls_.sans;
        nlohmann::json firewallPorts = nlohmann::json::array({plainPort});
        if (httpsPort > 0) {
            firewallPorts.push_back(httpsPort);
        }
        out["firewallPorts"] = std::move(firewallPorts);
        jsonContent(res, out);
    });

    server.Get("/chartnav-ca.crt", [this](const httplib::Request&, httplib::Response& res) {
        if (tls_.caPem.empty()) {
            jsonError(res, 404, "本机证书尚未生成");
            return;
        }
        res.set_header("Cache-Control", "no-store");
        res.set_header("Content-Disposition", "attachment; filename=\"chartnav-ca.crt\"");
        res.set_content(tls_.caPem, "application/x-x509-ca-cert");
    });

    server.Get(R"(/chart/([A-Za-z0-9_-]{1,2048}))",
                 [this](const httplib::Request& req, httplib::Response& res) {
                     std::string key;
                     if (!base64UrlDecode(req.matches[1].str(), key) || key.empty()) {
                         jsonError(res, 404, "航图不存在");
                         return;
                     }
                     ChartEntry entry;
                     bool found = false;
                     {
                         std::shared_lock lock(libraryMutex_);
                         if (const ChartEntry* current = library_.find(key)) {
                             entry = *current;
                             found = true;
                         }
                     }
                     if (!found) {
                         jsonError(res, 404, "航图不存在，可能刚被重新扫描");
                         return;
                     }
                     int page = 0;
                     if (req.has_param("page")) {
                         const std::string text = req.get_param_value("page");
                         int requested = 0;
                         const auto result =
                             std::from_chars(text.data(), text.data() + text.size(), requested);
                         if (result.ec != std::errc{} ||
                             result.ptr != text.data() + text.size() || requested < 1) {
                             jsonError(res, 400, "page 参数无效");
                             return;
                         }
                         page = requested - 1;
                     }
                     int width = config_.maxChartWidth;
                     if (req.has_param("w")) {
                         const std::string text = req.get_param_value("w");
                         int requested = 0;
                         const auto result =
                             std::from_chars(text.data(), text.data() + text.size(), requested);
                         if (result.ec != std::errc{} ||
                             result.ptr != text.data() + text.size()) {
                             jsonError(res, 400, "w 参数无效");
                             return;
                         }
                         width = std::clamp(requested, 512, config_.maxChartWidth);
                     }
                     std::string error;
                     auto future = render_.request(entry.path, entry.pdf, page, width, error);
                     if (!error.empty()) {
                         jsonError(res, render_.started() ? 404 : 503, error);
                         return;
                     }
                     if (future.wait_for(std::chrono::seconds(30)) !=
                         std::future_status::ready) {
                         jsonError(res, 504, "航图渲染超时");
                         return;
                     }
                     std::shared_ptr<const ChartImageData> image;
                     try {
                         image = future.get();
                     } catch (const std::exception& ex) {
                         jsonError(res, 500, ex.what());
                         return;
                     }
                     if (!image) {
                         const std::string reason = render_.lastRenderError();
                         jsonError(res, 422, reason.empty() ? "航图渲染失败" : reason);
                         return;
                     }
                     res.set_header("ETag", image->etag);
                     res.set_header("Cache-Control", "private, no-cache");
                     res.set_header("X-Chart-Pages", std::to_string(image->pageCount));
                     res.set_header("X-Chart-Width", std::to_string(image->width));
                     res.set_header("X-Chart-Height", std::to_string(image->height));
                     if (req.get_header_value("If-None-Match") == image->etag) {
                         res.status = 304;
                         return;
                     }
                     // The shared_ptr keeps the bytes alive until the response is
                     // finished; copying them per request would double the cost
                     // of every page view.
                     auto payload = image;
                     res.set_content_provider(
                         image->bytes.size(), image->contentType,
                         [payload](std::size_t offset, std::size_t length,
                                   httplib::DataSink& sink) {
                             if (offset >= payload->bytes.size()) {
                                 return false;
                             }
                             const std::size_t available = payload->bytes.size() - offset;
                             const std::size_t count = std::min(length, available);
                             return sink.write(
                                 reinterpret_cast<const char*>(payload->bytes.data() + offset),
                                 count);
                         });
                 });

    server.Get(R"(/.*)", [this](const httplib::Request& req, httplib::Response& res) {
        if (req.path.rfind("/api/", 0) == 0) {
            jsonError(res, 404, "接口不存在");
            return;
        }
        std::string relative;
        if (!staticPathToRelative(req.path, relative)) {
            res.status = 404;
            res.set_content("Not Found", "text/plain; charset=utf-8");
            return;
        }
        const std::filesystem::path file = config_.webDir / fsutil::pathFromUtf8(relative);
        std::ifstream input(file, std::ios::binary);
        if (!input) {
            res.status = 404;
            res.set_content("Not Found", "text/plain; charset=utf-8");
            return;
        }
        std::string content{std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>()};
        res.set_content(std::move(content), contentTypeFor(relative));
        res.set_header("Cache-Control", relative.starts_with("vendor/")
                                            ? "public, max-age=31536000, immutable"
                                            : "no-cache");
    });
}

WebServerStats WebServer::stats() const {
    WebServerStats stats;
    stats.port = port_.load();
    stats.uptimeSeconds = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() -
                                                         startedAt_)
            .count());
    stats.sseClients = telemetry_.clientCount();
    {
        std::shared_lock lock(libraryMutex_);
        stats.charts = library_.entries().size();
    }
    stats.airportsInDatabase = airports_.count();
    stats.render = render_.stats();

    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             sizeof(counters))) {
        stats.workingSetMb = counters.WorkingSetSize / (1024 * 1024);
        stats.privateMb = counters.PrivateUsage / (1024 * 1024);
    }
    DWORD handles = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &handles)) {
        stats.handles = handles;
    }
    return stats;
}

}  // namespace chartnav