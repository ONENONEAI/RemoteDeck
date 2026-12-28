#pragma once

#include "remotedeck/core/interfaces.h"
#include "remotedeck/core/streamer_exports.h"

#include <functional>
#include <span>
#include <string>
#include <vector>

namespace remotedeck {

struct IceServerConfig {
    std::vector<std::string> urls;
    std::string username;
    std::string credential;
};

enum class TransportRouteState {
    Disconnected,
    Gathering,
    DirectLan,
    DirectP2P,
    RelayedTurn,
    RelaySwitching,
};

// Custom libwebrtc PeerConnection adapter boundary (Route A).
// Compile with -DREMOTEDECK_WITH_LIBWEBRTC=ON once libwebrtc binaries are linked.
// Preserves ICE/STUN/TURN, DTLS-SRTP, DataChannel, Opus FEC/DTX, while injecting
// external zero-copy hardware encoders/decoders and unlocked custom bitrate caps.
class REMOTEDECK_API WebRtcTransportAdapter {
public:
    struct Callbacks {
        std::function<void(const std::string& sdp_type, const std::string& sdp)> on_local_sdp;
        std::function<void(const std::string& candidate, const std::string& mid, int mline_idx)> on_ice_candidate;
        std::function<void(TransportRouteState state)> on_route_changed;
        std::function<void(std::span<const uint8_t> data)> on_control_channel_msg;
        std::function<void(std::span<const uint8_t> data)> on_file_channel_msg;
    };

    WebRtcTransportAdapter();
    ~WebRtcTransportAdapter();

    bool Initialize(const std::vector<IceServerConfig>& ice_servers, Callbacks cbs);
    bool CreateOffer();
    bool SetRemoteDescription(const std::string& sdp_type, const std::string& sdp);
    bool AddRemoteIceCandidate(const std::string& candidate, const std::string& mid, int mline_idx);

    bool SendControlReliable(std::span<const uint8_t> bytes);
    bool SendFileChunk(std::span<const uint8_t> bytes);
    bool PushEncodedVideoFrame(std::span<const uint8_t> nalu, bool is_keyframe, uint64_t ts_us);

    void Close();
    bool IsLibWebRtcLinked() const;
    TransportRouteState RouteState() const { return route_state_; }

private:
    std::vector<IceServerConfig> ice_servers_;
    Callbacks cbs_{};
    TransportRouteState route_state_ = TransportRouteState::Disconnected;
    bool initialized_ = false;
};

} // namespace remotedeck
