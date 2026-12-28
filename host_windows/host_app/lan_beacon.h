#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace remotedeck::win {

// Responds to UDP LAN discovery probes on port 48901 so Qt clients automatically
// discover online hosts on the same Wi-Fi/LAN without typing IP addresses.
class LanDiscoveryBeacon {
public:
    LanDiscoveryBeacon() = default;
    ~LanDiscoveryBeacon();

    bool Start(uint16_t stream_port, uint8_t display_count, bool supports_h265, bool supports_av1);
    void Stop();

private:
    void Loop(uint16_t stream_port, uint8_t display_count, bool supports_h265, bool supports_av1);

    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace remotedeck::win
