#include "host_audio_mute.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace remotedeck::win {

namespace {

bool AcquireEndpointVolume(ComPtr<IAudioEndpointVolume>& out_vol) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  IID_PPV_ARGS(&enumerator)))) {
        return false;
    }
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
        return false;
    }
    return SUCCEEDED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                      reinterpret_cast<void**>(out_vol.GetAddressOf())));
}

} // namespace

HostAudioMuteGuard::~HostAudioMuteGuard() {
    RestoreIfApplied();
}

bool HostAudioMuteGuard::SetSessionMuted(bool mute) {
    ComPtr<IAudioEndpointVolume> vol;
    if (!AcquireEndpointVolume(vol)) return false;

    if (mute) {
        if (!applied_mute_) {
            BOOL cur = FALSE;
            if (SUCCEEDED(vol->GetMute(&cur))) {
                original_muted_ = (cur != FALSE);
            }
        }
        if (SUCCEEDED(vol->SetMute(TRUE, nullptr))) {
            applied_mute_ = true;
            return true;
        }
        return false;
    }

    RestoreIfApplied();
    return true;
}

void HostAudioMuteGuard::RestoreIfApplied() {
    if (!applied_mute_) return;
    ComPtr<IAudioEndpointVolume> vol;
    if (AcquireEndpointVolume(vol)) {
        vol->SetMute(original_muted_ ? TRUE : FALSE, nullptr);
    }
    applied_mute_ = false;
}

} // namespace remotedeck::win
