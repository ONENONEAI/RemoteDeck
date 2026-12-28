#include "dxgi_capturer.h"

#include <shellscalingapi.h>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>

using Microsoft::WRL::ComPtr;

namespace remotedeck::win {

namespace {

uint64_t NowMicros() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

uint64_t Fnv1a64(const uint8_t* data, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

std::string WideToUtf8(const wchar_t* wstr) {
    if (!wstr || !*wstr) return {};
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), n, nullptr, nullptr);
    return out;
}

} // namespace

DxgiCapturer::~DxgiCapturer() {
    ResetDuplication();
}

std::vector<DisplayInfo> DxgiCapturer::EnumerateDisplays() {
    outputs_.clear();
    std::vector<DisplayInfo> result;

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(::CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return result;
    }

    uint32_t next_id = 1;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;

        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;

            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;

            InternalOutput item{};
            item.adapter_index = a;
            item.output_index = o;
            item.info.id = next_id++;
            item.info.device_name = WideToUtf8(desc.DeviceName);
            item.info.x = desc.DesktopCoordinates.left;
            item.info.y = desc.DesktopCoordinates.top;
            item.info.width = static_cast<uint32_t>(desc.DesktopCoordinates.right - desc.DesktopCoordinates.left);
            item.info.height = static_cast<uint32_t>(desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top);
            item.info.is_primary = (item.info.x == 0 && item.info.y == 0);

            // Query refresh rate via DEVMODEW
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (::EnumDisplaySettingsW(desc.DeviceName, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 0) {
                item.info.refresh_hz = dm.dmDisplayFrequency;
            }

            // Query per-monitor DPI scale
            UINT dpi_x = 96, dpi_y = 96;
            if (desc.Monitor && SUCCEEDED(::GetDpiForMonitor(desc.Monitor, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y))) {
                item.info.dpi_scale = static_cast<float>(dpi_x) / 96.0f;
            }

            // Probe HDR10 capability via IDXGIOutput6
            ComPtr<IDXGIOutput6> out6;
            if (SUCCEEDED(output.As(&out6))) {
                DXGI_OUTPUT_DESC1 od1{};
                if (SUCCEEDED(out6->GetDesc1(&od1)) &&
                    od1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                    item.info.hdr_capable = true;
                }
            }

            result.push_back(item.info);
            outputs_.push_back(std::move(item));
        }
    }
    return result;
}

bool DxgiCapturer::SwitchDisplay(uint32_t display_id) {
    if (outputs_.empty()) {
        EnumerateDisplays();
    }
    for (const auto& o : outputs_) {
        if (o.info.id == display_id || (display_id == 0 && o.info.is_primary)) {
            if (InitDuplication(o)) {
                active_display_id_ = o.info.id;
                active_hdr_ = o.info.hdr_capable;
                return true;
            }
            return false;
        }
    }
    if (!outputs_.empty() && InitDuplication(outputs_.front())) {
        active_display_id_ = outputs_.front().info.id;
        active_hdr_ = outputs_.front().info.hdr_capable;
        return true;
    }
    return false;
}

