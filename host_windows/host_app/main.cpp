#include "audio_wasapi.h"
#include "clipboard_sync.h"
#include "d3d11_csc.h"
#include "dxgi_capturer.h"
#include "host_audio_mute.h"
#include "input_injector_win32.h"
#include "lan_beacon.h"
#include "mf_hw_encoder.h"
#include "mmcss_guard.h"
#include "power_wol.h"
#include "privacy_screen.h"
#include "window_manager.h"

#include "remotedeck/core/delay_diagnostics.h"
#include "remotedeck/core/feature_flags.h"
#include "remotedeck/core/lan_transport.h"
#include "remotedeck/protocol/wire_types.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

namespace {

std::atomic<bool> g_running{true};

BOOL WINAPI ConsoleCtrlHandler(DWORD signal) {
    if (signal == CTRL_C_EVENT || signal == CTRL_BREAK_EVENT || signal == CTRL_CLOSE_EVENT) {
        g_running.store(false);
        return TRUE;
    }
    return FALSE;
}

void RunIsolatedCodecDetector() {
    wchar_t exe_path[MAX_PATH]{};
    ::GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    std::wstring dir(exe_path);
    const auto slash = dir.find_last_of(L"\\/");
    std::wstring detector = (slash != std::wstring::npos ? dir.substr(0, slash + 1) : L"") + L"CodecDetector.exe";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (::CreateProcessW(detector.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        ::WaitForSingleObject(pi.hProcess, 5000);
        DWORD exit_code = 0;
        ::GetExitCodeProcess(pi.hProcess, &exit_code);
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
        std::cout << "[RemoteHost] Isolated CodecDetector exited with code " << exit_code << "\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ::SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

    uint16_t lan_port = 48900;
    std::string bind_ip = "0.0.0.0";
    bool enable_beacon = true;
    std::string access_code;
    remotedeck::StreamConfig cfg{};
    cfg.codec = remotedeck::VideoCodec::H264;
    cfg.fps = 60;
    cfg.target_bitrate_kbps = 28000;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--no-beacon") {
            enable_beacon = false;
        } else if (i + 1 < argc) {
            if (arg == "--lan-port") lan_port = static_cast<uint16_t>(std::stoi(argv[++i]));
            else if (arg == "--bind-ip") bind_ip = argv[++i];
            else if (arg == "--fps") cfg.fps = static_cast<uint32_t>(std::stoi(argv[++i]));
            else if (arg == "--bitrate") cfg.target_bitrate_kbps = static_cast<uint32_t>(std::stoi(argv[++i]));
            else if (arg == "--access-code") access_code = argv[++i];
            else if (arg == "--codec") {
                std::string c = argv[++i];
                if (c == "h265" || c == "hevc") cfg.codec = remotedeck::VideoCodec::H265;
                else if (c == "av1") cfg.codec = remotedeck::VideoCodec::AV1;
            }
        }
    }

    std::cout << "=== RemoteDeck Windows Host (M1 Zero-Copy Pipeline) ===\n";
    std::cout << "[RemoteHost] Local features: "
              << remotedeck::FeatureFlags::ToJson(remotedeck::FeatureFlags::LocalCapabilities()) << "\n";

    RunIsolatedCodecDetector();

    remotedeck::win::DxgiCapturer capturer;
    const auto displays = capturer.EnumerateDisplays();
    if (displays.empty()) {
        std::cerr << "[RemoteHost] No active desktop display found.\n";
        ::CoUninitialize();
        return 1;
    }

    std::cout << "[RemoteHost] Detected " << displays.size() << " display(s):\n";
    for (const auto& d : displays) {
        std::cout << "  [" << d.id << "] " << d.device_name << " "
                  << d.width << "x" << d.height << "@" << d.refresh_hz << "Hz"
                  << " pos=(" << d.x << "," << d.y << ")"
                  << " dpi=" << d.dpi_scale
                  << (d.is_primary ? " [PRIMARY]" : "")
                  << (d.hdr_capable ? " [HDR10]" : "") << "\n";
    }

    if (!capturer.SwitchDisplay(0)) {
        std::cerr << "[RemoteHost] Failed to initialize DXGI Desktop Duplication.\n";
        ::CoUninitialize();
        return 1;
    }

    remotedeck::win::Win32InputInjector injector;
    uint32_t src_width = 1920;
    uint32_t src_height = 1080;
    // Default to native 4K (up to 3840x2160) so pinch-to-zoom on mobile/tablet preserves razor-sharp ClearType text
    uint32_t pref_max_w = 3840;
    uint32_t pref_max_h = 2160;
    int32_t active_vx = 0;
    int32_t active_vy = 0;
    uint32_t active_vw = 1920;
    uint32_t active_vh = 1080;
    auto sync_injector_rect = [&] {
        if (const auto* active = capturer.ActiveDisplay()) {
            active_vx = active->x;
            active_vy = active->y;
            active_vw = active->width;
            active_vh = active->height;
            injector.SetActiveDisplayRect(active->x, active->y, active->width, active->height);
            src_width = active->width;
            src_height = active->height;
            cfg.width = std::max(64u, std::min(active->width, pref_max_w) & ~1u);
            cfg.height = std::max(64u, std::min(active->height, pref_max_h) & ~1u);
        }
    };
    sync_injector_rect();

    remotedeck::win::D3D11ColorConverter csc;
    remotedeck::win::MfHardwareEncoder encoder;
    auto rebuild_pipeline = [&]() -> bool {
        auto* dev = static_cast<ID3D11Device*>(capturer.NativeDevice());
        auto* ctx = static_cast<ID3D11DeviceContext*>(capturer.NativeContext());
        if (!csc.Initialize(dev, ctx, src_width, src_height, cfg.width, cfg.height)) {
            std::cerr << "[RemoteHost] Failed to init D3D11ColorConverter.\n";
            return false;
        }
        if (!encoder.Initialize(dev, cfg)) {
            std::cerr << "[RemoteHost] Failed to init MfHardwareEncoder.\n";
            return false;
        }
        return true;
    };

    if (!rebuild_pipeline()) {
        ::CoUninitialize();
        return 1;
    }

    remotedeck::LanUdpTransport transport;
    if (!access_code.empty()) {
        transport.SetAccessKey(access_code);
    }
    remotedeck::win::PrivacyScreenOverlay privacy_screen;
    remotedeck::win::WasapiLoopbackCapturer audio_capturer;
    remotedeck::win::WindowManager window_mgr;
    remotedeck::win::HostAudioMuteGuard host_mute;
    std::mutex pipeline_mu;
    std::atomic<int32_t> pending_display_switch{-1};
    std::atomic<bool> pending_display_list_req{false};
    std::atomic<bool> pending_window_list_req{false};
    std::atomic<bool> pending_window_switch{false};
    std::atomic<uint64_t> pending_target_hwnd{0};
    std::atomic<bool> pending_reconfig{false};
    std::atomic<bool> pending_force_emit{false};
    std::atomic<int> pending_host_mute{-1};
    std::atomic<uint16_t> injected_cur_x{32768};
    std::atomic<uint16_t> injected_cur_y{32768};
    std::atomic<bool> pending_clip_get{false};
    std::mutex clip_mu;
    std::string clip_rx_accum;
    std::string pending_clip_set;
    remotedeck::StreamConfig next_cfg = cfg;

    transport.SetControlPacketCallback([&](std::span<const uint8_t> payload) {
        if (payload.empty()) return;
        const auto op = static_cast<remotedeck::protocol::ControlOpcode>(payload[0]);
        switch (op) {
            case remotedeck::protocol::ControlOpcode::Ping: {
                if (payload.size() < sizeof(remotedeck::protocol::WirePingPongPacket)) return;
                remotedeck::protocol::WirePingPongPacket pong{};
                std::memcpy(&pong, payload.data(), sizeof(pong));
                pong.opcode = static_cast<uint8_t>(remotedeck::protocol::ControlOpcode::Pong);
                transport.SendControlPayload(std::span<const uint8_t>(
                    reinterpret_cast<const uint8_t*>(&pong), sizeof(pong)));
                break;
            }
            case remotedeck::protocol::ControlOpcode::DisplayListReq:
                // BUG FIX #2: Defer DxgiCapturer access to main capture thread (eliminates std::vector data race)
                pending_display_list_req.store(true, std::memory_order_release);
                break;
            case remotedeck::protocol::ControlOpcode::InputEvent: {
                if (payload.size() < sizeof(remotedeck::protocol::WireInputPacket)) return;
                remotedeck::protocol::WireInputPacket pkt{};
                std::memcpy(&pkt, payload.data(), sizeof(pkt));
                remotedeck::InputEvent ev{};
                ev.type = static_cast<remotedeck::InputEvent::Type>(pkt.kind);
                ev.pressed = (pkt.pressed != 0);
                ev.x = pkt.x;
                ev.y = pkt.y;
                ev.code = pkt.code;
                ev.timestamp_us = pkt.client_ts_us;
                if (ev.type == remotedeck::InputEvent::Type::MouseAbs) {
                    injected_cur_x.store(static_cast<uint16_t>(std::clamp<int32_t>(ev.x, 0, 65535)), std::memory_order_release);
                    injected_cur_y.store(static_cast<uint16_t>(std::clamp<int32_t>(ev.y, 0, 65535)), std::memory_order_release);
                }
                injector.Inject(ev);
                break;
            }
            case remotedeck::protocol::ControlOpcode::SwitchDisplay: {
                if (payload.size() < sizeof(remotedeck::protocol::WireSwitchDisplayPacket)) return;
                remotedeck::protocol::WireSwitchDisplayPacket pkt{};
                std::memcpy(&pkt, payload.data(), sizeof(pkt));
                pending_display_switch.store(static_cast<int32_t>(pkt.display_id));
                break;
            }
            case remotedeck::protocol::ControlOpcode::ReconfigureStream: {
                if (payload.size() < sizeof(remotedeck::protocol::WireReconfigurePacket)) return;
                remotedeck::protocol::WireReconfigurePacket pkt{};
                std::memcpy(&pkt, payload.data(), sizeof(pkt));
                std::lock_guard lk(pipeline_mu);
                next_cfg.codec = static_cast<remotedeck::VideoCodec>(pkt.codec);
                next_cfg.width = pkt.width >= 640 ? pkt.width : 1920;
                next_cfg.height = pkt.height >= 360 ? pkt.height : 1080;
                next_cfg.fps = pkt.fps > 0 ? pkt.fps : 60;
                next_cfg.target_bitrate_kbps = pkt.target_bitrate_kbps;
                next_cfg.yuv444 = (pkt.yuv444 != 0);
                next_cfg.hdr10 = (pkt.hdr10 != 0);
                pending_reconfig.store(true);
                break;
            }
            case remotedeck::protocol::ControlOpcode::ForceKeyFrame:
                encoder.ForceKeyFrame();
                pending_force_emit.store(true, std::memory_order_release);
                break;
            case remotedeck::protocol::ControlOpcode::WindowListReq:
                pending_window_list_req.store(true, std::memory_order_release);
                break;
            case remotedeck::protocol::ControlOpcode::SwitchWindow: {
                if (payload.size() < sizeof(remotedeck::protocol::WireSwitchWindowPacket)) return;
                remotedeck::protocol::WireSwitchWindowPacket pkt{};
                std::memcpy(&pkt, payload.data(), sizeof(pkt));
                pending_target_hwnd.store(pkt.hwnd, std::memory_order_release);
                pending_window_switch.store(true, std::memory_order_release);
                break;
            }
            case remotedeck::protocol::ControlOpcode::SetHostMute: {
                if (payload.size() < sizeof(remotedeck::protocol::WireHostMutePacket)) return;
                remotedeck::protocol::WireHostMutePacket pkt{};
                std::memcpy(&pkt, payload.data(), sizeof(pkt));
                pending_host_mute.store(pkt.muted ? 1 : 0, std::memory_order_release);
                break;
            }
            case remotedeck::protocol::ControlOpcode::ClipboardGetReq:
                pending_clip_get.store(true, std::memory_order_release);
                break;
            case remotedeck::protocol::ControlOpcode::ClipboardSet: {
                if (payload.size() < sizeof(remotedeck::protocol::WireClipboardHeader)) return;
                remotedeck::protocol::WireClipboardHeader hdr{};
                std::memcpy(&hdr, payload.data(), sizeof(hdr));
                const size_t avail = payload.size() - sizeof(hdr);
                const size_t n = std::min<size_t>(hdr.text_len, avail);
                const uint8_t idx = hdr.chunk_meta & 0x7Fu;
                const bool is_final = (hdr.chunk_meta & 0x80u) != 0;
                std::lock_guard lk(clip_mu);
                if (idx == 0) {
                    clip_rx_accum.clear();
                }
                if (n > 0 && clip_rx_accum.size() + n <= 65536) {
                    clip_rx_accum.append(reinterpret_cast<const char*>(payload.data() + sizeof(hdr)), n);
                }
                if (is_final && !clip_rx_accum.empty()) {
                    pending_clip_set = std::move(clip_rx_accum);
                    clip_rx_accum.clear();
                }
                break;
            }
            case remotedeck::protocol::ControlOpcode::TriggerCtrlAltDel:
                injector.TriggerCtrlAltDel();
                break;
            case remotedeck::protocol::ControlOpcode::SetPrivacyScreen: {
                if (payload.size() < sizeof(remotedeck::protocol::WirePrivacyPacket)) return;
                remotedeck::protocol::WirePrivacyPacket pkt{};
                std::memcpy(&pkt, payload.data(), sizeof(pkt));
                if (pkt.enabled) {
                    privacy_screen.Enable(pkt.block_local_input != 0);
                } else {
                    privacy_screen.Disable();
                }
                break;
            }
            case remotedeck::protocol::ControlOpcode::PowerAction: {
                if (payload.size() < sizeof(remotedeck::protocol::WirePowerPacket)) return;
                remotedeck::protocol::WirePowerPacket pkt{};
                std::memcpy(&pkt, payload.data(), sizeof(pkt));
                if (pkt.action == 0) remotedeck::win::PowerAndWolController::LockWorkstation();
                else if (pkt.action == 1) remotedeck::win::PowerAndWolController::RebootSystem(pkt.delay_seconds);
                else if (pkt.action == 2) remotedeck::win::PowerAndWolController::ShutdownSystem(pkt.delay_seconds);
                break;
            }
            default:
                break;
        }
    });

    if (!transport.StartHost(lan_port, bind_ip)) {
        std::cerr << "[RemoteHost] Failed to bind UDP " << bind_ip << ":" << lan_port << "\n";
        ::CoUninitialize();
        return 1;
    }

    remotedeck::win::LanDiscoveryBeacon beacon;
    if (enable_beacon && bind_ip == "0.0.0.0") {
        beacon.Start(lan_port, static_cast<uint8_t>(displays.size()), true, true);
    }

    // Stream low-latency 24kHz Stereo 16-bit PCM system audio (auto-muted on silence -> 0 kbps idle)
    std::vector<uint8_t> audio_pkt_buf;
    audio_pkt_buf.reserve(4 + 240 * 4);
    double audio_src_pos = 0.0;
    int silent_tail_packets = 0;
    audio_capturer.Start([&](std::span<const int16_t> pcm, uint32_t sr, uint16_t ch, uint64_t ts) {
        if (!transport.HasPeer() || sr == 0 || ch == 0 || pcm.empty()) return;
        const size_t in_frames = pcm.size() / ch;
        if (in_frames == 0) return;

        constexpr uint32_t kOutRate = 24000;
        constexpr size_t kPacketFrames = 240; // 10ms @ 24kHz stereo = 960 bytes (< 1300 MTU)
        const double step = static_cast<double>(sr) / static_cast<double>(kOutRate);

        if (audio_pkt_buf.size() < 4) {
            audio_pkt_buf.resize(4);
            const uint16_t rate_le = static_cast<uint16_t>(kOutRate);
            std::memcpy(audio_pkt_buf.data(), &rate_le, 2);
            audio_pkt_buf[2] = 2; // stereo
            audio_pkt_buf[3] = 0;
        }

        while (audio_src_pos < static_cast<double>(in_frames)) {
            const size_t idx = std::min(in_frames - 1, static_cast<size_t>(audio_src_pos));
            const int16_t l = pcm[idx * ch];
            const int16_t r = (ch >= 2) ? pcm[idx * ch + 1] : l;
            const size_t off = audio_pkt_buf.size();
            audio_pkt_buf.resize(off + 4);
            std::memcpy(audio_pkt_buf.data() + off, &l, 2);
            std::memcpy(audio_pkt_buf.data() + off + 2, &r, 2);
            audio_src_pos += step;

            if (audio_pkt_buf.size() >= 4 + kPacketFrames * 4) {
                int16_t peak = 0;
                const auto* samples = reinterpret_cast<const int16_t*>(audio_pkt_buf.data() + 4);
                for (size_t s = 0; s < kPacketFrames * 2; ++s) {
                    const int v = samples[s] < 0 ? -static_cast<int>(samples[s]) : static_cast<int>(samples[s]);
                    if (v > peak) peak = static_cast<int16_t>(std::min(v, 32767));
                }
                if (peak >= 4) {
                    silent_tail_packets = 3;
                    transport.SendAudioFrame(audio_pkt_buf, ts);
                } else if (silent_tail_packets > 0) {
                    --silent_tail_packets;
                    transport.SendAudioFrame(audio_pkt_buf, ts);
                }
                audio_pkt_buf.resize(4);
            }
        }
        audio_src_pos -= static_cast<double>(in_frames);
        if (audio_src_pos < 0.0) audio_src_pos = 0.0;
    });

    std::cout << "[RemoteHost] Listening on UDP " << bind_ip << ":" << lan_port
              << " (" << cfg.width << "x" << cfg.height << "@" << cfg.fps
              << "fps, " << cfg.target_bitrate_kbps << " kbps). Press Ctrl+C to stop.\n";

    // Boost capture/encode loop priority via Windows MMCSS (avrt.dll)
    remotedeck::win::MmcssGuard mmcss(L"Pro Audio");
    remotedeck::DelayDiagnostics diag;
    uint64_t last_dev_gen = capturer.DeviceGeneration();
    const HCURSOR hcur_ibeam = ::LoadCursorW(nullptr, MAKEINTRESOURCEW(32513)); // IDC_IBEAM
    const HCURSOR hcur_hand = ::LoadCursorW(nullptr, MAKEINTRESOURCEW(32649));  // IDC_HAND
    uint16_t last_cur_x = 0xFFFF, last_cur_y = 0xFFFF;
    uint8_t last_cur_vis = 0xFF, last_cur_shape = 0xFF;
    auto last_cur_hb = std::chrono::steady_clock::now();
    bool last_priv_state = false;

    while (g_running.load()) {
        // Hot-switch physical monitor without disconnecting network session
        const int32_t req_disp = pending_display_switch.exchange(-1);
        if (req_disp >= 0) {
            if (capturer.SwitchDisplay(static_cast<uint32_t>(req_disp))) {
                sync_injector_rect();
                rebuild_pipeline();
                encoder.ForceKeyFrame();
                std::cout << "[RemoteHost] Switched active display to #" << req_disp << "\n";
            }
        }

        // Dynamic resolution/bitrate/fps reconfiguration (supports 1080p / 2K / 4K native)
        if (pending_reconfig.exchange(false)) {
            std::lock_guard lk(pipeline_mu);
            pref_max_w = next_cfg.width;
            pref_max_h = next_cfg.height;
            const uint32_t new_w = std::max(64u, std::min(src_width, pref_max_w) & ~1u);
            const uint32_t new_h = std::max(64u, std::min(src_height, pref_max_h) & ~1u);
            const bool need_rebuild = (next_cfg.codec != cfg.codec) || (new_w != cfg.width) || (new_h != cfg.height);
            cfg.width = new_w;
            cfg.height = new_h;
            cfg.fps = next_cfg.fps;
            cfg.target_bitrate_kbps = next_cfg.target_bitrate_kbps;
            cfg.codec = next_cfg.codec;
            if (need_rebuild) {
                rebuild_pipeline();
                encoder.ForceKeyFrame();
                pending_force_emit.store(true, std::memory_order_release);
            } else {
                encoder.ReconfigureBitrate(cfg.target_bitrate_kbps, cfg.fps);
            }
        }

        if (!transport.HasPeer()) {
            // SAFETY FIX #8: Guarantee physical monitor, speaker mute & window crop reset on disconnect/timeout
            if (privacy_screen.IsEnabled()) {
                privacy_screen.Disable();
            }
            host_mute.RestoreIfApplied();
            if (window_mgr.TargetWindow() != 0) {
                window_mgr.SetTargetWindow(0);
                sync_injector_rect();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }

        // Handle host speaker auto-mute toggle on main COM-initialized thread
        const int req_mute = pending_host_mute.exchange(-1, std::memory_order_acq_rel);
        if (req_mute >= 0) {
            host_mute.SetSessionMuted(req_mute != 0);
        }

        // Handle Single-App Window mode switch
        if (pending_window_switch.exchange(false, std::memory_order_acq_rel)) {
            const uint64_t hwnd_val = pending_target_hwnd.load(std::memory_order_acquire);
            window_mgr.SetTargetWindow(hwnd_val);
            if (hwnd_val == 0) {
                sync_injector_rect();
            }
            encoder.ForceKeyFrame();
            pending_force_emit.store(true, std::memory_order_release);
        }

        // Reply with live top-level desktop window list
        if (pending_window_list_req.exchange(false, std::memory_order_acq_rel)) {
            const auto wins = remotedeck::win::WindowManager::EnumerateVisibleWindows(14);
            std::vector<uint8_t> resp(sizeof(remotedeck::protocol::WireWindowListHeader) +
                                      wins.size() * sizeof(remotedeck::protocol::WireWindowEntry));
            remotedeck::protocol::WireWindowListHeader hdr{};
            hdr.opcode = static_cast<uint8_t>(remotedeck::protocol::ControlOpcode::WindowListResp);
            hdr.count = static_cast<uint8_t>(wins.size());
            hdr.active_hwnd = window_mgr.TargetWindow();
            std::memcpy(resp.data(), &hdr, sizeof(hdr));
            for (size_t i = 0; i < wins.size(); ++i) {
                remotedeck::protocol::WireWindowEntry e{};
                e.hwnd = wins[i].hwnd;
                e.x = wins[i].x;
                e.y = wins[i].y;
                e.width = static_cast<uint16_t>(std::min<uint32_t>(wins[i].width, 65535u));
                e.height = static_cast<uint16_t>(std::min<uint32_t>(wins[i].height, 65535u));
                std::strncpy(e.title, wins[i].title.c_str(), sizeof(e.title) - 1);
                std::memcpy(resp.data() + sizeof(hdr) + i * sizeof(e), &e, sizeof(e));
            }
            transport.SendControlPayload(resp);
        }

        // Handle bidirectional clipboard write/read
        {
            std::string to_write;
            {
                std::lock_guard lk(clip_mu);
                if (!pending_clip_set.empty()) {
                    to_write.swap(pending_clip_set);
                }
            }
            if (!to_write.empty()) {
                remotedeck::win::ClipboardSync::WriteUtf8Text(to_write);
            }
        }
        if (pending_clip_get.exchange(false, std::memory_order_acq_rel)) {
            const std::string text = remotedeck::win::ClipboardSync::ReadUtf8Text(65536);
            constexpr size_t kChunkMax = 1000;
            if (text.empty()) {
                remotedeck::protocol::WireClipboardHeader hdr{};
                hdr.opcode = static_cast<uint8_t>(remotedeck::protocol::ControlOpcode::ClipboardData);
                hdr.chunk_meta = 0x80u;
                hdr.text_len = 0;
                transport.SendControlPayload(std::span<const uint8_t>(
                    reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr)));
            } else {
                const size_t total_chunks = std::min<size_t>(64, (text.size() + kChunkMax - 1) / kChunkMax);
                for (size_t ci = 0; ci < total_chunks; ++ci) {
                    const size_t off = ci * kChunkMax;
                    size_t len = std::min(kChunkMax, text.size() - off);
                    // On final capped chunk, never split a multi-byte UTF-8 rune
                    if (ci + 1 == total_chunks && off + len < text.size()) {
                        while (len > 0 && (static_cast<uint8_t>(text[off + len]) & 0xC0u) == 0x80u) {
                            --len;
                        }
                    }
                    std::vector<uint8_t> resp(sizeof(remotedeck::protocol::WireClipboardHeader) + len);
                    remotedeck::protocol::WireClipboardHeader hdr{};
                    hdr.opcode = static_cast<uint8_t>(remotedeck::protocol::ControlOpcode::ClipboardData);
                    hdr.chunk_meta = static_cast<uint8_t>(ci & 0x7Fu) | ((ci + 1 == total_chunks) ? 0x80u : 0u);
                    hdr.text_len = static_cast<uint16_t>(len);
                    std::memcpy(resp.data(), &hdr, sizeof(hdr));
                    std::memcpy(resp.data() + sizeof(hdr), text.data() + off, len);
                    transport.SendControlPayload(resp);
                }
            }
        }

        // Thread-safe display list reply from main capture thread
        if (pending_display_list_req.exchange(false, std::memory_order_acq_rel)) {
            const auto cur_displays = capturer.EnumerateDisplays();
            const auto* act = capturer.ActiveDisplay();
            std::vector<uint8_t> resp(sizeof(remotedeck::protocol::WireDisplayListHeader) +
                                      cur_displays.size() * sizeof(remotedeck::protocol::WireDisplayEntry));
            remotedeck::protocol::WireDisplayListHeader hdr{};
            hdr.opcode = static_cast<uint8_t>(remotedeck::protocol::ControlOpcode::DisplayListResp);
            hdr.count = static_cast<uint8_t>(std::min<size_t>(cur_displays.size(), 16));
            hdr.active_display_id = act ? static_cast<uint16_t>(act->id) : 1;
            std::memcpy(resp.data(), &hdr, sizeof(hdr));
            for (size_t i = 0; i < hdr.count; ++i) {
                remotedeck::protocol::WireDisplayEntry e{};
                e.id = cur_displays[i].id;
                e.x = cur_displays[i].x;
                e.y = cur_displays[i].y;
                e.width = static_cast<uint16_t>(cur_displays[i].width);
                e.height = static_cast<uint16_t>(cur_displays[i].height);
                e.refresh_hz = static_cast<uint16_t>(cur_displays[i].refresh_hz);
                e.is_primary = cur_displays[i].is_primary ? 1 : 0;
                e.hdr_capable = cur_displays[i].hdr_capable ? 1 : 0;
                std::memcpy(resp.data() + sizeof(hdr) + i * sizeof(e), &e, sizeof(e));
            }
            transport.SendControlPayload(resp);
        }

        // Sync privacy screen state if local physical Esc aborted the overlay
        const bool cur_priv = privacy_screen.IsEnabled();
        if (cur_priv != last_priv_state) {
            last_priv_state = cur_priv;
            remotedeck::protocol::WirePrivacyStatePacket pstate{};
            pstate.enabled = cur_priv ? 1 : 0;
            transport.SendControlPayload(std::span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(&pstate), sizeof(pstate)));
        }

        const uint32_t frame_budget_ms = std::max(1u, 1000u / std::max(1u, cfg.fps));
        const auto t0 = std::chrono::steady_clock::now();

        remotedeck::GpuFrame gpu_frame{};
        remotedeck::CursorUpdate cursor{};
        const bool got_frame = capturer.AcquireFrame(gpu_frame, cursor, frame_budget_ms);

        // CRITICAL FIX: Rebuild CSC & NVENC if DXGI_ERROR_ACCESS_LOST (UAC / lock / resolution switch) recreated ID3D11Device
        if (capturer.DeviceGeneration() != last_dev_gen) {
            last_dev_gen = capturer.DeviceGeneration();
            sync_injector_rect();
            rebuild_pipeline();
            encoder.ForceKeyFrame();
            pending_force_emit.store(true, std::memory_order_release);
            std::cout << "[RemoteHost] Rebuilt D3D11/NVENC pipeline on new DXGI device generation #" << last_dev_gen << "\n";
        }

        // Broadcast real-time cursor position & shape even when desktop texture is completely static
        // (Always keep vis=1 even when Windows "Hide pointer while typing" clears CURSOR_SHOWING!)
        {
            uint8_t vis = 1;
            uint8_t shape = 0;
            uint16_t nx = injected_cur_x.load(std::memory_order_acquire);
            uint16_t ny = injected_cur_y.load(std::memory_order_acquire);
            POINT pt{};
            if (::GetCursorPos(&pt)) {
                const double rx = (static_cast<double>(pt.x - active_vx) * 65535.0) /
                                  static_cast<double>(std::max(1u, active_vw - 1));
                const double ry = (static_cast<double>(pt.y - active_vy) * 65535.0) /
                                  static_cast<double>(std::max(1u, active_vh - 1));
                nx = static_cast<uint16_t>(std::clamp(rx, 0.0, 65535.0));
                ny = static_cast<uint16_t>(std::clamp(ry, 0.0, 65535.0));
                injected_cur_x.store(nx, std::memory_order_release);
                injected_cur_y.store(ny, std::memory_order_release);
            }
            CURSORINFO ci{};
            ci.cbSize = sizeof(ci);
            if (::GetCursorInfo(&ci)) {
                if (ci.hCursor == hcur_ibeam) shape = 1;
                else if (ci.hCursor == hcur_hand) shape = 2;
            }
            const auto now_hb = std::chrono::steady_clock::now();
            const bool hb_due = std::chrono::duration_cast<std::chrono::milliseconds>(now_hb - last_cur_hb).count() >= 800;
            if (vis != last_cur_vis || shape != last_cur_shape || nx != last_cur_x || ny != last_cur_y || hb_due) {
                last_cur_vis = vis;
                last_cur_shape = shape;
                last_cur_x = nx;
                last_cur_y = ny;
                last_cur_hb = now_hb;
                remotedeck::protocol::WireCursorStatePacket cpkt{};
                cpkt.visible = vis;
                cpkt.shape = shape;
                cpkt.norm_x = nx;
                cpkt.norm_y = ny;
                transport.SendControlPayload(std::span<const uint8_t>(
                    reinterpret_cast<const uint8_t*>(&cpkt), sizeof(cpkt)));
            }
        }

        if (!got_frame) {
            // Instant first-frame delivery on static desktop when a new controller requests IDR
            if (pending_force_emit.exchange(false, std::memory_order_acq_rel)) {
                if (ID3D11Texture2D* cached_nv12 = csc.CurrentOutput()) {
                    remotedeck::GpuFrame enc_in{};
                    enc_in.native_texture = cached_nv12;
                    enc_in.width = cfg.width;
                    enc_in.height = cfg.height;
                    enc_in.timestamp_us = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count());
                    encoder.Encode(enc_in, [&](std::span<const uint8_t> nalu, bool is_idr, uint64_t ts_us) {
                        uint8_t flags = 0;
                        if (is_idr) flags |= static_cast<uint8_t>(remotedeck::protocol::PacketFlags::KeyFrame);
                        if (cfg.codec == remotedeck::VideoCodec::H265) flags |= static_cast<uint8_t>(remotedeck::protocol::PacketFlags::CodecHevc);
                        if (cfg.codec == remotedeck::VideoCodec::AV1) flags |= static_cast<uint8_t>(remotedeck::protocol::PacketFlags::CodecAv1);
                        transport.SendVideoFrame(nalu, flags, ts_us);
                    });
                }
            }
            continue;
        }

