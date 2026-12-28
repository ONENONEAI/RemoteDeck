#pragma once

#include "remotedeck/core/interfaces.h"
#include "remotedeck/core/streamer_exports.h"
#include <mutex>

namespace remotedeck {

// Tracks smoothed Glass-to-Glass latency stages and classifies real-time bottlenecks (delay_reason)
class REMOTEDECK_API DelayDiagnostics {
public:
    void RecordCaptureMs(float ms);
    void RecordCscMs(float ms);
    void RecordEncodeMs(float ms);
    void RecordNetworkMetrics(float rtt_ms, float packet_loss_pct, const std::string& route_type);
    void RecordDecodeMs(float ms);
    void RecordRenderMs(float ms);
    void RecordBitrateAndFps(uint32_t fps, uint32_t bitrate_kbps);

    DelayStats Snapshot() const;

private:
    static float Ema(float prev, float sample);
    static std::string ClassifyBottleneck(const DelayStats& s);

    mutable std::mutex mu_;
    DelayStats stats_{};
};

} // namespace remotedeck
