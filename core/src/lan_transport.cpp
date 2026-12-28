#include "remotedeck/core/lan_transport.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using SocketHandle = SOCKET;
  constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
  #include <arpa/inet.h>
  #include <netinet/in.h>
  #include <sys/socket.h>
  #include <unistd.h>
  using SocketHandle = int;
  constexpr SocketHandle kInvalidSocket = -1;
#endif

namespace remotedeck {

namespace {

constexpr int64_t kPeerTimeoutMs = 5000;
constexpr size_t kMaxInFlightFrames = 8;

int64_t NowSteadyMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void CloseSocket(SocketHandle s) {
    if (s == kInvalidSocket) return;
#if defined(_WIN32)
    ::closesocket(s);
#else
    ::close(s);
#endif
}

bool SameEndpoint(const sockaddr_in& a, const sockaddr_in& b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

struct FrameAssembler {
    uint32_t frame_id = 0;
    uint8_t flags = 0;
    uint64_t ts_us = 0;
    uint16_t expected_frags = 0;
    uint16_t received_frags = 0;
    std::vector<std::vector<uint8_t>> chunks;
};

} // namespace

struct LanUdpTransport::Impl {
    SocketHandle sock = kInvalidSocket;
    bool is_host_mode = false;
    std::atomic<bool> running{false};
    std::atomic<bool> has_peer{false};
    std::atomic<int64_t> last_peer_rx_ms{0};
    std::atomic<uint32_t> next_frame_id{1};
    std::atomic<uint32_t> next_packet_seq{1};

    mutable std::mutex peer_mu;
    sockaddr_in peer_addr{};
    std::string access_key{protocol::kDefaultLanAccessKey};

    std::mutex cb_mu;
    VideoFrameCallback video_cb;
    AudioFrameCallback audio_cb;
    ControlPacketCallback control_cb;

    std::thread rx_thread;

#if defined(_WIN32)
    bool wsa_initialized = false;
#endif

    bool IsPeerAlive() const {
        if (!has_peer.load(std::memory_order_acquire)) return false;
        if (!is_host_mode) return true; // Controller explicitly targets configured host
        const int64_t last = last_peer_rx_ms.load(std::memory_order_acquire);
        return last > 0 && (NowSteadyMs() - last) <= kPeerTimeoutMs;
    }

    bool InitSockets() {
#if defined(_WIN32)
        if (!wsa_initialized) {
            WSADATA wsa{};
            if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
                return false;
            }
            wsa_initialized = true;
        }
#endif
        sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock == kInvalidSocket) {
            return false;
        }
        const int buf_size = 4 * 1024 * 1024;
        ::setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buf_size), sizeof(buf_size));
        ::setsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buf_size), sizeof(buf_size));

