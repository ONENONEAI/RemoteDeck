#include "remotedeck/core/streamer_exports.h"
#include "remotedeck/core/delay_diagnostics.h"
#include "remotedeck/core/interfaces.h"
#include "remotedeck/core/lan_transport.h"
#include "remotedeck/protocol/wire_types.h"

#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>

namespace remotedeck {

namespace {

uint64_t NowMicros() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

class DefaultControllerEngine final : public IControllerEngine {
public:
    DefaultControllerEngine() {
        lan_.SetVideoFrameCallback([this](std::span<const uint8_t> data, uint8_t flags, uint32_t /*fid*/, uint64_t ts_us) {
            VideoCodec codec = VideoCodec::H264;
            if (flags & static_cast<uint8_t>(protocol::PacketFlags::CodecAv1)) codec = VideoCodec::AV1;
            else if (flags & static_cast<uint8_t>(protocol::PacketFlags::CodecHevc)) codec = VideoCodec::H265;
            const bool is_idr = (flags & static_cast<uint8_t>(protocol::PacketFlags::KeyFrame)) != 0;

            EncodedVideoCallback cb;
            {
                std::lock_guard lk(cb_mu_);
                cb = video_cb_;
            }
            if (cb) {
                cb(data, codec, is_idr, ts_us);
            }
        });

        lan_.SetControlPacketCallback([this](std::span<const uint8_t> payload) {
            if (payload.empty()) return;
            const auto op = static_cast<protocol::ControlOpcode>(payload[0]);
            if (op == protocol::ControlOpcode::Pong && payload.size() >= sizeof(protocol::WirePingPongPacket)) {
                protocol::WirePingPongPacket pkt{};
                std::memcpy(&pkt, payload.data(), sizeof(pkt));
                const uint64_t now = NowMicros();
                if (now >= pkt.client_ts_us) {
                    const float rtt_ms = static_cast<float>(now - pkt.client_ts_us) / 1000.0f;
                    diag_.RecordNetworkMetrics(rtt_ms, 0.0f, "lan");
                }
            } else if (op == protocol::ControlOpcode::DisplayListResp &&
                       payload.size() >= sizeof(protocol::WireDisplayListHeader)) {
                protocol::WireDisplayListHeader hdr{};
                std::memcpy(&hdr, payload.data(), sizeof(hdr));
                std::vector<DisplayInfo> list;
                const size_t avail = (payload.size() - sizeof(hdr)) / sizeof(protocol::WireDisplayEntry);
                const size_t count = std::min<size_t>(hdr.count, avail);
                list.reserve(count);
                for (size_t i = 0; i < count; ++i) {
                    protocol::WireDisplayEntry e{};
                    std::memcpy(&e, payload.data() + sizeof(hdr) + i * sizeof(e), sizeof(e));
                    DisplayInfo info{};
                    info.id = e.id;
                    info.device_name = "屏幕 " + std::to_string(e.id);
                    info.x = e.x;
                    info.y = e.y;
                    info.width = e.width;
                    info.height = e.height;
                    info.refresh_hz = e.refresh_hz;
                    info.is_primary = (e.is_primary != 0);
                    info.hdr_capable = (e.hdr_capable != 0);
                    list.push_back(std::move(info));
                }
                DisplayListCallback cb;
                {
                    std::lock_guard lk(cb_mu_);
                    cb = display_cb_;
                }
                if (cb) {
                    cb(list, hdr.active_display_id);
                }
            }
        });
    }

    bool Connect(const std::string& session_json) override {
        std::string ip = "127.0.0.1";
        uint16_t port = protocol::kDefaultStreamPort;
        const auto colon = session_json.find(':');
        if (colon != std::string::npos && session_json.find('{') == std::string::npos) {
            ip = session_json.substr(0, colon);
            port = static_cast<uint16_t>(std::stoi(session_json.substr(colon + 1)));
        }
        if (!lan_.StartController(ip, port)) {
            return false;
        }
        // Immediately wake host peer learning, request display list, and request an IDR keyframe
        SendPing();
        RequestDisplayList();
        const uint8_t force_idr = static_cast<uint8_t>(protocol::ControlOpcode::ForceKeyFrame);
        lan_.SendControlPayload(std::span<const uint8_t>(&force_idr, 1));
        return true;
    }

    void Disconnect() override {
        lan_.Stop();
    }

