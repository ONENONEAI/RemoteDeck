#pragma once

#include <atomic>
#include <thread>

namespace remotedeck::win {

// Lightweight privacy veil window covering the entire physical virtual desktop.
// Sets WDA_EXCLUDEFROMCAPTURE so WGC / capture pipelines can exclude the privacy cover
// while physical onlookers only see a dark privacy shield.
// Always preserves Ctrl+Alt+Del local emergency escape.
class PrivacyScreenOverlay {
public:
    PrivacyScreenOverlay() = default;
    ~PrivacyScreenOverlay();

    bool Enable(bool block_local_input = false);
    void Disable();
    bool IsEnabled() const { return active_.load(std::memory_order_acquire); }

private:
    void WindowThread(bool block_local_input);

    std::atomic<bool> active_{false};
    std::atomic<unsigned long> thread_id_{0};
    std::thread ui_thread_;
};

} // namespace remotedeck::win
