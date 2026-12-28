#include "power_wol.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <array>
#include <cctype>
#include <cstring>

namespace remotedeck::win {

namespace {

bool EnableShutdownPrivilege() {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_PRIVILEGES tp{};
    const bool ok = ::LookupPrivilegeValueW(nullptr, L"SeShutdownPrivilege", &tp.Privileges[0].Luid) != FALSE;
    if (ok) {
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        ::AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr);
    }
    ::CloseHandle(token);
    return ok && (::GetLastError() == ERROR_SUCCESS);
}

bool ParseMacAddress(const std::string& mac_str, std::array<uint8_t, 6>& out) {
    std::string hex;
    hex.reserve(12);
    for (char c : mac_str) {
        if (std::isxdigit(static_cast<unsigned char>(c))) {
            hex.push_back(c);
        }
    }
    if (hex.size() != 12) return false;
    for (size_t i = 0; i < 6; ++i) {
        out[i] = static_cast<uint8_t>(std::stoul(hex.substr(i * 2, 2), nullptr, 16));
    }
    return true;
}

} // namespace

bool PowerAndWolController::LockWorkstation() {
    return ::LockWorkStation() != FALSE;
}

bool PowerAndWolController::RebootSystem(uint32_t delay_seconds) {
    EnableShutdownPrivilege();
    wchar_t msg[] = L"RemoteDeck 正在执行远程重启...";
    return ::InitiateSystemShutdownExW(
        nullptr, msg, delay_seconds, TRUE, TRUE,
        SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_MAINTENANCE) != FALSE;
}

bool PowerAndWolController::ShutdownSystem(uint32_t delay_seconds) {
    EnableShutdownPrivilege();
    wchar_t msg[] = L"RemoteDeck 正在执行远程关机...";
    return ::InitiateSystemShutdownExW(
        nullptr, msg, delay_seconds, TRUE, FALSE,
        SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_MAINTENANCE) != FALSE;
}

bool PowerAndWolController::SendWakeOnLan(const std::string& mac_address, const std::string& broadcast_ip) {
    std::array<uint8_t, 6> mac{};
    if (!ParseMacAddress(mac_address, mac)) {
        return false;
    }

    // Standard 102-byte Magic Packet: 6 bytes of 0xFF followed by 16 repetitions of MAC
    std::array<uint8_t, 102> magic{};
    std::memset(magic.data(), 0xFF, 6);
    for (size_t i = 0; i < 16; ++i) {
        std::memcpy(magic.data() + 6 + i * 6, mac.data(), 6);
    }

    WSADATA wsa{};
    const bool wsa_ok = (::WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        if (wsa_ok) ::WSACleanup();
        return false;
    }

    const BOOL bcast = TRUE;
    ::setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bcast), sizeof(bcast));

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(9);
    if (::inet_pton(AF_INET, broadcast_ip.c_str(), &dst.sin_addr) != 1) {
        dst.sin_addr.s_addr = INADDR_BROADCAST;
    }

    // Transmit 3 times across 20ms for UDP broadcast reliability
    bool any_ok = false;
    for (int i = 0; i < 3; ++i) {
        if (::sendto(sock, reinterpret_cast<const char*>(magic.data()), static_cast<int>(magic.size()), 0,
                     reinterpret_cast<const sockaddr*>(&dst), sizeof(dst)) == static_cast<int>(magic.size())) {
            any_ok = true;
        }
    }

    ::closesocket(sock);
    if (wsa_ok) ::WSACleanup();
    return any_ok;
}

} // namespace remotedeck::win
