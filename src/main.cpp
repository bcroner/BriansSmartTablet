#include "desktop_dock_mode.hpp"
#include "image_io.hpp"
#include "stylus_touch_engine.hpp"
#include "tablet_ui.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <thread>
#include <vector>

#ifdef __linux__
#include "evdev_device.hpp"
#include "hotplug.hpp"
#include <csignal>
#include <poll.h>
#endif

using namespace brians_tablet::shell;

namespace {

// Not assert(): release builds, which CI makes, compile assert() away.
int g_failed = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "[FAIL] %s\n", what);
    ++g_failed;
}

int self_test() {
    StylusTouchEngine digitizer;
    const auto stroke = digitizer.process_sample({PointerKind::ActiveStylus, 0.5f, 0.5f, 0.75f, 30.0f, 0.0f, 1000});
    check(stroke.accepted && stroke.stroke_width_px > 10.0f, "a pressed pen draws");
    const auto palm = digitizer.process_sample({PointerKind::PalmContact, 0.6f, 0.8f, 0.9f, 0.0f, 0.0f, 1004});
    check(!palm.accepted && digitizer.rejected_palm_count() == 1, "a palm does not draw");
    digitizer.lift_stylus();
    const auto finger = digitizer.process_sample({PointerKind::FingerTouch, 0.2f, 0.3f, 0.5f, 0.0f, 0.0f, 2000});
    check(finger.accepted && digitizer.accepted_count() == 2, "a finger works again without the pen");

    ConvergenceShellManager shell;
    check(shell.profile().mode == TabletFormFactorMode::HandheldTouch, "starts handheld");
    shell.set_magnetic_keyboard_attached(true);
    check(shell.profile().mode == TabletFormFactorMode::MagneticKeyboard && shell.profile().window_decorations_enabled, "keyboard mode");
    shell.set_external_display_connected(true, 3840, 2160);
    check(shell.profile().mode == TabletFormFactorMode::UsbCExternalMonitor && shell.profile().virtual_trackpad_active, "dock mode");
    shell.set_external_display_connected(false);
    check(shell.profile().mode == TabletFormFactorMode::MagneticKeyboard, "undocking returns to the keyboard");

    TabletUi   ui(1280, 800, std::make_unique<Canvas>(1280, 800));
    const Rect v = ui.canvas_view();
    for (int i = 0; i <= 24; ++i)
        ui.pen({.x = float(v.x + v.w / 4 + i * 10), .y = float(v.y + v.h / 2), .pressure = 0.6f, .t_us = uint64_t(i) * 4167});
    ui.pen({.pressure = 0, .in_range = false, .t_us = 200000});
    const Rect ink = ui.canvas().ink_bounds();
    check(ink.w > 200 && ink.h > 4, "a pen stroke reaches the canvas");
    check(ui.canvas().undo() && ui.canvas().ink_bounds().empty(), "undo removes it");

    if (g_failed) return 1;
    std::puts("[PASS] BriansSmartTablet: pen, palm rejection, canvas and USB-C desktop convergence verified.");
    return 0;
}

// Time from a 240 Hz pen sample to finished pixels in memory. The panel and the USB or I2C link
// add their own delay, which this cannot see.
int bench() {
    using Clock = std::chrono::steady_clock;
    std::printf("%u hardware threads, 240 Hz pen, budget 4167 us per sample\n", std::thread::hardware_concurrency());
    struct Case { const char* name; int w, h; bool dock; };
    for (const Case& c : {Case{"tablet 2560x1600", 2560, 1600, false}, Case{"dock 3840x2160", 3840, 2160, true}}) {
        TabletUi ui(c.w, c.h, std::make_unique<Canvas>(2560, 1600));
        ui.hardware().set_external_display_connected(c.dock, uint32_t(c.w), uint32_t(c.h));
        ui.set_brush(2.0f);
        (void)ui.render();
        const Rect          v = ui.canvas_view();
        std::vector<double> us;
        for (int i = 0; i < 240 * 20; ++i) {
            const float a = float(i) * 0.031f;
            const auto  t0 = Clock::now();
            ui.pen({.x = float(v.x) + float(v.w) * (0.5f + 0.42f * std::sin(a)), .y = float(v.y) + float(v.h) * (0.5f + 0.42f * std::sin(a * 1.31f)),
                    .pressure = 0.5f + 0.4f * std::sin(a * 3), .tilt_x = 20, .t_us = uint64_t(i) * 4167});
            (void)ui.render();
            us.push_back(std::chrono::duration<double, std::micro>(Clock::now() - t0).count());
        }
        std::sort(us.begin(), us.end());
        const auto t0 = Clock::now();
        ui.relayout();
        (void)ui.render();
        const double full = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        std::printf("%-18s sample to pixels: median %.0f us, 99%% %.0f us, worst %.0f us; whole screen %.1f ms\n", c.name, us[us.size() / 2],
                    us[us.size() * 99 / 100], us.back(), full);
    }
    return 0;
}

