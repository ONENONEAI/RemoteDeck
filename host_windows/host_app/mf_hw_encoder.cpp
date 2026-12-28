#include "mf_hw_encoder.h"

#include <codecapi.h>
#include <cstring>
#include <iostream>

using Microsoft::WRL::ComPtr;

namespace remotedeck::win {

namespace {

GUID CodecToMfSubtype(VideoCodec c) {
    switch (c) {
        case VideoCodec::H265: return MFVideoFormat_HEVC;
        case VideoCodec::AV1:  return MFVideoFormat_AV1;
        case VideoCodec::H264:
        default:               return MFVideoFormat_H264;
    }
}

void SetBoolCodecProp(ICodecAPI* api, const GUID& prop, bool val) {
    if (!api) return;
    VARIANT v{};
    v.vt = VT_BOOL;
    v.boolVal = val ? VARIANT_TRUE : VARIANT_FALSE;
    api->SetValue(&prop, &v);
}

void SetUint32CodecProp(ICodecAPI* api, const GUID& prop, uint32_t val) {
    if (!api) return;
    VARIANT v{};
    v.vt = VT_UI4;
    v.ulVal = val;
    api->SetValue(&prop, &v);
}

} // namespace

MfHardwareEncoder::~MfHardwareEncoder() {
    Shutdown();
}

bool MfHardwareEncoder::Initialize(void* native_d3d11_device, const StreamConfig& cfg) {
    Shutdown();
    if (!native_d3d11_device || cfg.width == 0 || cfg.height == 0) return false;

    cfg_ = cfg;
    d3d11_device_ = static_cast<ID3D11Device*>(native_d3d11_device);

    if (SUCCEEDED(::MFStartup(MF_VERSION))) {
        mf_started_ = true;
    } else {
        return false;
    }

    if (FAILED(::MFCreateDXGIDeviceManager(&reset_token_, &dxgi_mgr_))) return false;
    if (FAILED(dxgi_mgr_->ResetDevice(d3d11_device_.Get(), reset_token_))) return false;

    MFT_REGISTER_TYPE_INFO out_info{};
    out_info.guidMajorType = MFMediaType_Video;
    out_info.guidSubtype = CodecToMfSubtype(cfg_.codec);

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    const HRESULT hr = ::MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        nullptr,
        &out_info,
        &activates,
        &count);

    if (FAILED(hr) || count == 0) {
        return false;
    }

    HRESULT act_hr = activates[0]->ActivateObject(IID_PPV_ARGS(&encoder_));
    for (UINT32 i = 0; i < count; ++i) {
        if (activates[i]) activates[i]->Release();
    }
    ::CoTaskMemFree(activates);
    if (FAILED(act_hr) || !encoder_) return false;

    // Detect & unlock Asynchronous Hardware MFT (NVIDIA NVENC / Intel QSV / AMD AMF)
    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(encoder_->GetAttributes(&attrs))) {
        UINT32 async_flag = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &async_flag)) && async_flag != 0) {
            is_async_ = true;
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        }
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    }

    if (is_async_) {
        encoder_.As(&event_gen_);
    }

    encoder_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(dxgi_mgr_.Get()));

    DWORD in_count = 0, out_count = 0;
    encoder_->GetStreamCount(&in_count, &out_count);
    std::vector<DWORD> in_ids(in_count, 0), out_ids(out_count, 0);
    if (SUCCEEDED(encoder_->GetStreamIDs(in_count, in_ids.data(), out_count, out_ids.data()))) {
        if (!in_ids.empty()) in_stream_id_ = in_ids[0];
        if (!out_ids.empty()) out_stream_id_ = out_ids[0];
    }

    encoder_.As(&codec_api_);
    if (!ConfigureTypesAndCodecApi()) {
        Shutdown();
        return false;
    }

    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    initialized_ = true;
    pending_need_input_ = false;
    force_idr_.store(true);
    std::cout << "[MfHardwareEncoder] Initialized (" << cfg_.width << "x" << cfg_.height
              << "@" << cfg_.fps << "fps, async=" << (is_async_ ? "true" : "false") << ")\n";
    return true;
}

