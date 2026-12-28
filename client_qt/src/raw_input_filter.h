#pragma once

#include <QAbstractNativeEventFilter>
#include <QByteArray>
#include <functional>

namespace remotedeck::qt {

// Captures zero-acceleration Windows Raw Input mouse deltas (dx, dy) for 3D/FPS relative mode.
class RawInputFilter final : public QAbstractNativeEventFilter {
public:
    using RelativeMouseCallback = std::function<void(int dx, int dy)>;

    void SetRelativeModeEnabled(bool enabled, void* native_hwnd = nullptr);
    void SetRelativeMouseCallback(RelativeMouseCallback cb) { rel_cb_ = std::move(cb); }

    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    bool enabled_ = false;
    RelativeMouseCallback rel_cb_;
};

} // namespace remotedeck::qt
