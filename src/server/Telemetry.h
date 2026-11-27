#pragma once

#include "core/TelemetryIpc.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace chartnav {

nlohmann::json aircraftStateJson(const AircraftSnapshot& snapshot, std::int64_t timeMs);

// Fans the 10 Hz aircraft snapshot out to the browser over SSE. Each subscriber
// only keeps the newest snapshot: a phone that stalls for a second should see
// the current position on resume, not replay a backlog.
class TelemetryHub {
public:
    struct Client;

    static constexpr std::size_t kMaxClients = 8;

    TelemetryHub();
    ~TelemetryHub();

    TelemetryHub(const TelemetryHub&) = delete;
    TelemetryHub& operator=(const TelemetryHub&) = delete;

    void publish(const AircraftSnapshot& snapshot);
    AircraftSnapshot latest() const;
    nlohmann::json latestJson() const;

    // Returns nullptr and fills `error` when the subscriber limit is reached.
    std::shared_ptr<Client> addClient(std::string& error);
    // Blocks until a snapshot is available, the client is closed, or the
    // timeout expires (heartbeat comment in that case). False means disconnect.
    bool waitEvent(Client& client, std::string& out,
                   std::chrono::milliseconds timeout);
    void removeClient(const std::shared_ptr<Client>& client);
    std::size_t clientCount() const;

    void closeAll();
    // Re-arms the hub after closeAll(), so a plugin disable/enable cycle can
    // reuse the same hub for a fresh server instance.
    void reopen();

private:
    struct ClientState;

    mutable std::mutex mutex_;
    AircraftSnapshot latest_;
    nlohmann::json latestJson_ = nlohmann::json::object();
    std::string latestText_;
    std::vector<std::weak_ptr<Client>> clients_;
    bool closing_ = false;
    std::uint64_t sequence_ = 0;
    std::int64_t startTicks_ = 0;
};

}  // namespace chartnav