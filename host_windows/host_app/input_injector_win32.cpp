#include "input_injector_win32.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace remotedeck::win {

namespace {

// Maps USB HID Keyboard Usage ID (Page 0x07) -> {Windows ScanCode, is_extended}
std::pair<WORD, bool> HidUsageToScanCode(uint32_t hid) {
    // Letters A-Z (HID 0x04..0x1D)
    static constexpr WORD kAlphaScan[26] = {
        0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
        0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C
    };
    if (hid >= 0x04 && hid <= 0x1D) return {kAlphaScan[hid - 0x04], false};

    // Numbers 1-9, 0 (HID 0x1E..0x27)
    if (hid >= 0x1E && hid <= 0x27) return {static_cast<WORD>(0x02 + (hid - 0x1E)), false};

    // Function keys F1-F10 (0x3A..0x43), F11-F12 (0x44..0x45)
    if (hid >= 0x3A && hid <= 0x43) return {static_cast<WORD>(0x3B + (hid - 0x3A)), false};
    if (hid == 0x44) return {0x57, false};
    if (hid == 0x45) return {0x58, false};

    switch (hid) {
        case 0x28: return {0x1C, false}; // Enter
        case 0x29: return {0x01, false}; // Escape
        case 0x2A: return {0x0E, false}; // Backspace
        case 0x2B: return {0x0F, false}; // Tab
        case 0x2C: return {0x39, false}; // Space
        case 0x2D: return {0x0C, false}; // -
        case 0x2E: return {0x0D, false}; // =
        case 0x2F: return {0x1A, false}; // [
        case 0x30: return {0x1B, false}; // ]
        case 0x31: return {0x2B, false}; // backslash
        case 0x33: return {0x27, false}; // ;
        case 0x34: return {0x28, false}; // '
        case 0x35: return {0x29, false}; // `
        case 0x36: return {0x33, false}; // ,
        case 0x37: return {0x34, false}; // .
        case 0x38: return {0x35, false}; // /
        case 0x39: return {0x3A, false}; // CapsLock
        case 0x46: return {0x37, true};  // PrintScreen
        case 0x47: return {0x46, false}; // ScrollLock
        case 0x48: return {0x45, false}; // Pause
        case 0x49: return {0x52, true};  // Insert
        case 0x4A: return {0x47, true};  // Home
        case 0x4B: return {0x49, true};  // PageUp
        case 0x4C: return {0x53, true};  // Delete
        case 0x4D: return {0x4F, true};  // End
        case 0x4E: return {0x51, true};  // PageDown
        case 0x4F: return {0x4D, true};  // Right
        case 0x50: return {0x4B, true};  // Left
        case 0x51: return {0x50, true};  // Down
        case 0x52: return {0x48, true};  // Up
        case 0x53: return {0x45, true};  // NumLock
        case 0x54: return {0x35, true};  // Numpad /
        case 0x55: return {0x37, false}; // Numpad *
        case 0x56: return {0x4A, false}; // Numpad -
        case 0x57: return {0x4E, false}; // Numpad +
        case 0x58: return {0x1C, true};  // Numpad Enter
        case 0x59: return {0x4F, false}; // Numpad 1
        case 0x5A: return {0x50, false}; // Numpad 2
        case 0x5B: return {0x51, false}; // Numpad 3
        case 0x5C: return {0x4B, false}; // Numpad 4
        case 0x5D: return {0x4C, false}; // Numpad 5
        case 0x5E: return {0x4D, false}; // Numpad 6
        case 0x5F: return {0x47, false}; // Numpad 7
        case 0x60: return {0x48, false}; // Numpad 8
        case 0x61: return {0x49, false}; // Numpad 9
        case 0x62: return {0x52, false}; // Numpad 0
        case 0x63: return {0x53, false}; // Numpad .
        case 0xE0: return {0x1D, false}; // Left Ctrl
        case 0xE1: return {0x2A, false}; // Left Shift
        case 0xE2: return {0x38, false}; // Left Alt
        case 0xE3: return {0x5B, true};  // Left Win
        case 0xE4: return {0x1D, true};  // Right Ctrl
        case 0xE5: return {0x36, false}; // Right Shift
        case 0xE6: return {0x38, true};  // Right Alt
        case 0xE7: return {0x5C, true};  // Right Win
        default:   return {static_cast<WORD>(hid & 0xFF), false};
    }
}

} // namespace

void Win32InputInjector::SetActiveDisplayRect(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    display_x_ = x;
    display_y_ = y;
    display_w_ = std::max(1u, w);
    display_h_ = std::max(1u, h);
}