bool DxgiCapturer::InitDuplication(const InternalOutput& target) {
    ResetDuplication();
    using_gdi_fallback_ = false;

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(::CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;

    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapters1(target.adapter_index, &adapter))) return false;

    ComPtr<IDXGIOutput> output;
    if (FAILED(adapter->EnumOutputs(target.output_index, &output))) return false;

    // Pin D3D11 device directly to the owning GPU adapter for true zero-copy VRAM capture
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL chosen{};
    HRESULT hr = ::D3D11CreateDevice(
        adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
        levels, 2, D3D11_SDK_VERSION, &device_, &chosen, &context_);
    if (FAILED(hr)) {
        hr = ::D3D11CreateDevice(
            adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels, 2, D3D11_SDK_VERSION, &device_, &chosen, &context_);
    }
    if (FAILED(hr)) {
        std::cerr << "[DxgiCapturer] D3D11CreateDevice failed hr=0x" << std::hex << hr << std::dec << "\n";
        return false;
    }
    ++device_gen_;

    // Enable D3D11 multithread protection (required when sharing ID3D11Device with MF HW encoder)
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(device_.As(&mt))) {
        mt->SetMultithreadProtected(TRUE);
    }

    // Preferred path: IDXGIOutput5::DuplicateOutput1 (supports HDR FP16 / 10-bit & BGRA negotiation)
    ComPtr<IDXGIOutput5> out5;
    if (SUCCEEDED(output.As(&out5))) {
        const DXGI_FORMAT formats[] = {
            DXGI_FORMAT_B8G8R8A8_UNORM,
            DXGI_FORMAT_R16G16B16A16_FLOAT,
        };
        const UINT fmt_count = target.info.hdr_capable ? 2u : 1u;
        hr = out5->DuplicateOutput1(device_.Get(), 0, fmt_count, formats, &duplication_);
        if (SUCCEEDED(hr)) {
            std::cout << "[DxgiCapturer] Active capture backend: DXGI Output5 DuplicateOutput1 (zero-copy)\n";
            return true;
        }
    }

    // Fallback path 1: IDXGIOutput1::DuplicateOutput
    ComPtr<IDXGIOutput1> out1;
    if (SUCCEEDED(output.As(&out1))) {
        hr = out1->DuplicateOutput(device_.Get(), &duplication_);
        if (SUCCEEDED(hr)) {
            std::cout << "[DxgiCapturer] Active capture backend: DXGI Output1 DuplicateOutput (zero-copy)\n";
            return true;
        }
    }

    // Fallback path 2: GDI BitBlt uploaded to D3D11 BGRA texture (covers non-interactive / locked sessions)
    std::cout << "[DxgiCapturer] DXGI DuplicateOutput unavailable (hr=0x" << std::hex << hr << std::dec
              << "), activating GDI BitBlt -> D3D11 fallback.\n";
    D3D11_TEXTURE2D_DESC td{};
    td.Width = target.info.width;
    td.Height = target.info.height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &gdi_texture_))) {
        return false;
    }
    gdi_pixels_.resize(static_cast<size_t>(target.info.width) * target.info.height * 4);
    using_gdi_fallback_ = true;
    return true;
}

