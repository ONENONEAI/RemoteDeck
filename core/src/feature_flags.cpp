#include "remotedeck/core/feature_flags.h"

#include <algorithm>
#include <sstream>

namespace remotedeck {

FeatureMap FeatureFlags::LocalCapabilities() {
    return {
        {"multi_screen", 1},
        {"fps_60", 1},
        {"fps_144", 1},
        {"custom_bitrate", 1},
        {"smart_mouse", 1},
        {"mouse_cursor_separation", 1},
        {"delay_reason", 1},
        {"screen_hdr", 1},
        {"screen_chroma_444", 1},
        {"disconnect_lock", 1},
        {"file_trans", 1},
        {"remote_clipboard", 1},
        {"conpty_terminal", 1},
    };
}

FeatureMap FeatureFlags::Intersect(const FeatureMap& local, const FeatureMap& remote) {
    FeatureMap agreed;
    for (const auto& [key, lver] : local) {
        if (auto it = remote.find(key); it != remote.end()) {
            const int32_t ver = std::min(lver, it->second);
            if (ver > 0) {
                agreed.emplace(key, ver);
            }
        }
    }
    return agreed;
}

bool FeatureFlags::Supports(const FeatureMap& negotiated, const std::string& key, int32_t min_version) {
    auto it = negotiated.find(key);
    return it != negotiated.end() && it->second >= min_version;
}

std::string FeatureFlags::ToJson(const FeatureMap& map) {
    std::ostringstream oss;
    oss << "{";
    bool first = true;
    for (const auto& [k, v] : map) {
        if (!first) {
            oss << ",";
        }
        first = false;
        oss << "\"" << k << "\":" << v;
    }
    oss << "}";
    return oss.str();
}

} // namespace remotedeck