#if defined(_WIN32)
        DWORD tv = 100;
        ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
        timeval tv{0, 100000};
        ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
        return true;
    }

    void RxLoop() {
        std::vector<uint8_t> rx_buf(sizeof(protocol::WirePacketHeader) + protocol::kMaxUdpPayloadBytes + 64);
        std::unordered_map<uint32_t, FrameAssembler> in_flight;
        uint32_t newest_completed_frame = 0;
        uint32_t highest_ctrl_seq = 0;
        int64_t last_video_rx_ms = 0;

        std::string key_copy;
        {
            std::lock_guard lk(peer_mu);
            key_copy = access_key;
        }

        while (running.load(std::memory_order_relaxed)) {
            sockaddr_in from{};
#if defined(_WIN32)
            int from_len = sizeof(from);
            const int n = ::recvfrom(sock, reinterpret_cast<char*>(rx_buf.data()),
                                     static_cast<int>(rx_buf.size()), 0,
                                     reinterpret_cast<sockaddr*>(&from), &from_len);
#else
            socklen_t from_len = sizeof(from);
            const ssize_t n = ::recvfrom(sock, rx_buf.data(), rx_buf.size(), 0,
                                         reinterpret_cast<sockaddr*>(&from), &from_len);
#endif
            if (n < static_cast<int>(sizeof(protocol::WirePacketHeader))) {
                continue;
            }

            protocol::WirePacketHeader hdr{};
            std::memcpy(&hdr, rx_buf.data(), sizeof(hdr));
            if (hdr.magic != protocol::kWireMagic) {
                continue;
            }
            if (hdr.payload_size > protocol::kMaxUdpPayloadBytes ||
                static_cast<size_t>(n) < sizeof(hdr) + hdr.payload_size) {
                continue;
            }

            const uint8_t* payload_ptr = rx_buf.data() + sizeof(hdr);

            // SECURITY FIX #1: Verify cryptographic SipHash-2-4 authentication tag BEFORE trusting sender
            const uint32_t expected_tag = protocol::ComputePacketAuthTag(hdr, payload_ptr, hdr.payload_size, key_copy);
            if (hdr.auth_tag != expected_tag) {
                continue;
            }

            const int64_t now_ms = NowSteadyMs();

            // Anti-hijack peer lock: while an authenticated peer is active, ignore packets from other endpoints
            {
                std::lock_guard lk(peer_mu);
                const bool currently_active = has_peer.load(std::memory_order_relaxed) &&
                                              (!is_host_mode || (now_ms - last_peer_rx_ms.load(std::memory_order_relaxed)) <= kPeerTimeoutMs);
                if (currently_active && !SameEndpoint(peer_addr, from)) {
                    continue;
                }
                if (!currently_active) {
                    highest_ctrl_seq = 0; // Fresh session
                }
                peer_addr = from;
                last_peer_rx_ms.store(now_ms, std::memory_order_release);
                has_peer.store(true, std::memory_order_release);
            }

            const std::span<const uint8_t> payload(payload_ptr, hdr.payload_size);
            const auto ch = static_cast<protocol::ChannelId>(hdr.channel);

            if (ch == protocol::ChannelId::ControlInput) {
                // Anti-replay window for control commands: tolerate minor UDP reordering while blocking stale replays
                if (hdr.packet_seq != 0) {
                    if (hdr.packet_seq == 1 && highest_ctrl_seq > 10) {
                        highest_ctrl_seq = 0;
                    }
                    if (highest_ctrl_seq > 32 && hdr.packet_seq + 32 < highest_ctrl_seq &&
                        (highest_ctrl_seq - hdr.packet_seq) < 100000u) {
                        continue;
                    }
                    if (hdr.packet_seq > highest_ctrl_seq) {
                        highest_ctrl_seq = hdr.packet_seq;
                    }
                }

                ControlPacketCallback cb;
                {
                    std::lock_guard lk(cb_mu);
                    cb = control_cb;
                }
                if (cb) {
                    cb(payload);
                }
            } else if (ch == protocol::ChannelId::VideoStream) {
                // SECURITY FIX #3: Cap fragment count strictly against OOM amplification
                if (hdr.frag_count == 0 || hdr.frag_count > protocol::kMaxVideoFragments || hdr.frag_index >= hdr.frag_count) {
                    continue;
                }

                // BUG FIX #7: Reset stale frame filter on host restart (frame_id == 1) or >2s stream pause
                if (hdr.frame_id == 1 || (last_video_rx_ms > 0 && (now_ms - last_video_rx_ms) > 2000)) {
                    newest_completed_frame = 0;
                    in_flight.clear();
                }
                last_video_rx_ms = now_ms;

                if (newest_completed_frame > 0 && hdr.frame_id <= newest_completed_frame &&
                    (newest_completed_frame - hdr.frame_id) < 10000u) {
                    continue;
                }

                // SECURITY FIX #3: Evict oldest incomplete frame BEFORE inserting a new one
                if (in_flight.find(hdr.frame_id) == in_flight.end() && in_flight.size() >= kMaxInFlightFrames) {
                    auto oldest_it = in_flight.begin();
                    for (auto it = in_flight.begin(); it != in_flight.end(); ++it) {
                        if (it->first < oldest_it->first) {
                            oldest_it = it;
                        }
                    }
                    in_flight.erase(oldest_it);
                }

                auto& fa = in_flight[hdr.frame_id];
                if (fa.expected_frags == 0) {
                    fa.frame_id = hdr.frame_id;
                    fa.flags = hdr.flags;
                    fa.ts_us = hdr.timestamp_us;
                    fa.expected_frags = hdr.frag_count;
                    fa.chunks.resize(hdr.frag_count);
                } else if (fa.expected_frags != hdr.frag_count) {
                    continue;
                }

                if (fa.chunks[hdr.frag_index].empty()) {
                    fa.chunks[hdr.frag_index].assign(payload.begin(), payload.end());
                    fa.received_frags++;
                }

                if (fa.received_frags == fa.expected_frags) {
                    size_t total_bytes = 0;
                    for (const auto& c : fa.chunks) total_bytes += c.size();
                    std::vector<uint8_t> assembled;
                    assembled.reserve(total_bytes);
                    for (const auto& c : fa.chunks) {
                        assembled.insert(assembled.end(), c.begin(), c.end());
                    }

                    const uint8_t flags = fa.flags;
                    const uint32_t fid = fa.frame_id;
                    const uint64_t ts = fa.ts_us;
                    newest_completed_frame = fid;
                    in_flight.erase(fid);

                    VideoFrameCallback cb;
                    {
                        std::lock_guard lk(cb_mu);
                        cb = video_cb;
                    }
                    if (cb) {
                        cb(assembled, flags, fid, ts);
                    }
                }
            } else if (ch == protocol::ChannelId::AudioStream) {
                AudioFrameCallback cb;
                {
                    std::lock_guard lk(cb_mu);
                    cb = audio_cb;
                }
                if (cb) {
                    cb(payload, hdr.timestamp_us);
                }
            }
        }
    }

    bool SignAndSend(protocol::WirePacketHeader& hdr, const uint8_t* payload, size_t payload_len, std::vector<uint8_t>& scratch) {
        if (!IsPeerAlive() || sock == kInvalidSocket) {
            return false;
        }
        hdr.packet_seq = next_packet_seq.fetch_add(1, std::memory_order_relaxed);

        sockaddr_in dst{};
        std::string key_copy;
        {
            std::lock_guard lk(peer_mu);
            dst = peer_addr;
            key_copy = access_key;
        }
        hdr.auth_tag = protocol::ComputePacketAuthTag(hdr, payload, payload_len, key_copy);

        scratch.resize(sizeof(hdr) + payload_len);
        std::memcpy(scratch.data(), &hdr, sizeof(hdr));
        if (payload_len > 0) {
            std::memcpy(scratch.data() + sizeof(hdr), payload, payload_len);
        }

#if defined(_WIN32)
        const int sent = ::sendto(sock, reinterpret_cast<const char*>(scratch.data()),
                                  static_cast<int>(scratch.size()), 0,
                                  reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
#else
        const ssize_t sent = ::sendto(sock, scratch.data(), scratch.size(), 0,
                                      reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
#endif
        return sent == static_cast<decltype(sent)>(scratch.size());
    }
};

LanUdpTransport::LanUdpTransport() : impl_(std::make_unique<Impl>()) {}

LanUdpTransport::~LanUdpTransport() {
    Stop();
#if defined(_WIN32)
    if (impl_ && impl_->wsa_initialized) {
        ::WSACleanup();
    }
#endif
}

void LanUdpTransport::SetAccessKey(std::string access_key) {
    if (access_key.empty()) return;
    std::lock_guard lk(impl_->peer_mu);
    impl_->access_key = std::move(access_key);
}

bool LanUdpTransport::StartHost(uint16_t listen_port) {
    return StartHost(listen_port, "0.0.0.0");
}

bool LanUdpTransport::StartHost(uint16_t listen_port, const std::string& bind_ip) {
    Stop();
    impl_->is_host_mode = true;
    if (!impl_->InitSockets()) {
        return false;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    if (!bind_ip.empty() && bind_ip != "0.0.0.0") {
        if (::inet_pton(AF_INET, bind_ip.c_str(), &addr.sin_addr) != 1) {
            CloseSocket(impl_->sock);
            impl_->sock = kInvalidSocket;
            return false;
        }
    }
    addr.sin_port = htons(listen_port);
    if (::bind(impl_->sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        CloseSocket(impl_->sock);
        impl_->sock = kInvalidSocket;
        return false;
    }
    impl_->running.store(true);
    impl_->rx_thread = std::thread([this] { impl_->RxLoop(); });
    return true;
}

bool LanUdpTransport::StartController(const std::string& host_ip, uint16_t host_port) {
    Stop();
    impl_->is_host_mode = false;
    impl_->next_packet_seq.store(1, std::memory_order_relaxed);
    if (!impl_->InitSockets()) {
        return false;
    }
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(host_port);
    if (::inet_pton(AF_INET, host_ip.c_str(), &dst.sin_addr) != 1) {
        CloseSocket(impl_->sock);
        impl_->sock = kInvalidSocket;
        return false;
    }
    {
        std::lock_guard lk(impl_->peer_mu);
        impl_->peer_addr = dst;
        impl_->last_peer_rx_ms.store(NowSteadyMs(), std::memory_order_release);
        impl_->has_peer.store(true, std::memory_order_release);
    }
    impl_->running.store(true);
    impl_->rx_thread = std::thread([this] { impl_->RxLoop(); });
    return true;
}

void LanUdpTransport::Stop() {
    if (!impl_) return;
    impl_->running.store(false);
    if (impl_->rx_thread.joinable()) {
        impl_->rx_thread.join();
    }
    CloseSocket(impl_->sock);
    impl_->sock = kInvalidSocket;
    impl_->has_peer.store(false);
    impl_->last_peer_rx_ms.store(0);
}

bool LanUdpTransport::SendVideoFrame(std::span<const uint8_t> nalu, uint8_t flags, uint64_t ts_us) {
    if (nalu.empty() || !HasPeer()) {
        return false;
    }
    const size_t max_chunk = protocol::kMaxUdpPayloadBytes;
    const size_t raw_frags = (nalu.size() + max_chunk - 1) / max_chunk;
    if (raw_frags > protocol::kMaxVideoFragments) {
        return false;
    }

    const uint32_t frame_id = impl_->next_frame_id.fetch_add(1, std::memory_order_relaxed);
    const uint16_t frag_count = static_cast<uint16_t>(raw_frags);

    std::vector<uint8_t> scratch;
    scratch.reserve(sizeof(protocol::WirePacketHeader) + max_chunk);
    bool all_ok = true;

    for (uint16_t i = 0; i < frag_count; ++i) {
        const size_t offset = static_cast<size_t>(i) * max_chunk;
        const size_t chunk_len = std::min(max_chunk, nalu.size() - offset);

        protocol::WirePacketHeader hdr{};
        hdr.magic = protocol::kWireMagic;
        hdr.channel = static_cast<uint8_t>(protocol::ChannelId::VideoStream);
        hdr.flags = flags;
        hdr.frag_index = i;
        hdr.frag_count = frag_count;
        hdr.payload_size = static_cast<uint16_t>(chunk_len);
        hdr.frame_id = frame_id;
        hdr.timestamp_us = ts_us;

        if (!impl_->SignAndSend(hdr, nalu.data() + offset, chunk_len, scratch)) {
            all_ok = false;
        }
    }
    return all_ok;
}

bool LanUdpTransport::SendAudioFrame(std::span<const uint8_t> audio_pkt, uint64_t ts_us) {
    if (audio_pkt.empty() || audio_pkt.size() > protocol::kMaxUdpPayloadBytes || !HasPeer()) {
        return false;
    }
    protocol::WirePacketHeader hdr{};
    hdr.magic = protocol::kWireMagic;
    hdr.channel = static_cast<uint8_t>(protocol::ChannelId::AudioStream);
    hdr.frag_index = 0;
    hdr.frag_count = 1;
    hdr.payload_size = static_cast<uint16_t>(audio_pkt.size());
    hdr.frame_id = 0;
    hdr.timestamp_us = ts_us;

    std::vector<uint8_t> scratch;
    return impl_->SignAndSend(hdr, audio_pkt.data(), audio_pkt.size(), scratch);
}

bool LanUdpTransport::SendControlPayload(std::span<const uint8_t> payload) {
    if (payload.empty() || payload.size() > protocol::kMaxUdpPayloadBytes || !HasPeer()) {
        return false;
    }
    protocol::WirePacketHeader hdr{};
    hdr.magic = protocol::kWireMagic;
    hdr.channel = static_cast<uint8_t>(protocol::ChannelId::ControlInput);
    hdr.frag_index = 0;
    hdr.frag_count = 1;
    hdr.payload_size = static_cast<uint16_t>(payload.size());
    hdr.frame_id = 0;
    hdr.timestamp_us = 0;

    std::vector<uint8_t> scratch;
    return impl_->SignAndSend(hdr, payload.data(), payload.size(), scratch);
}

void LanUdpTransport::SetVideoFrameCallback(VideoFrameCallback cb) {
    std::lock_guard lk(impl_->cb_mu);
    impl_->video_cb = std::move(cb);
}

void LanUdpTransport::SetAudioFrameCallback(AudioFrameCallback cb) {
    std::lock_guard lk(impl_->cb_mu);
    impl_->audio_cb = std::move(cb);
}

void LanUdpTransport::SetControlPacketCallback(ControlPacketCallback cb) {
    std::lock_guard lk(impl_->cb_mu);
    impl_->control_cb = std::move(cb);
}

bool LanUdpTransport::HasPeer() const {
    return impl_ && impl_->IsPeerAlive();
}

} // namespace remotedeck
