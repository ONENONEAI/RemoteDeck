#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace remotedeck {

struct DisplayInfo {
    uint32_t id = 0;
    std::string device_name;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t refresh_hz = 60;
    float dpi_scale = 1.0f;
    bool is_primary = false;
    bool hdr_capable = false;
};

struct CodecCapability {
    std::string gpu_name;
    uint32_t vendor_id = 0;
    std::string impl; // "nvenc" | "amf" | "qsv" | "mf_hw" | "openh264"
    bool h264 = true;
    bool h265 = false;
    bool av1 = false;
    bool yuv444 = false;
    bool bit10_hdr = false;
    uint32_t max_width = 3840;
    uint32_t max_height = 2160;
};

enum class VideoCodec : uint8_t {
    H264 = 0,
    H265 = 1,
    AV1 = 2,
};

struct StreamConfig {
    VideoCodec codec = VideoCodec::H264;
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t fps = 60;
    uint32_t target_bitrate_kbps = 12000;
    uint32_t max_bitrate_kbps = 30000;
    bool yuv444 = false;
    bool hdr10 = false;
};

struct GpuFrame {
    void* native_texture = nullptr; // Windows: ID3D11Texture2D*
    uint64_t timestamp_us = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool has_dirty_rects = true;
    bool is_hdr = false;
};

struct CursorUpdate {
    bool visible = true;
    bool position_updated = false;
    bool shape_updated = false;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t hotspot_x = 0;
    uint32_t hotspot_y = 0;
    uint64_t shape_hash = 0;
    std::vector<uint8_t> bgra_pixels;
};

struct InputEvent {
    enum class Type : uint8_t {
        MouseAbs = 1,
        MouseRel = 2,
        MouseBtn = 3,
        MouseWheel = 4,
        KeyHid = 5,
        TextUnicode = 6,
    } type = Type::MouseAbs;
    uint64_t timestamp_us = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t code = 0;
    bool pressed = false;
};

struct DelayStats {
    float capture_ms = 0.0f;
    float csc_ms = 0.0f;
    float encode_ms = 0.0f;
    float network_rtt_ms = 0.0f;
    float decode_ms = 0.0f;
    float render_ms = 0.0f;
    float packet_loss_pct = 0.0f;
    uint32_t current_fps = 0;
    uint32_t current_bitrate_kbps = 0;
    std::string route_type = "lan";       // "lan" | "p2p" | "relay"
    std::string bottleneck_hint = "none"; // "none" | "network_high_rtt" | "network_packet_loss" | "host_gpu_busy" | "client_decode_slow"
};

using FeatureMap = std::unordered_map<std::string, int32_t>;

class ICaptureSource {
public:
    virtual ~ICaptureSource() = default;
    virtual std::vector<DisplayInfo> EnumerateDisplays() = 0;
    virtual bool SwitchDisplay(uint32_t display_id) = 0;
    virtual bool AcquireFrame(GpuFrame& out_frame, CursorUpdate& out_cursor, uint32_t timeout_ms) = 0;
    virtual void ReleaseFrame() = 0;
    virtual void* NativeDevice() const = 0;
    virtual void* NativeContext() const = 0;
};

class IVideoEncoder {
public:
    virtual ~IVideoEncoder() = default;
    virtual bool Initialize(void* native_d3d11_device, const StreamConfig& cfg) = 0;
    virtual bool ReconfigureBitrate(uint32_t target_kbps, uint32_t fps) = 0;
    virtual void ForceKeyFrame() = 0;
    virtual bool Encode(
        const GpuFrame& frame,
        const std::function<void(std::span<const uint8_t> nalu, bool is_keyframe, uint64_t ts_us)>& on_encoded) = 0;
};

class IInputInjector {
public:
    virtual ~IInputInjector() = default;
    virtual void SetActiveDisplayRect(int32_t x, int32_t y, uint32_t w, uint32_t h) = 0;
    virtual void Inject(const InputEvent& ev) = 0;
    virtual void TriggerCtrlAltDel() = 0;
};

// Exported host-side engine boundary (streamer.dll)
class IControlledEngine {
public:
    virtual ~IControlledEngine() = default;
    virtual bool StartSession(const std::string& session_json) = 0;
    virtual void StopSession() = 0;
    virtual std::vector<DisplayInfo> GetDisplays() = 0;
    virtual bool SwitchDisplay(uint32_t display_id) = 0;
    virtual bool ReconfigureStream(const StreamConfig& cfg) = 0;
};

// Exported controller-side engine boundary (streamer.dll)
class IControllerEngine {
public:
    using EncodedVideoCallback = std::function<void(
        std::span<const uint8_t> nalu, VideoCodec codec, bool is_keyframe, uint64_t ts_us)>;
    using DisplayListCallback = std::function<void(
        const std::vector<DisplayInfo>& displays, uint32_t active_display_id)>;

    virtual ~IControllerEngine() = default;
    virtual bool Connect(const std::string& session_json) = 0;
    virtual void Disconnect() = 0;
    virtual void SetEncodedVideoCallback(EncodedVideoCallback cb) = 0;
    virtual void SetDisplayListCallback(DisplayListCallback cb) = 0;
    virtual void RequestDisplayList() = 0;
    virtual void SendPing() = 0;
    virtual void SendInput(const InputEvent& ev) = 0;
    virtual void TriggerCtrlAltDel() = 0;
    virtual void SetPrivacyScreen(bool enabled, bool block_local_input) = 0;
    virtual void SendPowerAction(uint8_t action) = 0; // 0=Lock, 1=Reboot, 2=Shutdown
    virtual void RequestDisplaySwitch(uint32_t display_id) = 0;
    virtual void RequestStreamConfig(const StreamConfig& cfg) = 0;
    virtual DelayStats GetRealtimeStats() const = 0;
};

} // namespace remotedeck
