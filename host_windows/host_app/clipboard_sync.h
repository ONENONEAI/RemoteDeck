#pragma once

#include <string>

namespace remotedeck::win {

// Safe UTF-8 <-> Win32 CF_UNICODETEXT bidirectional clipboard helper.
class ClipboardSync {
public:
    static std::string ReadUtf8Text(size_t max_bytes = 1024);
    static bool WriteUtf8Text(const std::string& utf8);
};

} // namespace remotedeck::win
