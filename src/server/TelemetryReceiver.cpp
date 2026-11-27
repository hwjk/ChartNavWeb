#include "server/TelemetryReceiver.h"

#include "core/TelemetryIpc.h"
#include "server/Log.h"

#include <winsock2.h>

#include <chrono>
#include <cstdio>
#include <exception>
#include <thread>

namespace chartnav {
namespace {

std::string socketError(const char* action, int code) {
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer), "%s failed (Winsock error %d)", action, code);
    return buffer;
}

}  // namespace

TelemetryReceiver::~TelemetryReceiver() {
    stop();
}

bool TelemetryReceiver::start(std::uint16_t port, TelemetryHub& hub, std::string& error) {
    error.clear();
    if (running_.load()) {
        return true;
    }
    if (port == 0) {
        error = "遥测端口无效";
        return false;
    }

    WSADATA data{};
    const int startup = WSAStartup(MAKEWORD(2, 2), &data);
    if (startup != 0) {
        error = socketError("WSAStartup", startup);
        return false;
    }
    wsaStarted_ = true;

    const SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        error = socketError("socket", WSAGetLastError());
        WSACleanup();
        wsaStarted_ = false;
        return false;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(sock, reinterpret_cast<const sockaddr*>(&address),
             static_cast<int>(sizeof(address))) == SOCKET_ERROR) {
        error = socketError("bind 127.0.0.1", WSAGetLastError());
        closesocket(sock);
        WSACleanup();
        wsaStarted_ = false;
        return false;
    }

    const DWORD timeoutMs = 500;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs),
               static_cast<int>(sizeof(timeoutMs)));

    socket_ = static_cast<std::uintptr_t>(sock);
    port_ = port;
    hub_ = &hub;
    running_.store(true, std::memory_order_relaxed);
    try {
        thread_ = std::thread([this] { loop(); });
    } catch (const std::exception& ex) {
        running_.store(false, std::memory_order_relaxed);
        socket_ = static_cast<std::uintptr_t>(~std::uintptr_t{0});
        hub_ = nullptr;
        closesocket(sock);
        WSACleanup();
        wsaStarted_ = false;
        error = std::string("无法启动遥测接收线程: ") + ex.what();
        return false;
    }
    return true;
}

void TelemetryReceiver::stop() {
    running_.store(false, std::memory_order_relaxed);
    if (thread_.joinable()) {
        thread_.join();
    }
    if (socket_ != static_cast<std::uintptr_t>(~std::uintptr_t{0})) {
        closesocket(static_cast<SOCKET>(socket_));
        socket_ = static_cast<std::uintptr_t>(~std::uintptr_t{0});
    }
    if (wsaStarted_) {
        WSACleanup();
        wsaStarted_ = false;
    }
    hub_ = nullptr;
    port_ = 0;
}

void TelemetryReceiver::loop() {
    using Clock = std::chrono::steady_clock;
    Clock::time_point lastPacket{};
    bool gotPacket = false;
    bool stalePublished = false;
    bool connected = false;

    while (running_.load(std::memory_order_relaxed)) {
        TelemetryPacket packet{};
        sockaddr_in from{};
        int fromLength = sizeof(from);
        const int received =
            recvfrom(static_cast<SOCKET>(socket_), reinterpret_cast<char*>(&packet),
                     static_cast<int>(sizeof(packet)), 0,
                     reinterpret_cast<sockaddr*>(&from), &fromLength);
        const Clock::time_point now = Clock::now();

        if (received > 0) {
            AircraftSnapshot snapshot;
            if (!telemetryPacketToSnapshot(packet, snapshot)) {
                continue;
            }
            if (!connected) {
                logInfo("Aircraft telemetry connected on udp://127.0.0.1:%u",
                        static_cast<unsigned>(port_));
                connected = true;
            } else if (stalePublished) {
                logInfo("Aircraft telemetry reconnected");
            }
            hub_->publish(snapshot);
            lastPacket = now;
            gotPacket = true;
            stalePublished = false;
            continue;
        }
        if (received == 0) {
            continue;
        }

        const int code = WSAGetLastError();
        if (code == WSAETIMEDOUT || code == WSAEWOULDBLOCK) {
            if (gotPacket && !stalePublished &&
                now - lastPacket >= std::chrono::milliseconds(kTelemetryStaleMs)) {
                hub_->publish(AircraftSnapshot{});
                stalePublished = true;
                logInfo("Aircraft telemetry stopped; waiting for the X-Plane plugin");
            }
            continue;
        }
        if (code == WSAEINTR) {
            continue;
        }
        logWarn("Telemetry receive failed (Winsock error %d)", code);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

}  // namespace chartnav