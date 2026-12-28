#include "mf_hw_decoder.h"

#include <cstring>

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <codecapi.h>
  #include <mfapi.h>
  #include <mferror.h>
  #include <mfidl.h>
  #include <mftransform.h>
  #include <strmif.h>
  #include <wrl/client.h>
  using Microsoft::WRL::ComPtr;
#endif

namespace remotedeck::qt {

struct MfHardwareDecoder::Impl {
    VideoCodec codec = VideoCodec::H264;
    FrameCallback on_frame;
    bool initialized = false;
    bool waiting_for_keyframe = true;
    uint32_t width = 1920;
    uint32_t height = 1080;
    int32_t stride = 1920;

#if defined(_WIN32)
    bool mf_started = false;
    ComPtr<IMFTransform> decoder;
    DWORD in_stream_id = 0;
    DWORD out_stream_id = 0;

    static GUID ToSubtype(VideoCodec c) {
        switch (c) {
            case VideoCodec::H265: return MFVideoFormat_HEVC;
            case VideoCodec::AV1:  return MFVideoFormat_AV1;
            case VideoCodec::H264:
            default:               return MFVideoFormat_H264;
        }
    }

    bool ConfigureOutputNv12() {
        if (!decoder) return false;
        for (DWORD idx = 0;; ++idx) {
            ComPtr<IMFMediaType> out_type;
            const HRESULT hr = decoder->GetOutputAvailableType(out_stream_id, idx, &out_type);
            if (hr == MF_E_NO_MORE_TYPES || FAILED(hr)) break;

            GUID sub{};
            if (SUCCEEDED(out_type->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) {
                if (SUCCEEDED(decoder->SetOutputType(out_stream_id, out_type.Get(), 0))) {
                    UINT32 w = 0, h = 0;
                    if (SUCCEEDED(::MFGetAttributeSize(out_type.Get(), MF_MT_FRAME_SIZE, &w, &h)) && w > 0 && h > 0) {
                        width = w;
                        height = h;
                    }
                    UINT32 default_stride = 0;
                    if (SUCCEEDED(out_type->GetUINT32(MF_MT_DEFAULT_STRIDE, &default_stride)) && default_stride > 0) {
                        stride = static_cast<int32_t>(default_stride);
                    } else {
                        stride = static_cast<int32_t>(width);
                    }
                    return true;
                }
            }
        }
        return false;
    }

    bool InitWin(VideoCodec c) {
        ShutdownWin();
        codec = c;
        if (FAILED(::MFStartup(MF_VERSION))) return false;
        mf_started = true;

        MFT_REGISTER_TYPE_INFO in_info{};
        in_info.guidMajorType = MFMediaType_Video;
        in_info.guidSubtype = ToSubtype(c);

        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        // Prefer synchronous Windows Media Foundation decoders (e.g. Microsoft H264/HEVC/AV1 MFTs)
        // for deterministic low-latency ProcessInput/ProcessOutput without async event stalls.
        const HRESULT hr = ::MFTEnumEx(
            MFT_CATEGORY_VIDEO_DECODER,
            MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
            &in_info,
            nullptr,
            &activates,
            &count);
        if (FAILED(hr) || count == 0) {
            ShutdownWin();
            return false;
        }

        const HRESULT act_hr = activates[0]->ActivateObject(IID_PPV_ARGS(&decoder));
        for (UINT32 i = 0; i < count; ++i) {
            if (activates[i]) activates[i]->Release();
        }
        ::CoTaskMemFree(activates);
        if (FAILED(act_hr) || !decoder) {
            ShutdownWin();
            return false;
        }

        // Enable zero-buffering low-latency decoding & unlock async MFTs if required
        ComPtr<IMFAttributes> attrs;
        if (SUCCEEDED(decoder->GetAttributes(&attrs))) {
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            attrs->SetUINT32(CODECAPI_AVLowLatencyMode, TRUE);
            attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        }

        ComPtr<IMFMediaType> in_type;
        if (FAILED(::MFCreateMediaType(&in_type))) {
            ShutdownWin();
            return false;
        }
        in_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in_type->SetGUID(MF_MT_SUBTYPE, ToSubtype(c));
        ::MFSetAttributeSize(in_type.Get(), MF_MT_FRAME_SIZE, width, height);
        if (FAILED(decoder->SetInputType(in_stream_id, in_type.Get(), 0))) {
            ShutdownWin();
            return false;
        }

        ConfigureOutputNv12();
        decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

        initialized = true;
        waiting_for_keyframe = true;
        return true;
    }

    void ShutdownWin() {
        initialized = false;
        if (decoder) {
            decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        }
        decoder.Reset();
        if (mf_started) {
            ::MFShutdown();
            mf_started = false;
        }
    }

    void DrainOutput(uint64_t ts_us) {
        if (!decoder) return;
        MFT_OUTPUT_STREAM_INFO stream_info{};
        decoder->GetOutputStreamInfo(out_stream_id, &stream_info);

        for (;;) {
            MFT_OUTPUT_DATA_BUFFER out_buf{};
            out_buf.dwStreamID = out_stream_id;

            ComPtr<IMFSample> alloc_sample;
            if (!(stream_info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
                ::MFCreateSample(&alloc_sample);
                ComPtr<IMFMediaBuffer> mbuf;
                const DWORD sz = stream_info.cbSize > 0 ? stream_info.cbSize : (width * height * 3 / 2);
                ::MFCreateMemoryBuffer(sz, &mbuf);
                alloc_sample->AddBuffer(mbuf.Get());
                out_buf.pSample = alloc_sample.Get();
            }

            DWORD status = 0;
            const HRESULT hr = decoder->ProcessOutput(0, 1, &out_buf, &status);
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                ConfigureOutputNv12();
                decoder->GetOutputStreamInfo(out_stream_id, &stream_info);
                continue;
            }
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT || FAILED(hr) || !out_buf.pSample) {
                break;
            }

            ComPtr<IMFSample> sample;
            if (alloc_sample) sample = alloc_sample;
            else sample.Attach(out_buf.pSample);

            ComPtr<IMFMediaBuffer> buf;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf))) {
                BYTE* ptr = nullptr;
                DWORD max_len = 0, cur_len = 0;
                if (SUCCEEDED(buf->Lock(&ptr, &max_len, &cur_len)) && ptr && width > 0 && height > 0) {
                    const uint32_t s = static_cast<uint32_t>(stride > 0 ? stride : static_cast<int32_t>(width));
                    const size_t uv_offset = static_cast<size_t>(s) * height;
                    const size_t need_bytes = uv_offset + static_cast<size_t>(s) * (height / 2);

                    if (cur_len >= need_bytes && on_frame) {
                        DecodedNv12Frame frame;
                        frame.width = width;
                        frame.height = height;
                        frame.timestamp_us = ts_us;
                        frame.y_plane.resize(static_cast<qsizetype>(width * height));
                        frame.uv_plane.resize(static_cast<qsizetype>(width * (height / 2)));

                        // Tightly pack rows if decoder stride has padding
                        for (uint32_t row = 0; row < height; ++row) {
                            std::memcpy(frame.y_plane.data() + row * width, ptr + row * s, width);
                        }
                        for (uint32_t row = 0; row < height / 2; ++row) {
                            std::memcpy(frame.uv_plane.data() + row * width, ptr + uv_offset + row * s, width);
                        }
                        on_frame(std::move(frame));
                    }
                    buf->Unlock();
                }
            }
            if (out_buf.pEvents) out_buf.pEvents->Release();
        }
    }
