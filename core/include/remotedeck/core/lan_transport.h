#pragma once

#include "remotedeck/core/interfaces.h"
#include "remotedeck/core/streamer_exports.h"
#include "remotedeck/protocol/wire_types.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace remotedeck {

// Authenticated M1 LAN UDP transport with:
//  - SipHash-2-4 packet MAC verification & anti-hijack peer locking
//  - Monotonic control sequence anti-replay protection
//  - Bounded MTU-safe video fragmentation & OOM-safe reassembly
//  - Automatic 5-second peer inactivity timeout (zero-load host sleep & safety unlock)
class REMOTEDECK_API LanUdpTransport {
public:
    using VideoFrameCallback = std::function<void(
        std::span<const uint8_t> frame_data, uint8_t flags, uint32_t frame_id, uint64_t ts_us)>;
    using AudioFrameCallback = std::function<void(
        std::span<const uint8_t> audio_data, uint64_t ts_us)>;
    using ControlPacketCallback = std::function<void(std::span<const uint8_t> payload)>;

    LanUdpTransport();
    ~LanUdpTransport();

    LanUdpTransport(const LanUdpTransport&) = delete;
    LanUdpTransport& operator=(const LanUdpTransport&) = delete;

    void SetAccessKey(std::string access_key);

    bool StartHost(uint16_t listen_port);
    bool StartHost(uint16_t listen_port, const std::string& bind_ip);
    bool StartController(const std::string& host_ip, uint16_t host_port);
    void Stop();

    bool SendVideoFrame(std::span<const uint8_t> nalu, uint8_t flags, uint64_t ts_us);
    bool SendAudioFrame(std::span<const uint8_t> audio_pkt, uint64_t ts_us);
    bool SendControlPayload(std::span<const uint8_t> payload);

    void SetVideoFrameCallback(VideoFrameCallback cb);
    void SetAudioFrameCallback(AudioFrameCallback cb);
    void SetControlPacketCallback(ControlPacketCallback cb);

    bool HasPeer() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace remotedeck
