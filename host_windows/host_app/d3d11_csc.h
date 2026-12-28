#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>

namespace remotedeck::win {

// GPU-resident zero-copy BGRA -> NV12 converter & scaler using D3D11 VideoProcessor.
// Never copies pixels back to CPU memory.
class D3D11ColorConverter {
public:
    bool Initialize(ID3D11Device* device, ID3D11DeviceContext* context,
                    uint32_t src_w, uint32_t src_h,
                    uint32_t dst_w, uint32_t dst_h);

    // Converts src_bgra into internal VRAM NV12 texture and returns it.
    // When crop_rect is non-null, crops that sub-region on the GPU (zero CPU copy) for Single-App Window Mode.
    ID3D11Texture2D* Convert(ID3D11Texture2D* src_bgra, const RECT* crop_rect = nullptr);
    ID3D11Texture2D* CurrentOutput() const { return nv12_output_.Get(); }

    void Reset();

private:
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_device_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12_output_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> output_view_;
    uint32_t src_w_ = 0, src_h_ = 0;
    uint32_t dst_w_ = 0, dst_h_ = 0;
};

} // namespace remotedeck::win
