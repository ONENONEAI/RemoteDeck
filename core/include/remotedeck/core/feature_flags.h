#pragma once

#include "remotedeck/core/interfaces.h"
#include "remotedeck/core/streamer_exports.h"
#include <string>

namespace remotedeck {

class REMOTEDECK_API FeatureFlags {
public:
    static FeatureMap LocalCapabilities();
    static FeatureMap Intersect(const FeatureMap& local, const FeatureMap& remote);
    static bool Supports(const FeatureMap& negotiated, const std::string& key, int32_t min_version = 1);
    static std::string ToJson(const FeatureMap& map);
};

} // namespace remotedeck
