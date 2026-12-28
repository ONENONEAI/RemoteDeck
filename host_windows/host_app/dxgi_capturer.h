#pragma once

#include "remotedeck/core/interfaces.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

namespace remotedeck::win {

// Zero-copy DXGI Desktop Duplication capturer with:
//  - Multi-GPU / Multi-monitor enumeration & hot SwitchDisplay()
//  - IDXGIOutput6 (HDR) -> IDXGIOutput5 (DuplicateOutput1) -> IDXGIOutput1 fallback chain
//  - Dirty-rect idle frame detection (zero GPU encode cost on static office desktop)
//  - Hardware/software cursor shape & position separation
//  - Automatic recovery from DXGI_ERROR_ACCESS_LOST (UAC, lockscreen, fullscreen game switch)
class DxgiCapturer final : public ICaptureSource {
public:
    DxgiCapturer() = default;
    ~DxgiCapturer() override;

    std::vector<DisplayInfo> EnumerateDisplays() override;
    bool SwitchDisplay(uint32_t display_id) override;
    bool AcquireFrame(GpuFrame& out_frame, CursorUpdate& out_cursor, uint32_t timeout_ms) override;
    void ReleaseFrame() override;

    void* NativeDevice() const override { return device_.Get(); }
    void* NativeContext() const override { return context_.Get(); }
    uint64_t DeviceGeneration() const { return device_gen_; }

    const DisplayInfo* ActiveDisplay() const;

private:
    struct InternalOutput {
        DisplayInfo info;
        UINT adapter_index = 0;
        UINT output_index = 0;
    };

    bool InitDuplication(const InternalOutput& target);
    bool AcquireFrameGdiFallback(GpuFrame& out_frame);
    void ResetDuplication();

    std::vector<InternalOutput> outputs_;
    uint32_t active_display_id_ = 0;
    bool active_hdr_ = false;
    bool frame_acquired_ = false;
    bool using_gdi_fallback_ = false;
    uint64_t device_gen_ = 0;
    uint64_t last_cursor_hash_ = 0;

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> acquired_texture_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> gdi_texture_;
    std::vector<uint8_t> gdi_pixels_;
    std::vector<uint8_t> pointer_shape_buf_;
    std::vector<uint8_t> metadata_buf_;
};

} // namespace remotedeck::win