bool DxgiCapturer::AcquireFrameGdiFallback(GpuFrame& out_frame) {
    const DisplayInfo* disp = ActiveDisplay();
    if (!disp || !gdi_texture_ || !context_) return false;

    HDC screen_dc = ::GetDC(nullptr);
    HDC mem_dc = ::CreateCompatibleDC(screen_dc);
    HBITMAP bmp = ::CreateCompatibleBitmap(screen_dc, static_cast<int>(disp->width), static_cast<int>(disp->height));
    HGDIOBJ old_obj = ::SelectObject(mem_dc, bmp);

    ::BitBlt(mem_dc, 0, 0, static_cast<int>(disp->width), static_cast<int>(disp->height),
             screen_dc, disp->x, disp->y, SRCCOPY | CAPTUREBLT);

    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (::GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor) {
        ICONINFO ii{};
        int hx = 0, hy = 0;
        if (::GetIconInfo(ci.hCursor, &ii)) {
            hx = static_cast<int>(ii.xHotspot);
            hy = static_cast<int>(ii.yHotspot);
            if (ii.hbmMask) ::DeleteObject(ii.hbmMask);
            if (ii.hbmColor) ::DeleteObject(ii.hbmColor);
        }
        ::DrawIconEx(mem_dc, ci.ptScreenPos.x - disp->x - hx, ci.ptScreenPos.y - disp->y - hy,
                     ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
    }

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(bih);
    bih.biWidth = static_cast<LONG>(disp->width);
    bih.biHeight = -static_cast<LONG>(disp->height); // top-down BGRA
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    ::GetDIBits(mem_dc, bmp, 0, disp->height, gdi_pixels_.data(), reinterpret_cast<BITMAPINFO*>(&bih), DIB_RGB_COLORS);

    ::SelectObject(mem_dc, old_obj);
    ::DeleteObject(bmp);
    ::DeleteDC(mem_dc);
    ::ReleaseDC(nullptr, screen_dc);

    context_->UpdateSubresource(gdi_texture_.Get(), 0, nullptr, gdi_pixels_.data(), disp->width * 4, 0);
    out_frame.native_texture = gdi_texture_.Get();
    out_frame.width = disp->width;
    out_frame.height = disp->height;
    out_frame.timestamp_us = NowMicros();
    out_frame.has_dirty_rects = true;
    out_frame.is_hdr = false;
    return true;
}

void DxgiCapturer::ResetDuplication() {
    ReleaseFrame();
    gdi_texture_.Reset();
    duplication_.Reset();
    context_.Reset();
    device_.Reset();
    using_gdi_fallback_ = false;
}

bool DxgiCapturer::AcquireFrame(GpuFrame& out_frame, CursorUpdate& out_cursor, uint32_t timeout_ms) {
    out_frame = {};
    out_cursor = {};

    if (using_gdi_fallback_) {
        return AcquireFrameGdiFallback(out_frame);
    }

    if (!duplication_) {
        if (!SwitchDisplay(active_display_id_)) {
            return false;
        }
        if (using_gdi_fallback_) {
            return AcquireFrameGdiFallback(out_frame);
        }
    }

    ReleaseFrame();

    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> desktop_res;
    const HRESULT hr = duplication_->AcquireNextFrame(timeout_ms, &info, &desktop_res);

    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return false;
    }
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_DEVICE_REMOVED) {
        // Automatic recovery on UAC, lock screen, resolution change, or fullscreen switch
        EnumerateDisplays();
        SwitchDisplay(active_display_id_);
        return false;
    }
    if (FAILED(hr)) {
        return false;
    }

    frame_acquired_ = true;

    // 1. Cursor separation (zero-lag local cursor rendering)
    if (info.LastMouseUpdateTime.QuadPart != 0) {
        out_cursor.position_updated = true;
        out_cursor.visible = (info.PointerPosition.Visible != FALSE);
        out_cursor.x = info.PointerPosition.Position.x;
        out_cursor.y = info.PointerPosition.Position.y;
    }
    if (info.PointerShapeBufferSize > 0) {
        pointer_shape_buf_.resize(info.PointerShapeBufferSize);
        UINT req_size = 0;
        DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info{};
        if (SUCCEEDED(duplication_->GetFramePointerShape(
                info.PointerShapeBufferSize, pointer_shape_buf_.data(), &req_size, &shape_info))) {
            const uint64_t hash = Fnv1a64(pointer_shape_buf_.data(), req_size);
            if (hash != last_cursor_hash_) {
                last_cursor_hash_ = hash;
                out_cursor.shape_updated = true;
                out_cursor.shape_hash = hash;
                out_cursor.width = shape_info.Width;
                out_cursor.height = shape_info.Height;
                out_cursor.hotspot_x = shape_info.HotSpot.x;
                out_cursor.hotspot_y = shape_info.HotSpot.y;
                out_cursor.bgra_pixels.assign(pointer_shape_buf_.begin(), pointer_shape_buf_.begin() + req_size);
            }
        }
    }

    // 2. Check dirty rects (static office screen has LastPresentTime == 0 -> skip encode!)
    out_frame.has_dirty_rects = (info.LastPresentTime.QuadPart != 0 || info.TotalMetadataBufferSize > 0);
    if (info.TotalMetadataBufferSize > 0) {
        metadata_buf_.resize(info.TotalMetadataBufferSize);
        UINT dirty_size = 0;
        duplication_->GetFrameDirtyRects(
            static_cast<UINT>(metadata_buf_.size()),
            reinterpret_cast<RECT*>(metadata_buf_.data()),
            &dirty_size);
    }

    if (FAILED(desktop_res.As(&acquired_texture_))) {
        ReleaseFrame();
        return false;
    }

    D3D11_TEXTURE2D_DESC tex_desc{};
    acquired_texture_->GetDesc(&tex_desc);
    out_frame.native_texture = acquired_texture_.Get();
    out_frame.width = tex_desc.Width;
    out_frame.height = tex_desc.Height;
    out_frame.timestamp_us = NowMicros();
    out_frame.is_hdr = active_hdr_;
    return true;
}

void DxgiCapturer::ReleaseFrame() {
    acquired_texture_.Reset();
    if (frame_acquired_ && duplication_) {
        duplication_->ReleaseFrame();
        frame_acquired_ = false;
    }
}

const DisplayInfo* DxgiCapturer::ActiveDisplay() const {
    for (const auto& o : outputs_) {
        if (o.info.id == active_display_id_) {
            return &o.info;
        }
    }
    return nullptr;
}

} // namespace remotedeck::win
