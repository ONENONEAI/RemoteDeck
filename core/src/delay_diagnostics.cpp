#include "remotedeck/core/delay_diagnostics.h"

namespace remotedeck {

float DelayDiagnostics::Ema(float prev, float sample) {
    if (prev <= 0.001f) {
        return sample;
    }
    return prev * 0.8f + sample * 0.2f;
}

std::string DelayDiagnostics::ClassifyBottleneck(const DelayStats& s) {
    if (s.packet_loss_pct >= 3.0f) {
        return "network_packet_loss";
    }
    if (s.network_rtt_ms >= 60.0f) {
        return "network_high_rtt";
    }
    if ((s.capture_ms + s.csc_ms + s.encode_ms) >= 14.0f) {
        return "host_gpu_busy";
    }
    if ((s.decode_ms + s.render_ms) >= 12.0f) {
        return "client_decode_slow";
    }
    return "none";
}

void DelayDiagnostics::RecordCaptureMs(float ms) {
    std::lock_guard lk(mu_);
    stats_.capture_ms = Ema(stats_.capture_ms, ms);
}

void DelayDiagnostics::RecordCscMs(float ms) {
    std::lock_guard lk(mu_);
    stats_.csc_ms = Ema(stats_.csc_ms, ms);
}

void DelayDiagnostics::RecordEncodeMs(float ms) {
    std::lock_guard lk(mu_);
    stats_.encode_ms = Ema(stats_.encode_ms, ms);
}

void DelayDiagnostics::RecordNetworkMetrics(float rtt_ms, float packet_loss_pct, const std::string& route_type) {
    std::lock_guard lk(mu_);
    stats_.network_rtt_ms = Ema(stats_.network_rtt_ms, rtt_ms);
    stats_.packet_loss_pct = Ema(stats_.packet_loss_pct, packet_loss_pct);
    if (!route_type.empty()) {
        stats_.route_type = route_type;
    }
}

void DelayDiagnostics::RecordDecodeMs(float ms) {
    std::lock_guard lk(mu_);
    stats_.decode_ms = Ema(stats_.decode_ms, ms);
}

void DelayDiagnostics::RecordRenderMs(float ms) {
    std::lock_guard lk(mu_);
    stats_.render_ms = Ema(stats_.render_ms, ms);
}

void DelayDiagnostics::RecordBitrateAndFps(uint32_t fps, uint32_t bitrate_kbps) {
    std::lock_guard lk(mu_);
    stats_.current_fps = fps;
    stats_.current_bitrate_kbps = bitrate_kbps;
}

DelayStats DelayDiagnostics::Snapshot() const {
    std::lock_guard lk(mu_);
    DelayStats copy = stats_;
    copy.bottleneck_hint = ClassifyBottleneck(copy);
    return copy;
}

} // namespace remotedeck