void Win32InputInjector::Inject(const InputEvent& ev) {
    INPUT input{};

    switch (ev.type) {
        case InputEvent::Type::MouseAbs: {
            // Translate normalized [0..65535] within active monitor -> virtual desktop [0..65535]
            const int32_t vx = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int32_t vy = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int32_t vw = std::max(1, ::GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1);
            const int32_t vh = std::max(1, ::GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1);

            const double px = static_cast<double>(display_x_) + (static_cast<double>(ev.x) / 65535.0) * static_cast<double>(std::max(1u, display_w_ - 1));
            const double py = static_cast<double>(display_y_) + (static_cast<double>(ev.y) / 65535.0) * static_cast<double>(std::max(1u, display_h_ - 1));
            ::SetCursorPos(static_cast<int>(std::lround(px)), static_cast<int>(std::lround(py)));

            const LONG norm_x = static_cast<LONG>(((px - vx) * 65535.0) / static_cast<double>(vw));
            const LONG norm_y = static_cast<LONG>(((py - vy) * 65535.0) / static_cast<double>(vh));

            input.type = INPUT_MOUSE;
            input.mi.dx = std::clamp<LONG>(norm_x, 0, 65535);
            input.mi.dy = std::clamp<LONG>(norm_y, 0, 65535);
            input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
            ::SendInput(1, &input, sizeof(INPUT));
            break;
        }
        case InputEvent::Type::MouseRel: {
            input.type = INPUT_MOUSE;
            input.mi.dx = ev.x;
            input.mi.dy = ev.y;
            input.mi.dwFlags = MOUSEEVENTF_MOVE;
            ::SendInput(1, &input, sizeof(INPUT));
            break;
        }
        case InputEvent::Type::MouseBtn: {
            input.type = INPUT_MOUSE;
            switch (ev.code) {
                case 1: input.mi.dwFlags = ev.pressed ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; break;
                case 2: input.mi.dwFlags = ev.pressed ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; break;
                case 3: input.mi.dwFlags = ev.pressed ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; break;
                case 4:
                    input.mi.dwFlags = ev.pressed ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
                    input.mi.mouseData = XBUTTON1;
                    break;
                case 5:
                    input.mi.dwFlags = ev.pressed ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
                    input.mi.mouseData = XBUTTON2;
                    break;
                default: return;
            }
            ::SendInput(1, &input, sizeof(INPUT));
            break;
        }
        case InputEvent::Type::MouseWheel: {
            input.type = INPUT_MOUSE;
            if (ev.y != 0) {
                input.mi.dwFlags = MOUSEEVENTF_WHEEL;
                input.mi.mouseData = static_cast<DWORD>(ev.y);
                ::SendInput(1, &input, sizeof(INPUT));
            }
            if (ev.x != 0) {
                input.mi.dwFlags = MOUSEEVENTF_HWHEEL;
                input.mi.mouseData = static_cast<DWORD>(ev.x);
                ::SendInput(1, &input, sizeof(INPUT));
            }
            break;
        }
        case InputEvent::Type::KeyHid: {
            const auto [scancode, extended] = HidUsageToScanCode(ev.code);
            if (scancode == 0) return;
            input.type = INPUT_KEYBOARD;
            input.ki.wScan = scancode;
            input.ki.dwFlags = KEYEVENTF_SCANCODE;
            if (extended) input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
            if (!ev.pressed) input.ki.dwFlags |= KEYEVENTF_KEYUP;
            ::SendInput(1, &input, sizeof(INPUT));
            break;
        }
        case InputEvent::Type::TextUnicode: {
            const uint32_t cp = ev.code;
            if (cp == 0 || cp > 0x10FFFFu) return;
            if (cp <= 0xFFFFu) {
                const WORD ch = static_cast<WORD>(cp);
                INPUT seq[2]{};
                seq[0].type = INPUT_KEYBOARD;
                seq[0].ki.wScan = ch;
                seq[0].ki.dwFlags = KEYEVENTF_UNICODE;
                seq[1].type = INPUT_KEYBOARD;
                seq[1].ki.wScan = ch;
                seq[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
                ::SendInput(2, seq, sizeof(INPUT));
            } else {
                // Full Emoji & supplementary astral plane support via UTF-16 surrogate pair
                const uint32_t u = cp - 0x10000u;
                const WORD hi = static_cast<WORD>(0xD800u + (u >> 10));
                const WORD lo = static_cast<WORD>(0xDC00u + (u & 0x3FFu));
                INPUT seq[4]{};
                seq[0].type = INPUT_KEYBOARD; seq[0].ki.wScan = hi; seq[0].ki.dwFlags = KEYEVENTF_UNICODE;
                seq[1].type = INPUT_KEYBOARD; seq[1].ki.wScan = lo; seq[1].ki.dwFlags = KEYEVENTF_UNICODE;
                seq[2].type = INPUT_KEYBOARD; seq[2].ki.wScan = lo; seq[2].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
                seq[3].type = INPUT_KEYBOARD; seq[3].ki.wScan = hi; seq[3].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
                ::SendInput(4, seq, sizeof(INPUT));
            }
            break;
        }
    }
}

void Win32InputInjector::TriggerCtrlAltDel() {
    using SendSasFn = VOID(WINAPI*)(BOOL);
    HMODULE sas = ::LoadLibraryW(L"sas.dll");
    if (!sas) return;
    if (auto fn = reinterpret_cast<SendSasFn>(::GetProcAddress(sas, "SendSAS"))) {
        fn(FALSE);
    }
    ::FreeLibrary(sas);
}

} // namespace remotedeck::win
