#pragma once

#include "remotedeck/core/interfaces.h"
#include <cstdint>

namespace remotedeck::win {

// High-precision Win32 input injector:
//  - Multi-monitor virtual desktop absolute mapping (handles negative coordinates & mixed DPI)
//  - Relative FPS mouse injection
//  - USB HID Usage ID -> PS/2 Hardware ScanCode translation (immune to IME conflicts)
//  - Dynamic sas.dll SendSAS(FALSE) for Ctrl+Alt+Del when running with SYSTEM/uiAccess
class Win32InputInjector final : public IInputInjector {
public:
    void SetActiveDisplayRect(int32_t x, int32_t y, uint32_t w, uint32_t h) override;
    void Inject(const InputEvent& ev) override;
    void TriggerCtrlAltDel() override;

private:
    int32_t display_x_ = 0;
    int32_t display_y_ = 0;
    uint32_t display_w_ = 1920;
    uint32_t display_h_ = 1080;
};

} // namespace remotedeck::win
