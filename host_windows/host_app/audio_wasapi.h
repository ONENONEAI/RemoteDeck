#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <span>
#include <thread>

namespace remotedeck::win {

// Event-driven Windows WASAPI Loopback audio capturer (10ms low-latency cadence).
// Outputs interleaved 48kHz stereo PCM16 frames ready for Opus encoding.
class WasapiLoopbackCapturer {
public:
    using AudioFrameCallback = std::function<void(
        std::span<const int16_t> pcm_interleaved, uint32_t sample_rate, uint16_t channels, uint64_t ts_us)>;

    WasapiLoopbackCapturer() = default;
    ~WasapiLoopbackCapturer();

    bool Start(AudioFrameCallback cb);
    void Stop();
    bool IsRunning() const { return running_.load(std::memory_order_acquire); }

private:
    void CaptureLoop(AudioFrameCallback cb);

    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace remotedeck::win
