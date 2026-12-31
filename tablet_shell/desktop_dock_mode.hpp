#pragma once
#include <cstdint>
#include <functional>
#include <utility>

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
    bool                 virtual_trackpad_active; // the tablet's own panel is pen surface and trackpad

    bool operator==(const DisplayProfile&) const = default;
};

// Switches between Handheld Tablet, Magnetic Keyboard, and USB-C Desktop Dock modes.
// An external display wins over the keyboard; unplugging it returns to whatever is still attached.
class ConvergenceShellManager {
public:
    using Listener = std::function<void(const DisplayProfile& before, const DisplayProfile& now)>;

    static constexpr DisplayProfile kHandheld{TabletFormFactorMode::HandheldTouch, 2560, 1600, 120, false, false};

    void set_magnetic_keyboard_attached(bool attached) {
        keyboard_attached_ = attached;
        recompute_profile();
    }

    // A display that is plugged in but has not reported a mode yet (0 x 0) does not count.
    void set_external_display_connected(bool connected, uint32_t ext_w = 3840, uint32_t ext_h = 2160,
                                        uint32_t ext_hz = 120) {
        external_display_ = connected && ext_w > 0 && ext_h > 0;
        ext_w_  = ext_w;
        ext_h_  = ext_h;
        ext_hz_ = ext_hz > 0 ? ext_hz : 60;
        recompute_profile();
    }

    // Called only when the profile really changes.
    void on_change(Listener listener) { listener_ = std::move(listener); }

    [[nodiscard]] const DisplayProfile& profile() const noexcept { return profile_; }

private:
    void recompute_profile() {
        DisplayProfile next = kHandheld;
        if (external_display_) {
            next = {TabletFormFactorMode::UsbCExternalMonitor, ext_w_, ext_h_, ext_hz_, true, true};
        } else if (keyboard_attached_) {
            next.mode                       = TabletFormFactorMode::MagneticKeyboard;
            next.window_decorations_enabled = true;
        }
        if (next == profile_) return;
        const DisplayProfile before = std::exchange(profile_, next);
        if (listener_) listener_(before, profile_);
    }

    bool           keyboard_attached_ = false;
    bool           external_display_  = false;
    uint32_t       ext_w_             = 3840;
    uint32_t       ext_h_             = 2160;
    uint32_t       ext_hz_            = 120;
    DisplayProfile profile_           = kHandheld;
    Listener       listener_;
};

} // namespace brians_tablet::shell