void draw(TabletUi& ui, uint64_t& t, Color color, float brush, std::initializer_list<std::pair<float, float>> pts, float p0, float p1, float tilt = 0) {
    ui.set_color(color);
    ui.set_brush(brush);
    const std::vector<std::pair<float, float>> k(pts);
    const int steps = 26, n = int(k.size() - 1) * steps;
    float     x = 0, y = 0;
    for (int i = 0; i <= n; ++i) {
        // Catmull-Rom through the points, in canvas coordinates.
        const int   s = std::min(i / steps, int(k.size()) - 2);
        const float u = float(i - s * steps) / float(steps);
        const auto  P = [&](int j) { return k[size_t(std::clamp(j, 0, int(k.size()) - 1))]; };
        const auto  f = [&](float a, float b, float c, float d) { return 0.5f * (2 * b + (c - a) * u + (2 * a - 5 * b + 4 * c - d) * u * u + (3 * b - a - 3 * c + d) * u * u * u); };
        ui.to_screen(f(P(s - 1).first, P(s).first, P(s + 1).first, P(s + 2).first), f(P(s - 1).second, P(s).second, P(s + 1).second, P(s + 2).second), x, y);
        ui.pen({.x = x, .y = y, .pressure = p0 + (p1 - p0) * float(i) / float(n), .tilt_x = tilt, .t_us = t += 4167});
    }
    ui.pen({.x = x, .y = y, .pressure = 0, .t_us = t += 4167});
    ui.pen({.x = x, .y = y, .in_range = false, .t_us = t += 200000});
}

int demo(const std::filesystem::path& out) {
    TabletUi ui(1600, 1000, std::make_unique<Canvas>(2560, 1600));
    uint64_t t = 0;
    // A lighthouse at dusk.
    ui.set_color({255, 255, 255});
    draw(ui, t, {246, 205, 150}, 8, {{60, 1000}, {700, 985}, {1400, 1000}, {2500, 990}}, 0.9f, 0.9f, 60);
    draw(ui, t, {240, 150, 110}, 8, {{60, 820}, {900, 800}, {1700, 815}, {2500, 805}}, 0.7f, 0.5f, 60);
    draw(ui, t, {243, 196, 48}, 8, {{640, 640}, {650, 646}, {660, 640}}, 1, 1, 60);
    draw(ui, t, {38, 90, 150}, 8, {{40, 1180}, {600, 1160}, {1200, 1190}, {1900, 1165}, {2520, 1185}}, 1, 1, 60);
    draw(ui, t, {30, 74, 128}, 8, {{40, 1360}, {700, 1380}, {1300, 1350}, {2000, 1385}, {2520, 1360}}, 1, 1, 60);
    draw(ui, t, {24, 58, 104}, 8, {{40, 1520}, {800, 1500}, {1700, 1530}, {2520, 1510}}, 1, 1, 60);
    ui.canvas().add_layer("Lighthouse");
    draw(ui, t, {70, 62, 66}, 8, {{1500, 1190}, {1700, 1130}, {1950, 1120}, {2200, 1190}}, 0.8f, 0.9f, 50);
    draw(ui, t, {70, 62, 66}, 8, {{1480, 1250}, {1850, 1200}, {2240, 1250}}, 0.9f, 0.9f, 50);
    draw(ui, t, {245, 243, 238}, 6, {{1850, 1090}, {1850, 520}}, 1.0f, 0.62f, 40);
    draw(ui, t, {214, 48, 49}, 3.2f, {{1762, 960}, {1850, 975}, {1938, 960}}, 0.9f, 0.9f, 20);
    draw(ui, t, {214, 48, 49}, 3.2f, {{1774, 760}, {1850, 773}, {1926, 760}}, 0.9f, 0.9f, 20);
    draw(ui, t, {24, 28, 36}, 1.6f, {{1770, 470}, {1850, 478}, {1930, 470}}, 0.8f, 0.8f);
    draw(ui, t, {243, 196, 48}, 5, {{1850, 415}, {1850, 440}}, 0.8f, 0.8f);
    draw(ui, t, {24, 28, 36}, 2, {{1780, 370}, {1850, 320}, {1920, 370}}, 0.7f, 0.7f);
    ui.canvas().add_layer("Ink");
    for (int i = 0; i < 4; ++i) {
        const float x = 420 + float(i) * 170, y = 380 + float(i % 2) * 90;
        draw(ui, t, {24, 28, 36}, 0.7f, {{x - 60, y - 20}, {x - 24, y - 34}, {x, y}, {x + 26, y - 36}, {x + 62, y - 18}}, 0.15f, 0.55f);
    }
    for (int i = 0; i < 6; ++i) {
        const float x = 180 + float(i) * 260, y = 1290 + float(i % 3) * 70;
        draw(ui, t, {210, 226, 240}, 0.8f, {{x, y}, {x + 50, y - 16}, {x + 100, y}, {x + 150, y - 14}}, 0.2f, 0.4f);
    }
    ui.set_color({24, 28, 36});
    ui.set_brush(1);

    int        bad  = 0;
    const auto shot = [&](const char* name) {
        (void)ui.render();
        const Surface& s = ui.surface();
        const auto*    p = reinterpret_cast<const uint8_t*>(s.data());
        if (!write_file_atomic(out / name, encode_png({p, size_t(s.width()) * size_t(s.height()) * 4}, s.width(), s.height()))) {
            std::fprintf(stderr, "could not write %s\n", (out / name).string().c_str());
            bad = 1;
        }
    };
    shot("handheld.png");
    ui.hardware().set_magnetic_keyboard_attached(true);
    shot("keyboard.png");
    ui.resize(1920, 1080);
    ui.hardware().set_external_display_connected(true, 1920, 1080, 60);
    shot("desktop.png");
    if (!bad) std::printf("wrote handheld.png, keyboard.png and desktop.png to %s\n", out.string().c_str());
    return bad;
}

