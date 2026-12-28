#include "window_manager.h"

#include <dwmapi.h>

#include <algorithm>
#include <cstring>

namespace remotedeck::win {

namespace {

std::string WideToUtf8(const wchar_t* wstr, int len = -1) {
    if (!wstr || len == 0) return {};
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wstr, len, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wstr, len, out.data(), needed, nullptr, nullptr);
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

bool GetWindowBoundsSafe(HWND hwnd, RECT& rc) {
    if (SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
        if ((rc.right - rc.left) >= 64 && (rc.bottom - rc.top) >= 64) {
            return true;
        }
    }
    return ::GetWindowRect(hwnd, &rc) != FALSE && (rc.right - rc.left) >= 64 && (rc.bottom - rc.top) >= 64;
}

bool IsCapturableTopLevelWindow(HWND hwnd) {
    if (!::IsWindowVisible(hwnd)) return false;
    if (::GetWindow(hwnd, GW_OWNER) != nullptr) return false;

    const LONG_PTR ex = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) != 0 || (ex & WS_EX_NOACTIVATE) != 0) return false;

    DWORD cloaked = 0;
    if (SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }

    const int title_len = ::GetWindowTextLengthW(hwnd);
    if (title_len <= 0) return false;

    if (!::IsIconic(hwnd)) {
        RECT rc{};
        if (!GetWindowBoundsSafe(hwnd, rc)) return false;
        if ((rc.right - rc.left) < 160 || (rc.bottom - rc.top) < 100) return false;
    }

    wchar_t cls[64]{};
    ::GetClassNameW(hwnd, cls, 64);
    if (std::wcscmp(cls, L"Progman") == 0 || std::wcscmp(cls, L"WorkerW") == 0 ||
        std::wcscmp(cls, L"Shell_TrayWnd") == 0 || std::wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
        std::wcscmp(cls, L"ConsoleWindowClass") == 0 || std::wcscmp(cls, L"PseudoConsoleWindow") == 0) {
        return false;
    }

    wchar_t title_chk[128]{};
    ::GetWindowTextW(hwnd, title_chk, 127);
    if (std::wcsstr(title_chk, L"RemoteDeck") != nullptr ||
        std::wcsstr(title_chk, L"RemoteHost") != nullptr ||
        std::wcsstr(title_chk, L"RemoteWebGateway") != nullptr ||
        std::wcsstr(title_chk, L"cmd.exe") != nullptr) {
        return false;
    }
    return true;
}

struct EnumCtx {
    std::vector<DesktopWindowInfo>* list = nullptr;
    size_t max_count = 14;
};

BOOL CALLBACK EnumWinProc(HWND hwnd, LPARAM lparam) {
    auto* ctx = reinterpret_cast<EnumCtx*>(lparam);
    if (!ctx || !ctx->list || ctx->list->size() >= ctx->max_count) return FALSE;
    if (!IsCapturableTopLevelWindow(hwnd)) return TRUE;

    wchar_t title_buf[128]{};
    const int n = ::GetWindowTextW(hwnd, title_buf, 127);
    if (n <= 0) return TRUE;

    RECT rc{0, 0, 800, 600};
    if (!::IsIconic(hwnd) && !GetWindowBoundsSafe(hwnd, rc)) return TRUE;

    DesktopWindowInfo info{};
    info.hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
    info.x = rc.left;
    info.y = rc.top;
    info.width = static_cast<uint32_t>(rc.right - rc.left);
    info.height = static_cast<uint32_t>(rc.bottom - rc.top);
    info.title = WideToUtf8(title_buf, n);
    ctx->list->push_back(std::move(info));
    return TRUE;
}

} // namespace

std::vector<DesktopWindowInfo> WindowManager::EnumerateVisibleWindows(size_t max_count) {
    std::vector<DesktopWindowInfo> out;
    out.reserve(max_count);
    EnumCtx ctx{&out, max_count};
    ::EnumWindows(EnumWinProc, reinterpret_cast<LPARAM>(&ctx));
    return out;
}

bool WindowManager::SetTargetWindow(uint64_t hwnd_val) {
    if (hwnd_val == 0) {
        target_hwnd_ = 0;
        return true;
    }
    HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(hwnd_val));
    if (!::IsWindow(hwnd)) {
        target_hwnd_ = 0;
        return false;
    }
    if (::IsIconic(hwnd)) {
        ::ShowWindow(hwnd, SW_RESTORE);
    }
    // Reliably bring target app window above overlapping windows even from background host process
    HWND fg = ::GetForegroundWindow();
    const DWORD fg_tid = fg ? ::GetWindowThreadProcessId(fg, nullptr) : 0;
    const DWORD cur_tid = ::GetCurrentThreadId();
    bool attached = false;
    if (fg_tid != 0 && fg_tid != cur_tid) {
        attached = (::AttachThreadInput(cur_tid, fg_tid, TRUE) != FALSE);
    }
    ::BringWindowToTop(hwnd);
    ::SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    ::SetForegroundWindow(hwnd);
    if (attached) {
        ::AttachThreadInput(cur_tid, fg_tid, FALSE);
    }
    target_hwnd_ = hwnd_val;
    return true;
}

bool WindowManager::QueryActiveCrop(int32_t disp_x, int32_t disp_y, uint32_t disp_w, uint32_t disp_h,
                                    RECT& out_crop_rel,
                                    int32_t& out_abs_x, int32_t& out_abs_y,
                                    uint32_t& out_abs_w, uint32_t& out_abs_h) {
    if (target_hwnd_ == 0) return false;
    HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(target_hwnd_));
    if (!::IsWindow(hwnd) || !::IsWindowVisible(hwnd) || ::IsIconic(hwnd)) {
        target_hwnd_ = 0;
        return false;
    }
    RECT rc{};
    if (!GetWindowBoundsSafe(hwnd, rc)) {
        return false;
    }

    const int32_t disp_r = disp_x + static_cast<int32_t>(disp_w);
    const int32_t disp_b = disp_y + static_cast<int32_t>(disp_h);

    const int32_t cl = std::clamp<int32_t>(rc.left, disp_x, disp_r);
    const int32_t ct = std::clamp<int32_t>(rc.top, disp_y, disp_b);
    const int32_t cr = std::clamp<int32_t>(rc.right, disp_x, disp_r);
    const int32_t cb = std::clamp<int32_t>(rc.bottom, disp_y, disp_b);

    // Ensure even dimensions >= 64 for NV12 VideoProcessor hardware compatibility
    const int32_t cw = (cr - cl) & ~1;
    const int32_t ch = (cb - ct) & ~1;
    if (cw < 64 || ch < 64) {
        return false;
    }

    out_crop_rel.left = cl - disp_x;
    out_crop_rel.top = ct - disp_y;
    out_crop_rel.right = out_crop_rel.left + cw;
    out_crop_rel.bottom = out_crop_rel.top + ch;

    out_abs_x = cl;
    out_abs_y = ct;
    out_abs_w = static_cast<uint32_t>(cw);
    out_abs_h = static_cast<uint32_t>(ch);
    return true;
}

} // namespace remotedeck::win
