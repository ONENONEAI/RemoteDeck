#include "privacy_screen.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace remotedeck::win {

namespace {

constexpr wchar_t kPrivacyClassName[] = L"RemoteDeckPrivacyVeilWnd";

LRESULT CALLBACK PrivacyWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = ::BeginPaint(hwnd, &ps);
            HBRUSH bg = ::CreateSolidBrush(RGB(10, 14, 22));
            ::FillRect(hdc, &ps.rcPaint, bg);
            ::DeleteObject(bg);

            ::SetBkMode(hdc, TRANSPARENT);
            ::SetTextColor(hdc, RGB(148, 163, 184));
            const wchar_t* notice = L"RemoteDeck 隐私防窥模式已开启 — 按住 Esc 或按 Ctrl+Alt+Del 可立即应急退出防窥屏";
            ::DrawTextW(hdc, notice, -1, &ps.rcPaint, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            ::EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER: {
            // SAFETY FIX #8: Local physical Esc key immediately aborts privacy screen & unlocks input
            if ((::GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
                ::PostQuitMessage(0);
            }
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        default:
            return ::DefWindowProcW(hwnd, msg, wp, lp);
    }
}

} // namespace

PrivacyScreenOverlay::~PrivacyScreenOverlay() {
    Disable();
}

bool PrivacyScreenOverlay::Enable(bool block_local_input) {
    if (active_.exchange(true)) {
        return true;
    }
    ui_thread_ = std::thread([this, block_local_input] {
        WindowThread(block_local_input);
    });
    return true;
}

void PrivacyScreenOverlay::Disable() {
    if (!active_.exchange(false)) {
        return;
    }
    const DWORD tid = thread_id_.load(std::memory_order_acquire);
    if (tid != 0) {
        ::PostThreadMessageW(tid, WM_QUIT, 0, 0);
    }
    if (ui_thread_.joinable()) {
        ui_thread_.join();
    }
    thread_id_.store(0);
}

void PrivacyScreenOverlay::WindowThread(bool block_local_input) {
    thread_id_.store(::GetCurrentThreadId(), std::memory_order_release);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = PrivacyWndProc;
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = kPrivacyClassName;
    ::RegisterClassExW(&wc);

    const int vx = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);

    HWND hwnd = ::CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_LAYERED,
        kPrivacyClassName,
        L"RemoteDeck Privacy",
        WS_POPUP,
        vx, vy, vw, vh,
        nullptr, nullptr, wc.hInstance, nullptr);

    if (hwnd) {
        ::SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        // Hide privacy veil from capture APIs (Windows 10 2004+ WDA_EXCLUDEFROMCAPTURE = 0x11)
        constexpr DWORD kExcludeFromCapture = 0x00000011;
        ::SetWindowDisplayAffinity(hwnd, kExcludeFromCapture);
        ::SetTimer(hwnd, 1, 100, nullptr);
        ::ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        ::UpdateWindow(hwnd);
    }

    if (block_local_input) {
        ::BlockInput(TRUE);
    }

    MSG msg{};
    while (active_.load(std::memory_order_acquire) && ::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    active_.store(false, std::memory_order_release);
    if (block_local_input) {
        ::BlockInput(FALSE);
    }
    if (hwnd) {
        ::KillTimer(hwnd, 1);
        ::DestroyWindow(hwnd);
    }
}

} // namespace remotedeck::win
