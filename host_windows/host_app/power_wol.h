#pragma once

#include <string>

namespace remotedeck::win {

// Handles privileged local power actions (lock/reboot/shutdown) and Wake-on-LAN
// Magic Packet broadcasting for waking sibling offline hosts on the same LAN subnet.
class PowerAndWolController {
public:
    static bool LockWorkstation();
    static bool RebootSystem(uint32_t delay_seconds = 1);
    static bool ShutdownSystem(uint32_t delay_seconds = 1);

    // Broadcasts standard 102-byte Wake-on-LAN Magic Packet (6x 0xFF + 16x MAC) to UDP port 9.
    // mac_address accepts "AA:BB:CC:DD:EE:FF" or "AA-BB-CC-DD-EE-FF".
    static bool SendWakeOnLan(const std::string& mac_address, const std::string& broadcast_ip = "255.255.255.255");
};

} // namespace remotedeck::win
