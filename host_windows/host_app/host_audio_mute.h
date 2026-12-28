#pragma once

namespace remotedeck::win {

// Inspired by OpenUU: safely mutes host physical speakers while a remote session is active,
// and guarantees restoring the user's exact prior mute state on disconnect or exit.
class HostAudioMuteGuard {
public:
    ~HostAudioMuteGuard();

    bool SetSessionMuted(bool mute);
    void RestoreIfApplied();
    bool IsSessionMuted() const { return applied_mute_; }

private:
    bool applied_mute_ = false;
    bool original_muted_ = false;
};

} // namespace remotedeck::win
