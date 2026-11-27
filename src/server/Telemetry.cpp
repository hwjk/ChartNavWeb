#include "server/Telemetry.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>

namespace chartnav {

struct TelemetryHub::Client {
    std::mutex mutex;
    std::condition_variable_any cv;
    std::string pending;
    bool closed = false;
};

namespace {

double roundTo(double value, int digits) {
    const double scale = std::pow(10.0, digits);
    return std::round(value * scale) / scale;
}

std::int64_t steadyMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

nlohmann::json aircraftStateJson(const AircraftSnapshot& snapshot, std::int64_t timeMs) {
    nlohmann::json aircraft;
    aircraft["valid"] = snapshot.valid;
    aircraft["lat"] = roundTo(snapshot.latitude, 7);
    aircraft["lon"] = roundTo(snapshot.longitude, 7);
    aircraft["heading"] = roundTo(snapshot.headingTrueDeg, 1);
    aircraft["gs"] = roundTo(snapshot.groundspeedMps, 2);
    aircraft["agl"] = roundTo(snapshot.aglFeet, 0);
    aircraft["onGround"] = snapshot.onGround;

    nlohmann::json nearest;
    nearest["icao"] = snapshot.nearestIcao;
    nearest["distanceNm"] = roundTo(snapshot.nearestDistanceNm, 3);

    nlohmann::json root;
    root["aircraft"] = std::move(aircraft);
    root["nearest"] = std::move(nearest);
    root["fmsDestination"] = snapshot.fmsDestination;
    root["timeMs"] = timeMs;
    return root;
}

TelemetryHub::TelemetryHub() : startTicks_(steadyMillis()) {}

TelemetryHub::~TelemetryHub() {
    closeAll();
}

void TelemetryHub::publish(const AircraftSnapshot& snapshot) {
    const std::int64_t timeMs = steadyMillis() - startTicks_;
    auto json = aircraftStateJson(snapshot, timeMs);
    const std::string text = json.dump();

    std::vector<std::shared_ptr<Client>> live;
    {
        std::lock_guard lock(mutex_);
        latest_ = snapshot;
        latestJson_ = json;
        latestText_ = text;
        ++sequence_;
        live.reserve(clients_.size());
        for (auto& weak : clients_) {
            if (auto client = weak.lock()) {
                live.push_back(std::move(client));
            }
        }
        clients_.erase(
            std::remove_if(clients_.begin(), clients_.end(),
                           [](const std::weak_ptr<Client>& weak) { return weak.expired(); }),
            clients_.end());
    }
    for (const auto& client : live) {
        std::lock_guard lock(client->mutex);
        if (!client->closed) {
            client->pending = "data: " + text + "\n\n";
        }
        client->cv.notify_all();
    }
}

AircraftSnapshot TelemetryHub::latest() const {
    std::lock_guard lock(mutex_);
    return latest_;
}

nlohmann::json TelemetryHub::latestJson() const {
    std::lock_guard lock(mutex_);
    return latestJson_;
}

std::shared_ptr<TelemetryHub::Client> TelemetryHub::addClient(std::string& error) {
    error.clear();
    std::lock_guard lock(mutex_);
    if (closing_) {
        error = "服务正在关闭";
        return nullptr;
    }
    if (clients_.size() >= kMaxClients) {
        error = "同时连接的设备过多";
        return nullptr;
    }
    auto client = std::make_shared<Client>();
    if (!latestText_.empty()) {
        client->pending = "data: " + latestText_ + "\n\n";
    } else {
        client->pending = ": connected\n\n";
    }
    clients_.push_back(client);
    return client;
}

bool TelemetryHub::waitEvent(Client& client, std::string& out,
                             std::chrono::milliseconds timeout) {
    std::unique_lock lock(client.mutex);
    const bool ready = client.cv.wait_for(lock, timeout, [&] {
        return client.closed || !client.pending.empty();
    });
    if (client.closed) {
        return false;
    }
    if (!ready) {
        out = ": ping\n\n";
        return true;
    }
    out = std::move(client.pending);
    client.pending.clear();
    return true;
}

void TelemetryHub::removeClient(const std::shared_ptr<Client>& client) {
    if (!client) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        clients_.erase(std::remove_if(clients_.begin(), clients_.end(),
                                      [&](const std::weak_ptr<Client>& weak) {
                                          const auto current = weak.lock();
                                          return !current || current == client;
                                      }),
                       clients_.end());
    }
    std::lock_guard lock(client->mutex);
    client->closed = true;
    client->cv.notify_all();
}

std::size_t TelemetryHub::clientCount() const {
    std::lock_guard lock(mutex_);
    std::size_t count = 0;
    for (const auto& weak : clients_) {
        if (!weak.expired()) {
            ++count;
        }
    }
    return count;
}

void TelemetryHub::reopen() {
    std::lock_guard lock(mutex_);
    closing_ = false;
}

void TelemetryHub::closeAll() {
    std::vector<std::shared_ptr<Client>> live;
    {
        std::lock_guard lock(mutex_);
        closing_ = true;
        for (auto& weak : clients_) {
            if (auto client = weak.lock()) {
                live.push_back(std::move(client));
            }
        }
        clients_.clear();
    }
    for (const auto& client : live) {
        std::lock_guard lock(client->mutex);
        client->closed = true;
        client->cv.notify_all();
    }
}

}  // namespace chartnav