bool MfHardwareEncoder::ConfigureTypesAndCodecApi() {
    SetBoolCodecProp(codec_api_.Get(), CODECAPI_AVLowLatencyMode, true);
    SetUint32CodecProp(codec_api_.Get(), CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
    SetUint32CodecProp(codec_api_.Get(), CODECAPI_AVEncCommonMeanBitRate, cfg_.target_bitrate_kbps * 1000u);
    SetUint32CodecProp(codec_api_.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    SetUint32CodecProp(codec_api_.Get(), CODECAPI_AVEncMPVGOPSize, cfg_.fps * 2);

    ComPtr<IMFMediaType> out_type;
    if (FAILED(::MFCreateMediaType(&out_type))) return false;
    out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out_type->SetGUID(MF_MT_SUBTYPE, CodecToMfSubtype(cfg_.codec));
    out_type->SetUINT32(MF_MT_AVG_BITRATE, cfg_.target_bitrate_kbps * 1000u);
    out_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    ::MFSetAttributeSize(out_type.Get(), MF_MT_FRAME_SIZE, cfg_.width, cfg_.height);
    ::MFSetAttributeRatio(out_type.Get(), MF_MT_FRAME_RATE, cfg_.fps, 1);
    ::MFSetAttributeRatio(out_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (cfg_.codec == VideoCodec::H264) {
        out_type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        if (cfg_.width > 1920 || cfg_.height > 1088 || cfg_.fps > 60) {
            out_type->SetUINT32(MF_MT_MPEG2_LEVEL, eAVEncH264VLevel5_2);
        }
    }

    if (FAILED(encoder_->SetOutputType(out_stream_id_, out_type.Get(), 0))) {
        // Fallback without explicit profile/level attribute if driver auto-negotiates
        out_type->DeleteItem(MF_MT_MPEG2_LEVEL);
        out_type->DeleteItem(MF_MT_MPEG2_PROFILE);
        if (FAILED(encoder_->SetOutputType(out_stream_id_, out_type.Get(), 0))) return false;
    }

    ComPtr<IMFMediaType> in_type;
    if (FAILED(::MFCreateMediaType(&in_type))) return false;
    in_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    in_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    ::MFSetAttributeSize(in_type.Get(), MF_MT_FRAME_SIZE, cfg_.width, cfg_.height);
    ::MFSetAttributeRatio(in_type.Get(), MF_MT_FRAME_RATE, cfg_.fps, 1);
    ::MFSetAttributeRatio(in_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    return SUCCEEDED(encoder_->SetInputType(in_stream_id_, in_type.Get(), 0));
}

bool MfHardwareEncoder::ReconfigureBitrate(uint32_t target_kbps, uint32_t fps) {
    if (!initialized_ || !codec_api_) return false;
    cfg_.target_bitrate_kbps = target_kbps;
    if (fps > 0) cfg_.fps = fps;
    SetUint32CodecProp(codec_api_.Get(), CODECAPI_AVEncCommonMeanBitRate, target_kbps * 1000u);
    return true;
}

void MfHardwareEncoder::ForceKeyFrame() {
    force_idr_.store(true, std::memory_order_release);
}

bool MfHardwareEncoder::Encode(
    const GpuFrame& frame,
    const std::function<void(std::span<const uint8_t> nalu, bool is_keyframe, uint64_t ts_us)>& on_encoded) {
    if (!initialized_ || !frame.native_texture) return false;

    auto emit_one_output = [&](uint64_t ts_us) -> bool {
        MFT_OUTPUT_STREAM_INFO stream_info{};
        encoder_->GetOutputStreamInfo(out_stream_id_, &stream_info);

        MFT_OUTPUT_DATA_BUFFER out_buf{};
        out_buf.dwStreamID = out_stream_id_;
        ComPtr<IMFSample> allocated_sample;
        if (!(stream_info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
            ::MFCreateSample(&allocated_sample);
            ComPtr<IMFMediaBuffer> raw_buf;
            ::MFCreateMemoryBuffer(stream_info.cbSize > 0 ? stream_info.cbSize : 1024 * 1024, &raw_buf);
            allocated_sample->AddBuffer(raw_buf.Get());
            out_buf.pSample = allocated_sample.Get();
        }

        DWORD status = 0;
        const HRESULT hr = encoder_->ProcessOutput(0, 1, &out_buf, &status);
        if (FAILED(hr) || !out_buf.pSample) {
            if (out_buf.pEvents) out_buf.pEvents->Release();
            return false;
        }

        ComPtr<IMFSample> out_sample;
        if (allocated_sample) out_sample = allocated_sample;
        else out_sample.Attach(out_buf.pSample);

        UINT32 clean_point = 0;
        out_sample->GetUINT32(MFSampleExtension_CleanPoint, &clean_point);

        ComPtr<IMFMediaBuffer> contiguous;
        if (SUCCEEDED(out_sample->ConvertToContiguousBuffer(&contiguous))) {
            BYTE* ptr = nullptr;
            DWORD max_len = 0, cur_len = 0;
            if (SUCCEEDED(contiguous->Lock(&ptr, &max_len, &cur_len))) {
                if (cur_len > 0 && on_encoded) {
                    on_encoded(std::span<const uint8_t>(ptr, cur_len), clean_point != 0, ts_us);
                }
                contiguous->Unlock();
            }
        }
        if (out_buf.pEvents) out_buf.pEvents->Release();
        return true;
    };

    // For Asynchronous Hardware MFTs (NVENC/QSV/AMF), pump IMFMediaEventGenerator until METransformNeedInput
    if (is_async_ && event_gen_) {
        while (!pending_need_input_) {
            ComPtr<IMFMediaEvent> ev;
            if (FAILED(event_gen_->GetEvent(0, &ev)) || !ev) return false;
            MediaEventType ev_type = MEUnknown;
            ev->GetType(&ev_type);
            if (ev_type == METransformNeedInput) {
                pending_need_input_ = true;
            } else if (ev_type == METransformHaveOutput) {
                emit_one_output(frame.timestamp_us);
            }
        }
    }

    if (force_idr_.exchange(false, std::memory_order_acq_rel)) {
        SetUint32CodecProp(codec_api_.Get(), CODECAPI_AVEncVideoForceKeyFrame, 1);
    }

    // Wrap D3D11 NV12 texture directly as IMFMediaBuffer (zero CPU copy!)
    ComPtr<IMFMediaBuffer> dxgi_buf;
    if (FAILED(::MFCreateDXGISurfaceBuffer(
            __uuidof(ID3D11Texture2D),
            static_cast<IUnknown*>(frame.native_texture),
            0, FALSE, &dxgi_buf))) {
        return false;
    }

    ComPtr<IMF2DBuffer> buf2d;
    DWORD len = 0;
    if (SUCCEEDED(dxgi_buf.As(&buf2d)) && SUCCEEDED(buf2d->GetContiguousLength(&len))) {
        dxgi_buf->SetCurrentLength(len);
    }

    ComPtr<IMFSample> in_sample;
    if (FAILED(::MFCreateSample(&in_sample))) return false;
    in_sample->AddBuffer(dxgi_buf.Get());
    const LONGLONG dur_100ns = 10'000'000LL / (cfg_.fps > 0 ? cfg_.fps : 60);
    in_sample->SetSampleTime(static_cast<LONGLONG>(frame_index_++) * dur_100ns);
    in_sample->SetSampleDuration(dur_100ns);

    const HRESULT in_hr = encoder_->ProcessInput(in_stream_id_, in_sample.Get(), 0);
    if (FAILED(in_hr)) {
        return false;
    }
    pending_need_input_ = false;

    if (is_async_ && event_gen_) {
        // Non-blocking drain of all immediately available encoded outputs + next NeedInput
        for (int i = 0; i < 64; ++i) {
            ComPtr<IMFMediaEvent> ev;
            const HRESULT ehr = event_gen_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
            if (ehr == MF_E_NO_EVENTS_AVAILABLE || FAILED(ehr) || !ev) break;
            MediaEventType ev_type = MEUnknown;
            ev->GetType(&ev_type);
            if (ev_type == METransformHaveOutput) {
                emit_one_output(frame.timestamp_us);
            } else if (ev_type == METransformNeedInput) {
                pending_need_input_ = true;
            }
        }
    } else {
        while (emit_one_output(frame.timestamp_us)) {}
    }

    return true;
}

void MfHardwareEncoder::Shutdown() {
    initialized_ = false;
    is_async_ = false;
    pending_need_input_ = false;
    if (encoder_) {
        encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    }
    codec_api_.Reset();
    event_gen_.Reset();
    encoder_.Reset();
    dxgi_mgr_.Reset();
    d3d11_device_.Reset();
    if (mf_started_) {
        ::MFShutdown();
        mf_started_ = false;
    }
}

} // namespace remotedeck::win
