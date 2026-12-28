#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace remotedeck::win {

struct DesktopWindowInfo {
    uint64_t hwnd = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    std::string title;
};

// Enumerates visible top-level desktop windows and tracks live crop rect for Single-App Window Mode.
class WindowManager {
public:
    static std::vector<DesktopWindowInfo> EnumerateVisibleWindows(size_t max_count = 14);

    // Focuses target window (if valid) and tracks its live bounds; pass 0 to restore full desktop.
    bool SetTargetWindow(uint64_t hwnd_val);
    uint64_t TargetWindow() const { return target_hwnd_; }

    // Computes both the display-relative crop RECT for D3D11ColorConverter and absolute screen bounds
    // for Win32InputInjector. Returns false if target window closed or fell off active display.
    bool QueryActiveCrop(int32_t disp_x, int32_t disp_y, uint32_t disp_w, uint32_t disp_h,
                         RECT& out_crop_rel,
                         int32_t& out_abs_x, int32_t& out_abs_y,
                         uint32_t& out_abs_w, uint32_t& out_abs_h);

private:
    uint64_t target_hwnd_ = 0;
};

} // namespace remotedeck::win
