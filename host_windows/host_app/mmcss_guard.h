#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <avrt.h>

namespace remotedeck::win {

// RAII Multimedia Class Scheduler Service (MMCSS) boost via avrt.dll.
// Protects capture/encode/audio/network threads from starvation under 99% GPU/CPU gaming load.
class MmcssGuard {
public:
    explicit MmcssGuard(const wchar_t* task_name = L"Pro Audio") {
        DWORD task_index = 0;
        handle_ = ::AvSetMmThreadCharacteristicsW(task_name, &task_index);
        if (handle_) {
            ::AvSetMmThreadPriority(handle_, AVRT_PRIORITY_HIGH);
        }
    }

    ~MmcssGuard() {
        if (handle_) {
            ::AvRevertMmThreadCharacteristics(handle_);
        }
    }

    MmcssGuard(const MmcssGuard&) = delete;
    MmcssGuard& operator=(const MmcssGuard&) = delete;

private:
    HANDLE handle_ = nullptr;
};

} // namespace remotedeck::win