        const auto t1 = std::chrono::steady_clock::now();
        diag.RecordCaptureMs(std::chrono::duration<float, std::milli>(t1 - t0).count());

        const bool force_emit = pending_force_emit.exchange(false, std::memory_order_acq_rel);

        // Zero-encode idle desktop optimization unless a fresh IDR frame was requested
        if ((gpu_frame.has_dirty_rects || force_emit) && gpu_frame.native_texture) {
            auto* src_tex = static_cast<ID3D11Texture2D*>(gpu_frame.native_texture);
            RECT crop_rel{};
            const RECT* crop_ptr = nullptr;
            if (window_mgr.TargetWindow() != 0) {
                if (const auto* act = capturer.ActiveDisplay()) {
                    int32_t ax = 0, ay = 0;
                    uint32_t aw = 0, ah = 0;
                    if (window_mgr.QueryActiveCrop(act->x, act->y, act->width, act->height,
                                                   crop_rel, ax, ay, aw, ah)) {
                        crop_ptr = &crop_rel;
                        // Match D3D11ColorConverter aspect-ratio-preserving dest rect so mouse clicks land pixel-exact
                        const double sw = static_cast<double>(aw);
                        const double sh = static_cast<double>(ah);
                        const double dw = static_cast<double>(cfg.width);
                        const double dh = static_cast<double>(cfg.height);
                        const double sc = std::min(dw / sw, dh / sh);
                        const double ox = (dw - sw * sc) * 0.5;
                        const double oy = (dh - sh * sc) * 0.5;
                        const int32_t vx = ax - static_cast<int32_t>(ox / sc);
                        const int32_t vy = ay - static_cast<int32_t>(oy / sc);
                        const uint32_t vw = static_cast<uint32_t>(std::max(1.0, dw / sc));
                        const uint32_t vh = static_cast<uint32_t>(std::max(1.0, dh / sc));
                        active_vx = vx;
                        active_vy = vy;
                        active_vw = vw;
                        active_vh = vh;
                        injector.SetActiveDisplayRect(vx, vy, vw, vh);
                    } else {
                        sync_injector_rect();
                    }
                }
            }
            ID3D11Texture2D* nv12_tex = csc.Convert(src_tex, crop_ptr);
            const auto t2 = std::chrono::steady_clock::now();
            diag.RecordCscMs(std::chrono::duration<float, std::milli>(t2 - t1).count());

            if (nv12_tex) {
                remotedeck::GpuFrame enc_in = gpu_frame;
                enc_in.native_texture = nv12_tex;
                encoder.Encode(enc_in, [&](std::span<const uint8_t> nalu, bool is_idr, uint64_t ts_us) {
                    uint8_t flags = 0;
                    if (is_idr) flags |= static_cast<uint8_t>(remotedeck::protocol::PacketFlags::KeyFrame);
                    if (cfg.codec == remotedeck::VideoCodec::H265) flags |= static_cast<uint8_t>(remotedeck::protocol::PacketFlags::CodecHevc);
                    if (cfg.codec == remotedeck::VideoCodec::AV1) flags |= static_cast<uint8_t>(remotedeck::protocol::PacketFlags::CodecAv1);
                    if (gpu_frame.is_hdr) flags |= static_cast<uint8_t>(remotedeck::protocol::PacketFlags::Hdr10);
                    transport.SendVideoFrame(nalu, flags, ts_us);
                });
                const auto t3 = std::chrono::steady_clock::now();
                diag.RecordEncodeMs(std::chrono::duration<float, std::milli>(t3 - t2).count());
            }
        }

        capturer.ReleaseFrame();
    }

    audio_capturer.Stop();
    host_mute.RestoreIfApplied();
    privacy_screen.Disable();
    beacon.Stop();
    transport.Stop();
    encoder.Shutdown();
    csc.Reset();
    ::CoUninitialize();
    std::cout << "[RemoteHost] Stopped cleanly.\n";
    return 0;
}
