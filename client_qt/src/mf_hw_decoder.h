#pragma once

#include "remotedeck/core/interfaces.h"

#include <QByteArray>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

namespace remotedeck::qt {

struct DecodedNv12Frame {
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t timestamp_us = 0;
    QByteArray y_plane;  // width * height (R8)
    QByteArray uv_plane; // width * (height / 2) (interleaved UV, RG8)
};

// Low-latency Windows Media Foundation Hardware Video Decoder (H.264 / H.265 / AV1 -> NV12).
// Works out-of-the-box with Windows SDK (zero external FFmpeg requirement for M1).
class MfHardwareDecoder {
public:
    using FrameCallback = std::function<void(DecodedNv12Frame&& frame)>;

    MfHardwareDecoder();
    ~MfHardwareDecoder();

    MfHardwareDecoder(const MfHardwareDecoder&) = delete;
    MfHardwareDecoder& operator=(const MfHardwareDecoder&) = delete;

    bool Initialize(VideoCodec codec, FrameCallback on_frame);
    bool Decode(std::span<const uint8_t> nalu, bool is_keyframe, uint64_t ts_us);
    void Shutdown();

    VideoCodec ActiveCodec() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace remotedeck::qt
