#include "clipboard_sync.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstring>

namespace remotedeck::win {

std::string ClipboardSync::ReadUtf8Text(size_t max_bytes) {
    if (!::OpenClipboard(nullptr)) return {};
    std::string result;
    if (HANDLE h = ::GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* wptr = static_cast<const wchar_t*>(::GlobalLock(h))) {
            const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wptr, -1, nullptr, 0, nullptr, nullptr);
            if (needed > 1) {
                result.resize(static_cast<size_t>(needed - 1));
                ::WideCharToMultiByte(CP_UTF8, 0, wptr, -1, result.data(), needed, nullptr, nullptr);
            }
            ::GlobalUnlock(h);
        }
    }
    ::CloseClipboard();

    // UTF-8 safe truncation to keep control packet well within UDP MTU
    if (result.size() > max_bytes) {
        size_t cut = max_bytes;
        while (cut > 0 && (static_cast<uint8_t>(result[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        result.resize(cut);
    }
    return result;
}

bool ClipboardSync::WriteUtf8Text(const std::string& utf8) {
    if (utf8.empty()) return false;
    const int wlen = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (wlen <= 0) return false;

    HGLOBAL hmem = ::GlobalAlloc(GMEM_MOVEABLE, static_cast<size_t>(wlen + 1) * sizeof(wchar_t));
    if (!hmem) return false;
    auto* dst = static_cast<wchar_t*>(::GlobalLock(hmem));
    if (!dst) {
        ::GlobalFree(hmem);
        return false;
    }
    ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), dst, wlen);
    dst[wlen] = L'\0';
    ::GlobalUnlock(hmem);

    if (!::OpenClipboard(nullptr)) {
        ::GlobalFree(hmem);
        return false;
    }
    ::EmptyClipboard();
    if (!::SetClipboardData(CF_UNICODETEXT, hmem)) {
        ::CloseClipboard();
        ::GlobalFree(hmem);
        return false;
    }
    ::CloseClipboard();
    return true;
}

} // namespace remotedeck::win
