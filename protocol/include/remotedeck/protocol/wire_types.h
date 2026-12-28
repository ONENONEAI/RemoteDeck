#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace remotedeck::protocol {

constexpr uint32_t kWireMagic = 0x52444B32u; // "RDK2" (authenticated v2 wire header)
constexpr uint16_t kMaxUdpPayloadBytes = 1300;
constexpr uint16_t kMaxVideoFragments = 4096;  // Hard cap (~5.3 MB max 4K IDR frame) against OOM
constexpr uint16_t kDefaultStreamPort = 48900;
constexpr uint16_t kLanDiscoveryPort = 48901;
constexpr std::string_view kDefaultLanAccessKey = "RemoteDeck-LAN-Default-Key-v1";

enum class ChannelId : uint8_t {
    ControlInput = 0,   // P0: Mouse/Keyboard/Hotkeys/SwitchDisplay/PingPong
    VideoStream = 1,    // P1: Annex-B H.264/H.265/AV1 fragments
    AudioStream = 2,    // P1: Opus frames
    FileTransfer = 3,   // P3: Reliable chunk transfer / Clipboard / ConPTY
    CursorUpdate = 4,   // P0: Hardware cursor shape & coordinates
};

enum class PacketFlags : uint8_t {
    None = 0,
    KeyFrame = 1 << 0,
    Hdr10 = 1 << 1,
    Yuv444 = 1 << 2,
    CodecHevc = 1 << 3,
    CodecAv1 = 1 << 4,
};

#pragma pack(push, 1)

// Authenticated 32-byte header with monotonic packet_seq (anti-replay) and SipHash-2-4 auth_tag
struct WirePacketHeader {
    uint32_t magic = kWireMagic;
    uint8_t channel = 0;
    uint8_t flags = 0;
    uint16_t frag_index = 0;
    uint16_t frag_count = 1;
    uint16_t payload_size = 0;
    uint32_t frame_id = 0;
    uint64_t timestamp_us = 0;
    uint32_t packet_seq = 0;
    uint32_t auth_tag = 0;
};

static_assert(sizeof(WirePacketHeader) == 32, "WirePacketHeader must stay 32 bytes");
static_assert(std::is_trivially_copyable_v<WirePacketHeader>);

enum class ControlOpcode : uint8_t {
    Ping = 1,
    Pong = 2,
    InputEvent = 10,
    DisplayListReq = 20,
    DisplayListResp = 21,
    SwitchDisplay = 22,
    ReconfigureStream = 23,
    ForceKeyFrame = 24,
    WindowListReq = 25,
    WindowListResp = 26,
    SwitchWindow = 27,
    TriggerCtrlAltDel = 30,
    SetPrivacyScreen = 31,
    PowerAction = 32,
    SetHostMute = 33,
    ClipboardGetReq = 34,
    ClipboardSet = 35,
    ClipboardData = 36,
    CursorState = 37,
    PrivacyState = 38,
};

enum class InputEventKind : uint8_t {
    MouseMoveAbsolute = 1,
    MouseMoveRelative = 2,
    MouseButton = 3,
    MouseWheel = 4,
    KeyHidScan = 5,
    TextUnicode = 6,
};

struct WirePingPongPacket {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::Ping);
    uint8_t reserved[7] = {0};
    uint64_t client_ts_us = 0;
};

static_assert(sizeof(WirePingPongPacket) == 16);

struct WireInputPacket {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::InputEvent);
    uint8_t kind = 0;
    uint8_t pressed = 0;
    uint8_t reserved = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t code = 0;
    uint64_t client_ts_us = 0;
};

static_assert(sizeof(WireInputPacket) == 24);

struct WireReconfigurePacket {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::ReconfigureStream);
    uint8_t codec = 0;
    uint8_t yuv444 = 0;
    uint8_t hdr10 = 0;
    uint16_t width = 1920;
    uint16_t height = 1080;
    uint16_t fps = 60;
    uint16_t reserved = 0;
    uint32_t target_bitrate_kbps = 12000;
};

struct WireSwitchDisplayPacket {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::SwitchDisplay);
    uint8_t reserved[3] = {0, 0, 0};
    uint32_t display_id = 0;
};

struct WirePrivacyPacket {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::SetPrivacyScreen);
    uint8_t enabled = 0;
    uint8_t block_local_input = 0;
    uint8_t reserved = 0;
};

struct WirePowerPacket {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::PowerAction);
    uint8_t action = 0;
    uint16_t delay_seconds = 1;
};

struct WireDisplayEntry {
    uint32_t id = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t refresh_hz = 60;
    uint8_t is_primary = 0;
    uint8_t hdr_capable = 0;
};

static_assert(sizeof(WireDisplayEntry) == 20);

struct WireDisplayListHeader {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::DisplayListResp);
    uint8_t count = 0;
    uint16_t active_display_id = 0;
};

struct WireWindowEntry {
    uint64_t hwnd = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    char title[64] = {0};
};

static_assert(sizeof(WireWindowEntry) == 84);

struct WireWindowListHeader {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::WindowListResp);
    uint8_t count = 0;
    uint16_t reserved = 0;
    uint64_t active_hwnd = 0;
};

struct WireSwitchWindowPacket {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::SwitchWindow);
    uint8_t reserved[3] = {0, 0, 0};
    uint64_t hwnd = 0; // 0 = restore full desktop
};

