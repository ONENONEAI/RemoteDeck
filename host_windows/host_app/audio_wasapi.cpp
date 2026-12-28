#include "audio_wasapi.h"
#include "mmcss_guard.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace remotedeck::win {

namespace {

uint64_t NowMicros() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

inline int16_t FloatToPcm16(float sample) {
    const float clamped = std::clamp(sample, -1.0f, 1.0f);
    return static_cast<int16_t>(std::lround(clamped * 32767.0f));
}

} // namespace

WasapiLoopbackCapturer::~WasapiLoopbackCapturer() {
    Stop();
}

bool WasapiLoopbackCapturer::Start(AudioFrameCallback cb) {
    Stop();
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this, callback = std::move(cb)]() mutable {
        CaptureLoop(std::move(callback));
    });
    return true;
}

void WasapiLoopbackCapturer::Stop() {
    running_.store(false, std::memory_order_release);
    if (thread_.joinable()) {
        thread_.join();
    }
}

void WasapiLoopbackCapturer::CaptureLoop(AudioFrameCallback cb) {
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MmcssGuard mmcss(L"Pro Audio");

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        ::CoUninitialize();
        return;
    }

    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
        ::CoUninitialize();
        return;
    }

    ComPtr<IAudioClient> client;
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf())))) {
        ::CoUninitialize();
        return;
    }

    WAVEFORMATEX* mix_fmt = nullptr;
    if (FAILED(client->GetMixFormat(&mix_fmt)) || !mix_fmt) {
        ::CoUninitialize();
        return;
    }

    const uint32_t sample_rate = mix_fmt->nSamplesPerSec;
    const uint16_t channels = mix_fmt->nChannels;
    const bool is_float = (mix_fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
                          (mix_fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                           reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix_fmt)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);

    // 20ms ring buffer, polled cleanly on 10ms ticks (loopback mode is universally reliable with shared-mode loopback)
    const REFERENCE_TIME buffer_duration = 20 * 10000;
    const HRESULT init_hr = client->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        buffer_duration,
        0,
        mix_fmt,
        nullptr);
    ::CoTaskMemFree(mix_fmt);

    if (FAILED(init_hr)) {
        ::CoUninitialize();
        return;
    }

    ComPtr<IAudioCaptureClient> capture;
    if (FAILED(client->GetService(IID_PPV_ARGS(&capture)))) {
        ::CoUninitialize();
        return;
    }

    if (FAILED(client->Start())) {
        ::CoUninitialize();
        return;
    }

    std::vector<int16_t> pcm_buf;

    while (running_.load(std::memory_order_acquire)) {
        UINT32 packet_frames = 0;
        if (FAILED(capture->GetNextPacketSize(&packet_frames))) break;

        if (packet_frames == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }

        while (packet_frames > 0 && running_.load(std::memory_order_acquire)) {
            BYTE* data = nullptr;
            UINT32 num_frames = 0;
            DWORD flags = 0;
            if (FAILED(capture->GetBuffer(&data, &num_frames, &flags, nullptr, nullptr))) {
                break;
            }

            const size_t sample_count = static_cast<size_t>(num_frames) * channels;
            pcm_buf.resize(sample_count);

            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data) {
                std::fill(pcm_buf.begin(), pcm_buf.end(), 0);
            } else if (is_float) {
                const auto* fptr = reinterpret_cast<const float*>(data);
                for (size_t i = 0; i < sample_count; ++i) {
                    pcm_buf[i] = FloatToPcm16(fptr[i]);
                }
            } else {
                const auto* sptr = reinterpret_cast<const int16_t*>(data);
                std::copy(sptr, sptr + sample_count, pcm_buf.begin());
            }

            capture->ReleaseBuffer(num_frames);

            if (cb && !pcm_buf.empty()) {
                cb(pcm_buf, sample_rate, channels, NowMicros());
            }

            if (FAILED(capture->GetNextPacketSize(&packet_frames))) break;
        }
    }

    client->Stop();
    ::CoUninitialize();
}

} // namespace remotedeck::win
