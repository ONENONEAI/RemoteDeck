#include "remotedeck/core/webrtc_transport.h"

namespace remotedeck {

WebRtcTransportAdapter::WebRtcTransportAdapter() = default;

WebRtcTransportAdapter::~WebRtcTransportAdapter() {
    Close();
}

bool WebRtcTransportAdapter::Initialize(const std::vector<IceServerConfig>& ice_servers, Callbacks cbs) {
    ice_servers_ = ice_servers;
    cbs_ = std::move(cbs);
    initialized_ = true;
    route_state_ = TransportRouteState::Gathering;
    if (cbs_.on_route_changed) {
        cbs_.on_route_changed(route_state_);
    }
#if defined(REMOTEDECK_WITH_LIBWEBRTC)
    // Hook point: Create webrtc::PeerConnectionFactory with:
    //  - Custom ExternalVideoEncoderFactory (DXGI -> NVENC/AMF/QSV zero-copy)
    //  - Custom ExternalVideoDecoderFactory (D3D11VA / VideoToolbox)
    //  - Built-in Opus AudioEncoder/Decoder with FEC + DTX
    //  - Dual DataChannels: "control_p0" (ordered, maxRetransmits=null) and "file_p3"
    return true;
#else
    return true;
#endif
}

bool WebRtcTransportAdapter::CreateOffer() {
    if (!initialized_) return false;
#if defined(REMOTEDECK_WITH_LIBWEBRTC)
    // Trigger PeerConnection::CreateOffer and dispatch SDP via cbs_.on_local_sdp
    return true;
#else
    return false;
#endif
}

bool WebRtcTransportAdapter::SetRemoteDescription(const std::string& /*sdp_type*/, const std::string& /*sdp*/) {
    if (!initialized_) return false;
#if defined(REMOTEDECK_WITH_LIBWEBRTC)
    return true;
#else
    return false;
#endif
}

bool WebRtcTransportAdapter::AddRemoteIceCandidate(const std::string& /*candidate*/,
                                                   const std::string& /*mid*/,
                                                   int /*mline_idx*/) {
    if (!initialized_) return false;
#if defined(REMOTEDECK_WITH_LIBWEBRTC)
    return true;
#else
    return false;
#endif
}

bool WebRtcTransportAdapter::SendControlReliable(std::span<const uint8_t> /*bytes*/) {
    return initialized_ && IsLibWebRtcLinked();
}

bool WebRtcTransportAdapter::SendFileChunk(std::span<const uint8_t> /*bytes*/) {
    return initialized_ && IsLibWebRtcLinked();
}

bool WebRtcTransportAdapter::PushEncodedVideoFrame(std::span<const uint8_t> /*nalu*/,
                                                   bool /*is_keyframe*/,
                                                   uint64_t /*ts_us*/) {
    return initialized_ && IsLibWebRtcLinked();
}

void WebRtcTransportAdapter::Close() {
    if (initialized_) {
        initialized_ = false;
        route_state_ = TransportRouteState::Disconnected;
        if (cbs_.on_route_changed) {
            cbs_.on_route_changed(route_state_);
        }
    }
}

bool WebRtcTransportAdapter::IsLibWebRtcLinked() const {
#if defined(REMOTEDECK_WITH_LIBWEBRTC)
    return true;
#else
    return false;
#endif
}

} // namespace remotedeck
