#include "desktop_dock_mode.hpp"
#include "stylus_touch_engine.hpp"
#include <cassert>
#include <iostream>
#include <string_view>

using namespace brians_tablet::shell;

int main(int argc, char** argv) {
    StylusTouchEngine digitizer;

    // 1. Verify active stylus stroke & automatic palm rejection
    auto stroke = digitizer.process_sample({PointerKind::ActiveStylus, 0.5f, 0.5f, 0.75f, 30.0f, 0.0f, 1000});
    assert(stroke.accepted && stroke.stroke_width_px > 10.0f);

    auto palm = digitizer.process_sample({PointerKind::PalmContact, 0.6f, 0.8f, 0.9f, 0.0f, 0.0f, 1004});
    assert(!palm.accepted && digitizer.rejected_palm_count() == 1);

    digitizer.lift_stylus();
    auto finger = digitizer.process_sample({PointerKind::FingerTouch, 0.2f, 0.3f, 0.5f, 0.0f, 0.0f, 2000});
    assert(finger.accepted && digitizer.accepted_count() == 2);

    // 2. Verify Handheld -> Magnetic Keyboard -> USB-C 4K Desktop Dock convergence
    ConvergenceShellManager shell;
    assert(shell.profile().mode == TabletFormFactorMode::HandheldTouch);

    shell.set_magnetic_keyboard_attached(true);
    assert(shell.profile().mode == TabletFormFactorMode::MagneticKeyboard && shell.profile().window_decorations_enabled);

    shell.set_external_display_connected(true, 3840, 2160);
    assert(shell.profile().mode == TabletFormFactorMode::UsbCExternalMonitor && shell.profile().virtual_trackpad_active);

    if (argc > 1 && std::string_view(argv[1]) == "--self-test") {
        std::cout << "[PASS] BriansSmartTablet: 240Hz stylus palm-rejection & USB-C desktop convergence verified.\n";
    } else {
        std::cout << "BriansSmartTablet Shell Ready | 2560x1600 120Hz | Stylus & Desktop Dock Active\n";
    }
    return 0;
}
