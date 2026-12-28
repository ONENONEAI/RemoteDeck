#include "raw_input_filter.h"

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <vector>
#endif

namespace remotedeck::qt {

void RawInputFilter::SetRelativeModeEnabled(bool enabled, void* native_hwnd) {
    enabled_ = enabled;
#if defined(_WIN32)
    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01; // Generic Desktop Controls
    rid.usUsage = 0x02;     // Mouse
    if (enabled && native_hwnd != nullptr) {
        HWND hwnd = static_cast<HWND>(native_hwnd);
        rid.dwFlags = 0; // Receive WM_INPUT reliably while our window is active
        rid.hwndTarget = hwnd;
        if (::RegisterRawInputDevices(&rid, 1, sizeof(rid))) {
            RECT rc{};
            if (::GetClientRect(hwnd, &rc)) {
                POINT tl{rc.left, rc.top};
                POINT br{rc.right, rc.bottom};
                ::ClientToScreen(hwnd, &tl);
                ::ClientToScreen(hwnd, &br);
                RECT clip{tl.x, tl.y, br.x, br.y};
                ::ClipCursor(&clip);
            }
        } else {
            enabled_ = false;
        }
    } else {
        rid.dwFlags = RIDEV_REMOVE;
        rid.hwndTarget = nullptr;
        ::RegisterRawInputDevices(&rid, 1, sizeof(rid));
        ::ClipCursor(nullptr);
        enabled_ = false;
    }
#else
    (void)native_hwnd;
#endif
}

bool RawInputFilter::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* /*result*/) {
#if defined(_WIN32)
    if (!enabled_ || !rel_cb_ || eventType != "windows_generic_MSG") {
        return false;
    }
    const auto* msg = static_cast<MSG*>(message);
    if (!msg || msg->message != WM_INPUT) {
        return false;
    }

    UINT size = 0;
    ::GetRawInputData(reinterpret_cast<HRAWINPUT>(msg->lParam), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
    if (size == 0) return false;

    std::vector<BYTE> buf(size);
    if (::GetRawInputData(reinterpret_cast<HRAWINPUT>(msg->lParam), RID_INPUT, buf.data(), &size, sizeof(RAWINPUTHEADER)) != size) {
        return false;
    }

    const auto* raw = reinterpret_cast<const RAWINPUT*>(buf.data());
    if (raw->header.dwType == RIM_TYPEMOUSE) {
        const int dx = static_cast<int>(raw->data.mouse.lLastX);
        const int dy = static_cast<int>(raw->data.mouse.lLastY);
        if (dx != 0 || dy != 0) {
            rel_cb_(dx, dy);
        }
    }
#else
    (void)eventType;
    (void)message;
#endif
    return false;
}

} // namespace remotedeck::qt
