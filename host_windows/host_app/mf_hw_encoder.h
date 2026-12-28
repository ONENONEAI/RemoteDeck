#pragma once

#include "remotedeck/core/interfaces.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <codecapi.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace remotedeck::win {

// Zero-copy D3D11 Hardware Video Encoder via Windows Media Foundation Hardware MFT.
// Automatically dispatches to NVIDIA NVENC, Intel QSV, or AMD AMF directly from VRAM NV12 textures,
// configured for Ultra-Low-Latency (0 B-frames, low-latency CBR, dynamic bitrate & IDR forcing).
class MfHardwareEncoder final : public IVideoEncoder {
public:
    MfHardwareEncoder() = default;
    ~MfHardwareEncoder() override;

    bool Initialize(void* native_d3d11_device, const StreamConfig& cfg) override;
    bool ReconfigureBitrate(uint32_t target_kbps, uint32_t fps) override;
    void ForceKeyFrame() override;
    bool Encode(
        const GpuFrame& frame,
        const std::function<void(std::span<const uint8_t> nalu, bool is_keyframe, uint64_t ts_us)>& on_encoded) override;

    void Shutdown();

private:
    bool ConfigureTypesAndCodecApi();

    StreamConfig cfg_{};
    bool mf_started_ = false;
    bool initialized_ = false;
    bool is_async_ = false;
    bool pending_need_input_ = false;
    std::atomic<bool> force_idr_{true};
    uint64_t frame_index_ = 0;

    Microsoft::WRL::ComPtr<ID3D11Device> d3d11_device_;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgi_mgr_;
    Microsoft::WRL::ComPtr<IMFTransform> encoder_;
    Microsoft::WRL::ComPtr<IMFMediaEventGenerator> event_gen_;
    Microsoft::WRL::ComPtr<ICodecAPI> codec_api_;
    DWORD in_stream_id_ = 0;
    DWORD out_stream_id_ = 0;
    UINT reset_token_ = 0;
};

} // namespace remotedeck::win
