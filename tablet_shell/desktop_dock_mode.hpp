#pragma once
#include <cstdint>
#include <string_view>

namespace brians_tablet::shell {

enum class TabletFormFactorMode : uint8_t {
    HandheldTouch,      // Full-screen touch & stylus canvas
    MagneticKeyboard,   // Split-screen productivity + trackpad cursor
    UsbCExternalMonitor // Full multi-window desktop convergence (BriansLinux / BriansTriadOS)
};

struct DisplayProfile {
    TabletFormFactorMode mode;
    uint32_t             width_px;
    uint32_t             height_px;
    uint32_t             refresh_hz;
    bool                 window_decorations_enabled;
    bool                 virtual_trackpad_active;
};

// Manages seamless switching between Handheld Tablet, Magnetic Keyboard, and USB-C Desktop Dock modes
class ConvergenceShellManager {
public:
    ConvergenceShellManager() noexcept = default;

    void set_magnetic_keyboard_attached(bool attached) noexcept {
        keyboard_attached_ = attached;
        recompute_profile();
    }

    void set_external_display_connected(bool connected, uint32_t ext_w = 3840, uint32_t ext_h = 2160) noexcept {
        external_display_ = connected;
        ext_w_ = ext_w;
        ext_h_ = ext_h;
        recompute_profile();
    }

    [[nodiscard]] const DisplayProfile& profile() const noexcept { return profile_; }

private:
    void recompute_profile() noexcept {
        if (external_display_) {
            profile_ = DisplayProfile{
                .mode                       = TabletFormFactorMode::UsbCExternalMonitor,
                .width_px                   = ext_w_,
                .height_px                  = ext_h_,
                .refresh_hz                 = 120,
                .window_decorations_enabled = true,
                .virtual_trackpad_active    = true
            };
        } else if (keyboard_attached_) {
            profile_ = DisplayProfile{
                .mode                       = TabletFormFactorMode::MagneticKeyboard,
                .width_px                   = 2560,
                .height_px                  = 1600,
                .refresh_hz                 = 120,
                .window_decorations_enabled = true,
                .virtual_trackpad_active    = false
            };
        } else {
            profile_ = DisplayProfile{
                .mode                       = TabletFormFactorMode::HandheldTouch,
                .width_px                   = 2560,
                .height_px                  = 1600,
                .refresh_hz                 = 120,
                .window_decorations_enabled = false,
                .virtual_trackpad_active    = false
            };
        }
    }

    bool           keyboard_attached_ = false;
    bool           external_display_  = false;
    uint32_t       ext_w_             = 3840;
    uint32_t       ext_h_             = 2160;
    DisplayProfile profile_{TabletFormFactorMode::HandheldTouch, 2560, 1600, 120, false, false};
};

} // namespace brians_tablet::shell
