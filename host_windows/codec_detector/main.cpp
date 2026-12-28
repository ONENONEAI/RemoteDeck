// CodecDetector.exe — Isolated child process to probe GPU adapters, HDR outputs,
// and Media Foundation Hardware Video Encoders/Decoders without risking main-app crashes.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string EscapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

std::string VendorToImpl(UINT vendor_id) {
    switch (vendor_id) {
        case 0x10DE: return "nvenc";
        case 0x1002: return "amf";
        case 0x8086: return "qsv";
        default: return "mf_hw";
    }
}

bool HasHardwareMft(const GUID& category, const GUID& media_subtype, bool is_encoder) {
    MFT_REGISTER_TYPE_INFO type_info{};
    type_info.guidMajorType = MFMediaType_Video;
    type_info.guidSubtype = media_subtype;

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    const UINT32 flags = is_encoder
        ? (MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER)
        : (MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER);

    const HRESULT hr = ::MFTEnumEx(
        category,
        flags,
        is_encoder ? nullptr : &type_info,
        is_encoder ? &type_info : nullptr,
        &activates,
        &count);

    if (FAILED(hr) || count == 0) {
        return false;
    }
    for (UINT32 i = 0; i < count; ++i) {
        if (activates[i]) activates[i]->Release();
    }
    ::CoTaskMemFree(activates);
    return true;
}

struct GpuProbe {
    std::string name;
    UINT vendor_id = 0;
    std::string impl;
    uint64_t vram_mb = 0;
    bool hdr_output_attached = false;
};

std::vector<GpuProbe> ProbeGpus() {
    std::vector<GpuProbe> gpus;
    std::vector<uint64_t> seen_luids;
    ComPtr<IDXGIFactory6> factory;
    if (FAILED(::CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return gpus;
    }

    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) continue;
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;

        const uint64_t luid_key = (static_cast<uint64_t>(static_cast<uint32_t>(desc.AdapterLuid.HighPart)) << 32) |
                                  static_cast<uint32_t>(desc.AdapterLuid.LowPart);
        bool dup = false;
        for (uint64_t k : seen_luids) {
            if (k == luid_key) { dup = true; break; }
        }
        if (dup) continue;
        seen_luids.push_back(luid_key);

        GpuProbe p;
        p.name = WideToUtf8(desc.Description);
        p.vendor_id = desc.VendorId;
        p.impl = VendorToImpl(desc.VendorId);
        p.vram_mb = static_cast<uint64_t>(desc.DedicatedVideoMemory) / (1024ULL * 1024ULL);

        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> out;
            if (adapter->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
            ComPtr<IDXGIOutput6> out6;
            if (SUCCEEDED(out.As(&out6))) {
                DXGI_OUTPUT_DESC1 od{};
                if (SUCCEEDED(out6->GetDesc1(&od)) &&
                    od.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                    p.hdr_output_attached = true;
                }
            }
        }
        gpus.push_back(std::move(p));
    }
    return gpus;
}

void WriteCacheJson(const std::string& path,
                    const std::vector<GpuProbe>& gpus,
                    bool h264, bool h265, bool av1) {
    std::ofstream ofs(path, std::ios::trunc);
    ofs << "{\n";
    ofs << "  \"codecs\": {\n";
    ofs << "    \"h264\": " << (h264 ? "true" : "false") << ",\n";
    ofs << "    \"h265\": " << (h265 ? "true" : "false") << ",\n";
    ofs << "    \"av1\": " << (av1 ? "true" : "false") << "\n";
    ofs << "  },\n";
    ofs << "  \"gpus\": [\n";
    for (size_t i = 0; i < gpus.size(); ++i) {
        const auto& g = gpus[i];
        ofs << "    {\n";
        ofs << "      \"name\": \"" << EscapeJson(g.name) << "\",\n";
        ofs << "      \"vendor_id\": " << g.vendor_id << ",\n";
        ofs << "      \"impl\": \"" << g.impl << "\",\n";
        ofs << "      \"vram_mb\": " << g.vram_mb << ",\n";
        ofs << "      \"hdr_output_attached\": " << (g.hdr_output_attached ? "true" : "false") << "\n";
        ofs << "    }" << (i + 1 < gpus.size() ? "," : "") << "\n";
    }
    ofs << "  ]\n";
    ofs << "}\n";
}

} // namespace

int main() {
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ::MFStartup(MF_VERSION);

    const auto gpus = ProbeGpus();

    // Hardware encoders
    const bool enc_h264 = HasHardwareMft(MFT_CATEGORY_VIDEO_ENCODER, MFVideoFormat_H264, true);
    const bool enc_h265 = HasHardwareMft(MFT_CATEGORY_VIDEO_ENCODER, MFVideoFormat_HEVC, true);
    const bool enc_av1  = HasHardwareMft(MFT_CATEGORY_VIDEO_ENCODER, MFVideoFormat_AV1, true);

    // Hardware decoders
    const bool dec_h264 = HasHardwareMft(MFT_CATEGORY_VIDEO_DECODER, MFVideoFormat_H264, false);
    const bool dec_h265 = HasHardwareMft(MFT_CATEGORY_VIDEO_DECODER, MFVideoFormat_HEVC, false);
    const bool dec_av1  = HasHardwareMft(MFT_CATEGORY_VIDEO_DECODER, MFVideoFormat_AV1, false);

    WriteCacheJson("encoder_codec_capability_cache.json", gpus, enc_h264, enc_h265, enc_av1);
    WriteCacheJson("decoder_codec_capability_cache.json", gpus, dec_h264, dec_h265, dec_av1);

    std::cout << "[CodecDetector] Detected " << gpus.size() << " hardware GPU(s)\n";
    for (const auto& g : gpus) {
        std::cout << "  - " << g.name << " (" << g.impl << ", " << g.vram_mb
                  << " MB VRAM, HDR=" << (g.hdr_output_attached ? "yes" : "no") << ")\n";
    }
    std::cout << "[CodecDetector] HW Encode: H264=" << enc_h264 << " H265=" << enc_h265 << " AV1=" << enc_av1 << "\n";
    std::cout << "[CodecDetector] HW Decode: H264=" << dec_h264 << " H265=" << dec_h265 << " AV1=" << dec_av1 << "\n";

    ::MFShutdown();
    ::CoUninitialize();
    return 0;
}
