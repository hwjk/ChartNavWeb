#include "server/NetworkInfo.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <algorithm>
#include <cstring>

namespace chartnav {

std::vector<std::string> localIPv4Addresses() {
    std::vector<std::string> result;
    ULONG size = 16 * 1024;
    std::vector<unsigned char> buffer(size);
    auto* addresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG status = GetAdaptersAddresses(AF_INET,
                                        GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                            GAA_FLAG_SKIP_DNS_SERVER,
                                        nullptr, addresses, &size);
    if (status == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        addresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        status = GetAdaptersAddresses(AF_INET,
                                      GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                          GAA_FLAG_SKIP_DNS_SERVER,
                                      nullptr, addresses, &size);
    }
    if (status != NO_ERROR) {
        return result;
    }
    for (auto* adapter = addresses; adapter != nullptr; adapter = adapter->Next) {
        if (adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK ||
            adapter->OperStatus != IfOperStatusUp) {
            continue;
        }
        for (auto* unicast = adapter->FirstUnicastAddress; unicast != nullptr;
             unicast = unicast->Next) {
            if (!unicast->Address.lpSockaddr ||
                unicast->Address.lpSockaddr->sa_family != AF_INET) {
                continue;
            }
            auto* ipv4 = reinterpret_cast<sockaddr_in*>(unicast->Address.lpSockaddr);
            char text[INET_ADDRSTRLEN] = {};
            if (InetNtopA(AF_INET, &ipv4->sin_addr, text, sizeof(text)) == nullptr) {
                continue;
            }
            if (std::strncmp(text, "127.", 4) == 0 || std::strcmp(text, "0.0.0.0") == 0) {
                continue;
            }
            result.emplace_back(text);
        }
    }
    std::sort(result.begin(), result.end(), [](const std::string& a, const std::string& b) {
        auto isPrivate = [](const std::string& ip) {
            return ip.rfind("192.168.", 0) == 0 || ip.rfind("10.", 0) == 0 ||
                   (ip.rfind("172.", 0) == 0);
        };
        const bool pa = isPrivate(a);
        const bool pb = isPrivate(b);
        if (pa != pb) {
            return pa;
        }
        return a < b;
    });
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

}  // namespace chartnav