#endif
};

MfHardwareDecoder::MfHardwareDecoder() : impl_(std::make_unique<Impl>()) {}

MfHardwareDecoder::~MfHardwareDecoder() {
    Shutdown();
}

bool MfHardwareDecoder::Initialize(VideoCodec codec, FrameCallback on_frame) {
    impl_->on_frame = std::move(on_frame);
#if defined(_WIN32)
    return impl_->InitWin(codec);
#else
    impl_->codec = codec;
    impl_->initialized = false;
    return false;
#endif
}

bool MfHardwareDecoder::Decode(std::span<const uint8_t> nalu, bool is_keyframe, uint64_t ts_us) {
#if defined(_WIN32)
    if (!impl_->initialized || nalu.empty()) return false;
    if (impl_->waiting_for_keyframe) {
        if (!is_keyframe) return true; // Drop delta frames until first IDR arrives
        impl_->waiting_for_keyframe = false;
    }

    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(::MFCreateMemoryBuffer(static_cast<DWORD>(nalu.size()), &buf))) return false;
    BYTE* dst = nullptr;
    if (FAILED(buf->Lock(&dst, nullptr, nullptr))) return false;
    std::memcpy(dst, nalu.data(), nalu.size());
    buf->Unlock();
    buf->SetCurrentLength(static_cast<DWORD>(nalu.size()));

    ComPtr<IMFSample> sample;
    if (FAILED(::MFCreateSample(&sample))) return false;
    sample->AddBuffer(buf.Get());
    sample->SetSampleTime(static_cast<LONGLONG>(ts_us * 10ULL));
    if (is_keyframe) {
        sample->SetUINT32(MFSampleExtension_CleanPoint, 1);
    }

    const HRESULT hr = impl_->decoder->ProcessInput(impl_->in_stream_id, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        impl_->DrainOutput(ts_us);
        impl_->decoder->ProcessInput(impl_->in_stream_id, sample.Get(), 0);
    }
    impl_->DrainOutput(ts_us);
    return true;
#else
    (void)nalu; (void)is_keyframe; (void)ts_us;
    return false;
#endif
}

void MfHardwareDecoder::Shutdown() {
#if defined(_WIN32)
    if (impl_) impl_->ShutdownWin();
#endif
}

VideoCodec MfHardwareDecoder::ActiveCodec() const {
    return impl_ ? impl_->codec : VideoCodec::H264;
}

} // namespace remotedeck::qt