struct WireHostMutePacket {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::SetHostMute);
    uint8_t muted = 0;
    uint16_t reserved = 0;
};

struct WireClipboardHeader {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::ClipboardData);
    uint8_t chunk_meta = 0x80; // bit7 = is_final_chunk, bits0..6 = chunk_index (0..63, up to 64 KB)
    uint16_t text_len = 0;     // Followed immediately by UTF-8 bytes (<= 1024 bytes per chunk)
};

struct WireCursorStatePacket {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::CursorState);
    uint8_t visible = 1;
    uint8_t shape = 0; // 0 = arrow, 1 = ibeam, 2 = hand
    uint8_t reserved = 0;
    uint16_t norm_x = 32768;
    uint16_t norm_y = 32768;
    uint32_t reserved2 = 0;
};

static_assert(sizeof(WireCursorStatePacket) == 12);

struct WirePrivacyStatePacket {
    uint8_t opcode = static_cast<uint8_t>(ControlOpcode::PrivacyState);
    uint8_t enabled = 0;
    uint16_t reserved = 0;
};

static_assert(sizeof(WirePrivacyStatePacket) == 4);

enum class DiscoveryKind : uint8_t {
    ProbeRequest = 1,
    HostAnnounce = 2,
};

struct WireLanBeaconPacket {
    uint32_t magic = kWireMagic;
    uint8_t kind = static_cast<uint8_t>(DiscoveryKind::ProbeRequest);
    uint8_t display_count = 1;
    uint16_t stream_port = kDefaultStreamPort;
    uint8_t supports_h265 = 1;
    uint8_t supports_av1 = 0;
    uint8_t reserved[2] = {0, 0};
    char hostname[48] = {0};
    char os_label[32] = {0};
};

static_assert(sizeof(WireLanBeaconPacket) == 92);

#pragma pack(pop)

// Standard SipHash-2-4 PRF for fast cryptographic packet authentication
inline uint64_t Rotl64(uint64_t x, int b) {
    return (x << b) | (x >> (64 - b));
}

inline void SipRound(uint64_t& v0, uint64_t& v1, uint64_t& v2, uint64_t& v3) {
    v0 += v1; v1 = Rotl64(v1, 13); v1 ^= v0; v0 = Rotl64(v0, 32);
    v2 += v3; v3 = Rotl64(v3, 16); v3 ^= v2;
    v0 += v3; v3 = Rotl64(v3, 21); v3 ^= v0;
    v2 += v1; v1 = Rotl64(v1, 17); v1 ^= v2; v2 = Rotl64(v2, 32);
}

inline void DeriveSipKey128(std::string_view key, uint64_t& k0, uint64_t& k1) {
    k0 = 0x736f6d6570736575ULL;
    k1 = 0x646f72616e646f6dULL;
    for (size_t i = 0; i < key.size(); ++i) {
        const uint64_t b = static_cast<uint8_t>(key[i]);
        if (i & 1) k1 = (k1 * 1099511628211ULL) ^ b;
        else       k0 = (k0 * 1099511628211ULL) ^ b;
    }
}

inline uint32_t ComputePacketAuthTag(const WirePacketHeader& hdr_in,
                                     const uint8_t* payload,
                                     size_t payload_len,
                                     std::string_view access_key) {
    WirePacketHeader hdr = hdr_in;
    hdr.auth_tag = 0;

    uint64_t k0 = 0, k1 = 0;
    DeriveSipKey128(access_key, k0, k1);

    uint64_t v0 = 0x736f6d6570736575ULL ^ k0;
    uint64_t v1 = 0x646f72616e646f6dULL ^ k1;
    uint64_t v2 = 0x6c7967656e657261ULL ^ k0;
    uint64_t v3 = 0x7465646279746573ULL ^ k1;

    // Absorb 32-byte header (4 x uint64_t)
    const auto* hwords = reinterpret_cast<const uint8_t*>(&hdr);
    for (size_t off = 0; off < sizeof(hdr); off += 8) {
        uint64_t m = 0;
        std::memcpy(&m, hwords + off, 8);
        v3 ^= m;
        SipRound(v0, v1, v2, v3);
        SipRound(v0, v1, v2, v3);
        v0 ^= m;
    }

    // Absorb payload 8 bytes at a time
    const size_t full = (payload_len / 8) * 8;
    for (size_t off = 0; off < full; off += 8) {
        uint64_t m = 0;
        std::memcpy(&m, payload + off, 8);
        v3 ^= m;
        SipRound(v0, v1, v2, v3);
        SipRound(v0, v1, v2, v3);
        v0 ^= m;
    }

    uint64_t last = static_cast<uint64_t>((sizeof(hdr) + payload_len) & 0xFF) << 56;
    for (size_t i = full; i < payload_len; ++i) {
        last |= static_cast<uint64_t>(payload[i]) << ((i - full) * 8);
    }
    v3 ^= last;
    SipRound(v0, v1, v2, v3);
    SipRound(v0, v1, v2, v3);
    v0 ^= last;

    v2 ^= 0xFF;
    for (int r = 0; r < 4; ++r) SipRound(v0, v1, v2, v3);
    const uint64_t mac64 = v0 ^ v1 ^ v2 ^ v3;
    return static_cast<uint32_t>((mac64 >> 32) ^ (mac64 & 0xFFFFFFFFu));
}

} // namespace remotedeck::protocol
