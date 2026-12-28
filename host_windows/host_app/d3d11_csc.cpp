#include "d3d11_csc.h"

using Microsoft::WRL::ComPtr;

namespace remotedeck::win {

bool D3D11ColorConverter::Initialize(ID3D11Device* device, ID3D11DeviceContext* context,
                                     uint32_t src_w, uint32_t src_h,
                                     uint32_t dst_w, uint32_t dst_h) {
    Reset();
    if (!device || !context || src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) {
        return false;
    }

    device_ = device;
    src_w_ = src_w;
    src_h_ = src_h;
    dst_w_ = dst_w;
    dst_h_ = dst_h;

    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&video_device_)))) return false;
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&video_context_)))) return false;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputWidth = src_w;
    content.InputHeight = src_h;
    content.OutputWidth = dst_w;
    content.OutputHeight = dst_h;
    content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;

    if (FAILED(video_device_->CreateVideoProcessorEnumerator(&content, &enumerator_))) return false;
    if (FAILED(video_device_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_))) return false;

    // Configure BT.709 color space for crisp desktop text and accurate sRGB->YUV mapping
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in_cs{};
    in_cs.Usage = 0;
    in_cs.RGB_Range = 0; // Full range RGB [0..255]
    in_cs.YCbCr_Matrix = 1; // BT.709
    video_context_->VideoProcessorSetStreamColorSpace(processor_.Get(), 0, &in_cs);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE out_cs{};
    out_cs.Usage = 0;
    out_cs.YCbCr_Matrix = 1; // BT.709
    out_cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    video_context_->VideoProcessorSetOutputColorSpace(processor_.Get(), &out_cs);

    D3D11_TEXTURE2D_DESC nv12_desc{};
    nv12_desc.Width = dst_w;
    nv12_desc.Height = dst_h;
    nv12_desc.MipLevels = 1;
    nv12_desc.ArraySize = 1;
    nv12_desc.Format = DXGI_FORMAT_NV12;
    nv12_desc.SampleDesc.Count = 1;
    nv12_desc.Usage = D3D11_USAGE_DEFAULT;
    nv12_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    if (FAILED(device_->CreateTexture2D(&nv12_desc, nullptr, &nv12_output_))) return false;

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov_desc{};
    ov_desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ov_desc.Texture2D.MipSlice = 0;
    if (FAILED(video_device_->CreateVideoProcessorOutputView(
            nv12_output_.Get(), enumerator_.Get(), &ov_desc, &output_view_))) {
        return false;
    }

    return true;
}

ID3D11Texture2D* D3D11ColorConverter::Convert(ID3D11Texture2D* src_bgra, const RECT* crop_rect) {
    if (!processor_ || !src_bgra || !output_view_) return nullptr;

    if (crop_rect && (crop_rect->right - crop_rect->left) >= 64 && (crop_rect->bottom - crop_rect->top) >= 64) {
        // Fill letterbox margins with deep matte black and preserve exact aspect ratio of the cropped app window
        D3D11_VIDEO_COLOR bg{};
        bg.YCbCr = {0.0625f, 0.5f, 0.5f, 1.0f};
        video_context_->VideoProcessorSetOutputBackgroundColor(processor_.Get(), TRUE, &bg);
        video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, crop_rect);

        const double src_w = static_cast<double>(crop_rect->right - crop_rect->left);
        const double src_h = static_cast<double>(crop_rect->bottom - crop_rect->top);
        const double dst_w = static_cast<double>(dst_w_);
        const double dst_h = static_cast<double>(dst_h_);
        const double scale = (dst_w / src_w < dst_h / src_h) ? (dst_w / src_w) : (dst_h / src_h);
        const LONG fit_w = static_cast<LONG>(src_w * scale) & ~1;
        const LONG fit_h = static_cast<LONG>(src_h * scale) & ~1;
        const LONG ox = ((static_cast<LONG>(dst_w_) - fit_w) / 2) & ~1;
        const LONG oy = ((static_cast<LONG>(dst_h_) - fit_h) / 2) & ~1;
        RECT dest_rc{ox, oy, ox + fit_w, oy + fit_h};
        video_context_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &dest_rc);
    } else {
        video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, FALSE, nullptr);
        video_context_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, FALSE, nullptr);
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv_desc{};
    iv_desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    iv_desc.Texture2D.MipSlice = 0;
    iv_desc.Texture2D.ArraySlice = 0;

    ComPtr<ID3D11VideoProcessorInputView> input_view;
    if (FAILED(video_device_->CreateVideoProcessorInputView(
            src_bgra, enumerator_.Get(), &iv_desc, &input_view))) {
        return nullptr;
    }

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.Get();

    if (FAILED(video_context_->VideoProcessorBlt(
            processor_.Get(), output_view_.Get(), 0, 1, &stream))) {
        return nullptr;
    }
    return nv12_output_.Get();
}

void D3D11ColorConverter::Reset() {
    output_view_.Reset();
    nv12_output_.Reset();
    processor_.Reset();
    enumerator_.Reset();
    video_context_.Reset();
    video_device_.Reset();
    device_.Reset();
}

} // namespace remotedeck::win