#ifdef __linux__
volatile std::sig_atomic_t g_stop = 0;

int monitor() {
    using namespace brians_tablet::linux_input;
    struct Print : InputSink {
        StylusTouchEngine engine;
        void on_pen(const PenReport& p) override {
            const auto o = engine.process_sample({PointerKind::ActiveStylus, p.x, p.y, p.pressure, p.tilt_x, p.tilt_y, p.t_us});
            std::printf("pen   %.4f %.4f  pressure %4d/4095  tilt %+3.0f %+3.0f  %s%s\n", double(p.x), double(p.y),
                        int(std::lround(StylusTouchEngine::quantize_pressure(p.pressure) * 4095)), double(p.tilt_x), double(p.tilt_y),
                        !p.in_range ? "gone" : o.accepted ? "ink" : "hover", p.eraser ? " (eraser)" : "");
            if (!p.in_range) engine.lift_stylus();
            engine.drain_retracted([](int32_t id) { std::printf("touch %d taken back: it was a palm\n", id); });
        }
        void on_touch(const TouchReport& t) override {
            if (t.phase == Phase::Up) {
                engine.release_contact(t.id);
                std::printf("touch %d up\n", t.id);
                return;
            }
            const auto o = engine.process_sample({t.firmware_palm ? PointerKind::PalmContact : PointerKind::FingerTouch, t.x, t.y, 0.5f, 0, 0, t.t_us, t.id, t.major_mm, t.minor_mm});
            std::printf("touch %d %.4f %.4f  %.1f x %.1f mm  %s\n", t.id, double(t.x), double(t.y), double(t.major_mm), double(t.minor_mm), o.accepted ? "finger" : "palm, ignored");
            engine.drain_retracted([](int32_t id) { std::printf("touch %d taken back: it was a palm\n", id); });
        }
    } sink;
    const DockState d = scan_dock_state();
    std::printf("keyboard: %s\nexternal display: %s\n", d.keyboard ? "yes" : "no",
                d.display ? (d.connector + " " + std::to_string(d.width) + "x" + std::to_string(d.height)).c_str() : "no");
    auto devices = EvdevDevice::open_all();
    if (devices.empty()) {
        std::puts("No pen or touch screen that this user may read. On most systems: sudo usermod -aG input $USER, then log in again.");
        return 1;
    }
    for (const auto& dev : devices) std::printf("%s: %s\n", dev->is_pen() ? "pen" : "touch", dev->name().c_str());
    std::puts("Ctrl+C stops.");
    std::signal(SIGINT, [](int) { g_stop = 1; });
    while (!g_stop && !devices.empty()) {
        std::vector<pollfd> fds;
        for (const auto& dev : devices) fds.push_back({dev->fd(), POLLIN, 0});
        if (::poll(fds.data(), nfds_t(fds.size()), 500) <= 0) continue;
        std::erase_if(devices, [&](auto& dev) { return !dev->poll(sink); });
        std::fflush(stdout);
    }
    return 0;
}
#endif

int usage(int code) {
    std::fputs("brians_smarttablet --self-test    quick check of every part\n"
               "brians_smarttablet --bench        time from pen sample to pixels on this computer\n"
               "brians_smarttablet --demo DIR     draw a picture and save a screenshot of each mode\n"
#ifdef __linux__
               "brians_smarttablet --monitor      show live pen, touch and dock events\n"
#endif
               "The tablet itself is brians_smarttablet_app.\n",
               code ? stderr : stdout);
    return code;
}

} // namespace

int main(int argc, char** argv) {
    const std::string_view cmd = argc > 1 ? argv[1] : "--help";
    if (cmd == "--self-test") return self_test();
    if (cmd == "--bench") return bench();
    if (cmd == "--demo" && argc == 3) return demo(argv[2]);
#ifdef __linux__
    if (cmd == "--monitor") return monitor();
#endif
    return usage(cmd == "--help" ? 0 : 2);
}
