#include "lan_beacon.h"
#include "remotedeck/protocol/wire_types.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstring>

namespace remotedeck::win {

LanDiscoveryBeacon::~LanDiscoveryBeacon() {
    Stop();
}

bool LanDiscoveryBeacon::Start(uint16_t stream_port, uint8_t display_count, bool supports_h265, bool supports_av1) {
    Stop();
    running_.store(true);
    thread_ = std::thread([this, stream_port, display_count, supports_h265, supports_av1] {
        Loop(stream_port, display_count, supports_h265, supports_av1);
    });
    return true;
}

void LanDiscoveryBeacon::Stop() {
    running_.store(false);
    if (thread_.joinable()) {
        thread_.join();
    }
}

void LanDiscoveryBeacon::Loop(uint16_t stream_port, uint8_t display_count, bool supports_h265, bool supports_av1) {
    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;

    SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        ::WSACleanup();
        return;
    }

    const int reuse = 1;
    ::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
    const DWORD timeout_ms = 250;
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(protocol::kLanDiscoveryPort);

    if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::closesocket(sock);
        ::WSACleanup();
        return;
    }

    char host_name[48]{};
    DWORD host_len = sizeof(host_name) - 1;
    if (!::GetComputerNameA(host_name, &host_len)) {
        std::strncpy(host_name, "Windows-PC", sizeof(host_name) - 1);
    }

    protocol::WireLanBeaconPacket announce{};
    announce.magic = protocol::kWireMagic;
    announce.kind = static_cast<uint8_t>(protocol::DiscoveryKind::HostAnnounce);
    announce.display_count = display_count;
    announce.stream_port = stream_port;
    announce.supports_h265 = supports_h265 ? 1 : 0;
    announce.supports_av1 = supports_av1 ? 1 : 0;
    std::strncpy(announce.hostname, host_name, sizeof(announce.hostname) - 1);
    std::strncpy(announce.os_label, "Windows 11", sizeof(announce.os_label) - 1);

    protocol::WireLanBeaconPacket req{};
    while (running_.load(std::memory_order_relaxed)) {
        sockaddr_in from{};
        int from_len = sizeof(from);
        const int n = ::recvfrom(sock, reinterpret_cast<char*>(&req), sizeof(req), 0,
                                 reinterpret_cast<sockaddr*>(&from), &from_len);
        if (n >= static_cast<int>(sizeof(req)) &&
            req.magic == protocol::kWireMagic &&
            req.kind == static_cast<uint8_t>(protocol::DiscoveryKind::ProbeRequest)) {
            ::sendto(sock, reinterpret_cast<const char*>(&announce), sizeof(announce), 0,
                     reinterpret_cast<sockaddr*>(&from), from_len);
        }
    }

    ::closesocket(sock);
    ::WSACleanup();
}

} // namespace remotedeck::win