    void SetEncodedVideoCallback(EncodedVideoCallback cb) override {
        std::lock_guard lk(cb_mu_);
        video_cb_ = std::move(cb);
    }

    void SetDisplayListCallback(DisplayListCallback cb) override {
        std::lock_guard lk(cb_mu_);
        display_cb_ = std::move(cb);
    }

    void RequestDisplayList() override {
        const uint8_t op = static_cast<uint8_t>(protocol::ControlOpcode::DisplayListReq);
        lan_.SendControlPayload(std::span<const uint8_t>(&op, 1));
    }

    void SendPing() override {
        protocol::WirePingPongPacket pkt{};
        pkt.opcode = static_cast<uint8_t>(protocol::ControlOpcode::Ping);
        pkt.client_ts_us = NowMicros();
        lan_.SendControlPayload(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt)));
    }

    void SendInput(const InputEvent& ev) override {
        protocol::WireInputPacket pkt{};
        pkt.opcode = static_cast<uint8_t>(protocol::ControlOpcode::InputEvent);
        pkt.kind = static_cast<uint8_t>(ev.type);
        pkt.pressed = ev.pressed ? 1 : 0;
        pkt.x = ev.x;
        pkt.y = ev.y;
        pkt.code = ev.code;
        pkt.client_ts_us = ev.timestamp_us;
        lan_.SendControlPayload(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt)));
    }

    void TriggerCtrlAltDel() override {
        const uint8_t op = static_cast<uint8_t>(protocol::ControlOpcode::TriggerCtrlAltDel);
        lan_.SendControlPayload(std::span<const uint8_t>(&op, 1));
    }

    void SetPrivacyScreen(bool enabled, bool block_local_input) override {
        protocol::WirePrivacyPacket pkt{};
        pkt.enabled = enabled ? 1 : 0;
        pkt.block_local_input = block_local_input ? 1 : 0;
        lan_.SendControlPayload(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt)));
    }

    void SendPowerAction(uint8_t action) override {
        protocol::WirePowerPacket pkt{};
        pkt.action = action;
        pkt.delay_seconds = 1;
        lan_.SendControlPayload(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt)));
    }

    void RequestDisplaySwitch(uint32_t display_id) override {
        protocol::WireSwitchDisplayPacket pkt{};
        pkt.display_id = display_id;
        lan_.SendControlPayload(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt)));
    }

    void RequestStreamConfig(const StreamConfig& cfg) override {
        protocol::WireReconfigurePacket pkt{};
        pkt.codec = static_cast<uint8_t>(cfg.codec);
        pkt.yuv444 = cfg.yuv444 ? 1 : 0;
        pkt.hdr10 = cfg.hdr10 ? 1 : 0;
        pkt.width = static_cast<uint16_t>(cfg.width);
        pkt.height = static_cast<uint16_t>(cfg.height);
        pkt.fps = static_cast<uint16_t>(cfg.fps);
        pkt.target_bitrate_kbps = cfg.target_bitrate_kbps;
        lan_.SendControlPayload(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt)));
    }

    DelayStats GetRealtimeStats() const override {
        return diag_.Snapshot();
    }

private:
    LanUdpTransport lan_;
    DelayDiagnostics diag_;
    std::mutex cb_mu_;
    EncodedVideoCallback video_cb_;
    DisplayListCallback display_cb_;
};

class DefaultControlledEngine final : public IControlledEngine {
public:
    bool StartSession(const std::string& /*session_json*/) override {
        return lan_.StartHost(protocol::kDefaultStreamPort);
    }

    void StopSession() override {
        lan_.Stop();
    }

    std::vector<DisplayInfo> GetDisplays() override { return {}; }
    bool SwitchDisplay(uint32_t /*display_id*/) override { return true; }
    bool ReconfigureStream(const StreamConfig& /*cfg*/) override { return true; }

private:
    LanUdpTransport lan_;
};

} // namespace

} // namespace remotedeck

extern "C" {

REMOTEDECK_API remotedeck::IControllerEngine* ExchangeControllerInterface() {
    static remotedeck::DefaultControllerEngine instance;
    return &instance;
}

REMOTEDECK_API remotedeck::IControlledEngine* ExchangeControlledInterface() {
    static remotedeck::DefaultControlledEngine instance;
    return &instance;
}

REMOTEDECK_API const char* RemoteDeckStreamerVersion() {
    return "RemoteDeck-Streamer/0.1.0-M1";
}

}
