#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

namespace brians_tablet::linux_input {

struct DockState {
    bool        keyboard = false;
    bool        display  = false;
    uint32_t    width = 0, height = 0; // the display's preferred mode
    std::string connector;             // for example "DP-1"
    bool operator==(const DockState&) const = default;
};

// Reads what is plugged in right now from sysfs. USB-C displays appear there as DP connectors.
// sysfs is a parameter so that tests can point it at a made-up tree.
[[nodiscard]] DockState scan_dock_state(const std::filesystem::path& sysfs = "/sys");

// Magnetic pins and USB-C plugs bounce. A new state counts once it has held for settle_ms.
class DockDebouncer {
public:
    explicit DockDebouncer(uint64_t settle_ms = 300) : settle_ms_(settle_ms) {}

    // True when the settled state has just changed.
    bool update(const DockState& seen, uint64_t now_ms) {
        if (seen != pending_) {
            pending_ = seen;
            since_   = now_ms;
        }
        if (pending_ == settled_ || now_ms - since_ < settle_ms_) return false;
        settled_ = pending_;
        return true;
    }
    // Takes a state as settled at once: what is already plugged in at the start.
    void assume(const DockState& s) { settled_ = pending_ = s; }
    [[nodiscard]] const DockState& state() const noexcept { return settled_; }

private:
    uint64_t  settle_ms_;
    DockState settled_{}, pending_{};
    uint64_t  since_ = 0;
};

} // namespace brians_tablet::linux_input
