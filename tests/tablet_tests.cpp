#include "canvas.hpp"
#include "evdev_decoder.hpp"
#include "hotplug.hpp"
#include "image_io.hpp"
#include "local_http.hpp"
#include "session.hpp"
#include "stroke_filter.hpp"
#include "stylus_touch_engine.hpp"
#include "tablet_ui.hpp"
#include "window_manager.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace brians_tablet::shell;
using namespace brians_tablet::linux_input;
namespace fs = std::filesystem;

namespace {

int g_failed = 0, g_checks = 0;
#define CHECK(x)                                                              \
    do {                                                                      \
        ++g_checks;                                                           \
        if (!(x)) {                                                           \
            ++g_failed;                                                       \
            std::printf("  FAILED %s:%d  %s\n", __FILE__, __LINE__, #x);      \
        }                                                                     \
    } while (0)

struct TempDir {
    fs::path p = fs::temp_directory_path() / ("tablet-test-" + std::to_string(std::random_device{}()));
    TempDir() { fs::create_directories(p); }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(p, ec);
    }
};
void put(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

DigitizerSample finger(int32_t id, float major = 8, float minor = 8) {
    return {PointerKind::FingerTouch, 0.5f, 0.5f, 0.5f, 0, 0, 0, id, major, minor};
}
DigitizerSample stylus(float p) { return {PointerKind::ActiveStylus, 0.5f, 0.5f, p, 0, 0, 0}; }

// --- pen and palm ---

void test_engine() {
    StylusTouchEngine e;
    CHECK(!e.process_sample(stylus(0)).accepted); // hovering leaves no ink
    CHECK(e.stylus_in_range());
    CHECK(!e.process_sample(finger(1)).accepted); // but blocks the hand
    e.lift_stylus();
    CHECK(!e.process_sample(finger(1)).accepted); // the resting hand stays blocked
    CHECK(e.process_sample(finger(2)).accepted);  // a new finger works at once
    e.release_contact(1);
    CHECK(e.process_sample(finger(1)).accepted); // and so does a reused id

    CHECK(e.process_sample(stylus(1)).stroke_width_px > e.process_sample(stylus(0.2f)).stroke_width_px);
    auto tilted   = stylus(0.5f);
    tilted.tilt_x_deg = 60;
    CHECK(e.process_sample(tilted).stroke_width_px > 2 * e.process_sample(stylus(0.5f)).stroke_width_px);
    CHECK(!e.process_sample(stylus(std::nanf(""))).accepted);
    CHECK(StylusTouchEngine::quantize_pressure(2.0f) == 1.0f);
    int   levels = 0;
    float last   = -1;
    for (int i = 0; i <= 100000; ++i) {
        const float q = StylusTouchEngine::quantize_pressure(float(i) / 100000);
        levels += q != last;
        last = q;
    }
    CHECK(levels == 4096);
}

void test_palm() {
    StylusTouchEngine e;
    std::vector<int>  back;
    const auto        drain = [&] { back.clear(); e.drain_retracted([&](int32_t id) { back.push_back(id); }); };
    CHECK(e.process_sample(finger(1, 17, 13)).accepted);  // a thumb
    CHECK(!e.process_sample(finger(2, 40, 22)).accepted); // a palm
    CHECK(!e.process_sample(finger(3, 20, 18)).accepted); // round and too big
    drain();
    CHECK(back.empty()); // neither had done anything
    CHECK(!e.process_sample(finger(1, 30, 20)).accepted); // the thumb rolls into a palm
    drain();
    CHECK(back == std::vector<int>{1});
    CHECK(!e.process_sample(finger(1, 8, 8)).accepted); // lifting off, it looks small again
    drain();
    CHECK(back.empty()); // reported once only
    e.process_sample(finger(5));
    e.process_sample(finger(6));
    e.process_sample(stylus(0)); // the pen arrives after the hand
    drain();
    CHECK((back == std::vector<int>{5, 6}));
    // More contacts than anyone has fingers.
    StylusTouchEngine many;
    int               ok = 0;
    for (int i = 0; i < 40; ++i) ok += many.process_sample(finger(i)).accepted;
    CHECK(ok == StylusTouchEngine::kMaxContacts);
    many.release_all_contacts();
    CHECK(many.process_sample(finger(99)).accepted);
}

// --- ink ---

std::vector<InkPoint> run_filter(double hz, double seconds, const std::function<InkPoint(double)>& path) {
    std::vector<InkPoint> out;
    const auto            emit = [&](const InkPoint& p) { out.push_back(p); };
    StrokeFilter          f;
    f.begin(path(0), 0, emit);
    for (int i = 1; double(i) / hz <= seconds; ++i) f.add(path(double(i) / hz), uint64_t(double(i) * 1e6 / hz + 0.5), emit);
    f.end(emit);
    return out;
}

void test_filter() {
    const auto line = [](double t) { return InkPoint{float(t * 800), 100, 5, 1}; };
    for (const double hz : {60.0, 133.0, 240.0, 1000.0}) {
        const auto pts = run_filter(hz, 1.0, line);
        CHECK(std::abs(int(pts.size()) - 242) <= 2); // always 240 points a second
        CHECK(std::fabs(pts.back().x - 800) < 14.0f); // and it ends where the pen did
        for (size_t i = 1; i < pts.size(); ++i) CHECK(pts[i].x >= pts[i - 1].x - 1e-3f);
    }
    // Tremor on a slow line shrinks.
    std::mt19937                    rng(7);
    std::normal_distribution<float> noise(0, 1.0f);
    const auto shaky = run_filter(240, 2, [&](double t) { return InkPoint{float(t * 30), noise(rng), 5, 1}; });
    double     sum   = 0;
    for (const auto& p : shaky) sum += double(p.y) * double(p.y);
    CHECK(std::sqrt(sum / double(shaky.size())) < 0.6);
    // A fast circle from a slow 60 Hz device stays a circle and not a polygon.
    const auto ring = run_filter(60, 1, [](double t) { return InkPoint{float(500 + 300 * std::cos(t * 9)), float(500 + 300 * std::sin(t * 9)), 5, 1}; });
    for (size_t i = 60; i + 2 < ring.size(); ++i) CHECK(std::fabs(std::hypot(ring[i].x - 500, ring[i].y - 500) - 300) < 12);

    StrokeFilter f;
    int          n    = 0;
    const auto   emit = [&](const InkPoint&) { ++n; };
    f.begin({0, 0, 5, 1}, 1000, emit);
    f.add({10, 0, 5, 1}, 1000, emit); // same time
    f.add({10, 0, 5, 1}, 500, emit);  // back in time
    CHECK(n == 1);
    f.add({10, 0, 5, 1}, 60000000, emit); // held still for a minute
    CHECK(n < 40);
    // Prediction looks ahead, but never far.
    StrokeFilter g;
    g.begin({0, 0, 5, 1}, 0, emit);
    for (int i = 1; i <= 100; ++i) g.add({float(i) * 4, 0, 5, 1}, uint64_t(i) * 4167, emit);
    CHECK(g.predict(8).x > 403 && g.predict(8).x < 412);
    CHECK(g.predict(1e9f).x == g.predict(24).x);
}

uint8_t alpha_at(Canvas& c, int x, int y) { return c.flatten({x, y, 1, 1}, false)[3]; }

void test_canvas() {
    Canvas c(1000, 700);
    CHECK(c.begin_stroke({200, 10, 20}, false));
    CHECK(!c.begin_stroke({0, 0, 0}, false)); // one at a time
    c.stroke_to({100, 100, 20, 0.5f});
    c.stroke_to({600, 400, 20, 0.5f}); // over several tiles
    c.stroke_to({100, 100, 20, 0.5f}); // and back over itself
    c.end_stroke();
    CHECK(alpha_at(c, 350, 250) == 128); // not darker for it
    CHECK(alpha_at(c, 350, 300) == 0);
    const auto px = c.flatten({350, 250, 1, 1}, false);
    CHECK(px[0] >= 198 && px[0] <= 202 && px[1] >= 8 && px[1] <= 12);
    const auto paper = c.flatten({350, 250, 1, 1}, true);
    CHECK(paper[3] == 255 && paper[0] > 220 && paper[1] > 125 && paper[1] < 140);

    // No seam where tiles meet.
    Canvas s(600, 100);
    s.begin_stroke({0, 0, 0}, false);
    s.stroke_to({20, 50, 10, 1});
    s.stroke_to({580, 50, 10, 1});
    s.end_stroke();
    for (int x = 20; x < 580; ++x) CHECK(alpha_at(s, x, 50) == 255);

    const auto one = c.flatten({0, 0, 1000, 700}, false);
    c.begin_stroke({0, 0, 0}, true);
    c.stroke_to({350, 250, 60, 1});
    CHECK(alpha_at(c, 350, 250) == 0);
    CHECK(!c.cancel_stroke().empty());
    CHECK(c.flatten({0, 0, 1000, 700}, false) == one); // exactly as before
    c.begin_stroke({0, 0, 0}, true);
    c.stroke_to({350, 250, 60, 1});
    c.end_stroke();
    const auto two = c.flatten({0, 0, 1000, 700}, false);
    CHECK(two != one);
    CHECK(c.undo() && c.flatten({0, 0, 1000, 700}, false) == one);
    CHECK(c.redo() && c.flatten({0, 0, 1000, 700}, false) == two);
    CHECK(c.undo() && c.undo() && !c.undo());
    CHECK(c.ink_bounds().empty());

    // Points far away, absurd or not numbers.
    c.begin_stroke({0, 0, 0}, false);
    c.stroke_to({-1e9f, -1e9f, 10, 1});
    c.stroke_to({1e9f, 1e9f, 10, 1});
    c.stroke_to({std::numeric_limits<float>::infinity(), 0, 10, 1});
    c.stroke_to({std::nanf(""), 0, 10, 1});
    c.stroke_to({5, 5, -4, 3});
    c.end_stroke();
}

void dot(Canvas& c, float x, float y, Color col) {
    c.begin_stroke(col, false);
    c.stroke_to({x, y, 30, 1});
    c.end_stroke();
}

void test_layers() {
    Canvas    c(400, 300);
    const int a = c.active_layer();
    dot(c, 100, 100, {255, 0, 0});
    const int b = c.add_layer("Top");
    CHECK(c.active_layer() == b);
    dot(c, 100, 100, {0, 0, 255});
    const auto at = [&] { return c.flatten({100, 100, 1, 1}, true); };
    CHECK(at()[2] == 255 && at()[0] == 0);
    c.set_layer_opacity(b, 0.5f);
    CHECK(at()[0] > 120 && at()[0] < 135 && at()[2] > 120 && at()[2] < 135);
    c.set_layer_opacity(b, 1);
    CHECK(c.move_layer(b, -1) && at()[0] == 255 && at()[2] == 0);
    CHECK(!c.move_layer(b, -1));
    c.move_layer(b, 1);
    c.set_layer_visible(b, false);
    CHECK(at()[0] == 255);
    CHECK(!c.begin_stroke({0, 0, 0}, false)); // nobody can see what they would draw
    c.set_layer_visible(b, true);
    CHECK(c.remove_layer(b) && c.active_layer() == a && at()[0] == 255);
    CHECK(!c.remove_layer(a)); // the last one stays
    CHECK(c.undo() && at()[2] == 255 && c.layers().size() == 2 && c.layers()[1].name == "Top");
    CHECK(c.redo() && c.layers().size() == 1);
    CHECK(c.undo());
    CHECK(c.undo() && at()[0] == 255); // the blue dot
    CHECK(c.undo() && c.layers().size() == 1); // the layer
    CHECK(c.redo() && c.redo() && at()[2] == 255);
    CHECK(c.clear_layer(b) && at()[0] == 255 && !c.clear_layer(b) && c.undo() && at()[2] == 255);
    for (int i = 0; i < 100; ++i) c.add_layer();
    CHECK(c.layers().size() == size_t(Canvas::kMaxLayers) && c.add_layer() == 0);

    // Random edits, all undone, all redone.
    std::mt19937 rng(3);
    Canvas       r(700, 500);
    const auto   all  = [&] { return r.flatten({0, 0, 700, 500}, false); };
    const auto   zero = all();
    int          steps = 0;
    for (int i = 0; i < 200; ++i) {
        const auto ls = r.layers();
        switch (rng() % 6) {
        case 0: steps += r.add_layer() != 0; break;
        case 1: steps += r.remove_layer(ls[rng() % ls.size()].id); break;
        case 2: steps += r.clear_layer(ls[rng() % ls.size()].id); break;
        case 3: r.set_active_layer(ls[rng() % ls.size()].id); break;
        default: dot(r, float(rng() % 700), float(rng() % 500), {uint8_t(rng()), uint8_t(rng()), 9}); ++steps;
        }
    }
    const auto end = all();
    int        n   = 0;
    while (r.undo()) ++n;
    CHECK(n == steps && all() == zero && r.layers().size() == 1);
    while (r.redo()) --n;
    CHECK(n == 0 && all() == end);
    // The memory limit forgets old steps, not new ones.
    r.set_undo_budget(3 * sizeof(Canvas::Tile));
    CHECK(r.can_undo());
    n = 0;
    while (r.undo()) ++n;
    CHECK(n < steps);
}

void test_files() {
    CHECK(crc32({reinterpret_cast<const uint8_t*>("123456789"), 9}) == 0xCBF43926u);
    Canvas c(900, 600);
    dot(c, 100, 100, {250, 100, 0});
    c.add_layer("Second");
    dot(c, 700, 500, {0, 100, 250});
    c.set_layer_opacity(c.active_layer(), 0.5f);
    const auto data = c.serialize();
    auto       d    = Canvas::deserialize(data);
    CHECK(d && d->flatten({0, 0, 900, 600}, false) == c.flatten({0, 0, 900, 600}, false));
    CHECK(d && d->layers().size() == 2 && d->layers()[1].name == "Second" && d->active_layer() == d->layers()[1].id);

    // Damaged files: never a crash, never a wrong drawing.
    std::mt19937 rng(11);
    for (size_t n = 0; n < data.size(); n += 1 + data.size() / 300) CHECK(!Canvas::deserialize({data.data(), n}));
    for (int i = 0; i < 300; ++i) {
        auto bad = data;
        bad[rng() % bad.size()] ^= uint8_t(1 + rng() % 255);
        CHECK(!Canvas::deserialize(bad));
        // The same with a matching checksum: has to survive, whatever it returns.
        const uint32_t crc = crc32({bad.data(), bad.size() - 4});
        for (size_t k = 0; k < 4; ++k) bad[bad.size() - 4 + k] = uint8_t(crc >> (8 * k));
        if (auto x = Canvas::deserialize(bad)) (void)x->ink_bounds();
    }

    TempDir t;
    {
        Session     s(t.p);
        std::string note;
        auto        k = s.load(320, 200, note);
        CHECK(k->width() == 320 && note.empty() && s.save(*k) && !fs::exists(t.p / "canvas.btab"));
        dot(*k, 50, 50, {1, 2, 3});
        CHECK(s.save(*k) && fs::exists(t.p / "canvas.btab") && !fs::exists(t.p / "canvas.btab.part"));
        const auto a = s.export_png(*k), b = s.export_png(*k);
        CHECK(fs::exists(a) && fs::exists(b) && a != b); // two in one second
        Canvas empty(10, 10);
        CHECK(s.make_model(empty) == "Draw something first");
    }
    {
        Session     s(t.p);
        std::string note;
        CHECK(s.load(320, 200, note)->ink_bounds().w >= 30);
        put(t.p / "canvas.btab", "garbage");
        CHECK(s.load(320, 200, note)->ink_bounds().empty() && !note.empty());
        CHECK(fs::exists(t.p / "canvas-unreadable.btab") && !fs::exists(t.p / "canvas.btab"));
    }
    put(t.p / "file", "x");
    CHECK(!write_file_atomic(t.p / "file" / "below", {})); // no such folder possible

    CHECK(asset_request_json("/a/q\"b.png", "/a/m.glb").find("\"output_path\":\"") != std::string::npos);
    CHECK(json_escape("a\"b\\c\n") == "a\\\"b\\\\c\\u000a");
}

// --- windows ---

void test_windows() {
    ConvergenceShellManager m;
    int                     calls = 0;
    m.on_change([&](const DisplayProfile& a, const DisplayProfile& b) { ++calls; CHECK(!(a == b)); });
    m.set_external_display_connected(true, 0, 0); // plugged in, no mode yet
    CHECK(m.profile().mode == TabletFormFactorMode::HandheldTouch && calls == 0);
    m.set_external_display_connected(true, 3840, 2160, 60);
    CHECK(m.profile().refresh_hz == 60 && calls == 1);
    CHECK(m.profile().width_px == 3840 && m.profile().height_px == 2160);
    m.set_magnetic_keyboard_attached(true); // the dock still wins, nothing changes
    CHECK(m.profile().mode == TabletFormFactorMode::UsbCExternalMonitor && calls == 1);
    m.set_external_display_connected(false);
    CHECK(m.profile().mode == TabletFormFactorMode::MagneticKeyboard && m.profile().width_px == 2560 && calls == 2);

    WindowManager w;
    const int     a = w.open("A", 0.1f, 0.1f, 0.5f, 0.5f), b = w.open("B", 0.4f, 0.4f, 0.5f, 0.5f), c = w.open("C", 0, 0, 1, 1);
    const Rect    hd{0, 0, 1920, 1000}, uhd{0, 0, 3840, 2000};
    using M = TabletFormFactorMode;
    auto l = w.layout(M::HandheldTouch, hd, 30);
    CHECK(l.size() == 1 && l[0].id == c && l[0].content == hd && !l[0].decorated);
    w.focus(a);
    l = w.layout(M::MagneticKeyboard, hd, 30);
    CHECK(l.size() == 2 && l[0].id == a && l[1].id == c && l[0].focused);
    CHECK(l[0].frame.right() == l[1].frame.x && l[1].frame.right() == 1920);
    w.focus(c);
    CHECK(w.layout(M::MagneticKeyboard, hd, 30)[0].id == a); // sides do not swap
    l = w.layout(M::UsbCExternalMonitor, hd, 30);
    CHECK(l.size() == 3 && l[2].id == c && l[0].id == b);
    w.set_frame(b, {100, 200, 600, 400}, hd);
    CHECK(w.layout(M::UsbCExternalMonitor, hd, 30)[0].frame == (Rect{100, 200, 600, 400}));
    CHECK(w.layout(M::UsbCExternalMonitor, uhd, 30)[0].frame == (Rect{200, 400, 1200, 800})); // same place, bigger monitor
    (void)w.layout(M::HandheldTouch, hd, 30);
    CHECK(w.layout(M::UsbCExternalMonitor, hd, 30)[0].frame == (Rect{100, 200, 600, 400})); // survives undocking
    w.snap(b, Snap::Left);
    CHECK(w.layout(M::UsbCExternalMonitor, hd, 30)[0].frame == (Rect{0, 0, 960, 1000}));
    w.snap(b, Snap::None);
    CHECK(w.layout(M::UsbCExternalMonitor, hd, 30)[0].frame == (Rect{100, 200, 600, 400}));
    w.set_frame(b, {5000, -900, 600, 400}, hd); // thrown off the screen
    const Rect f = w.layout(M::UsbCExternalMonitor, hd, 30)[0].frame;
    CHECK(f.x < 1920 && f.y >= 0);
    w.minimize(c);
    CHECK(w.focused() == a);
    w.focus(c);
    CHECK(w.focused() == c && !w.minimized(c));
    w.close(a);
    w.close(b);
    w.close(c);
    CHECK(w.layout(M::MagneticKeyboard, hd, 30).empty() && w.focused() == 0);
}

// --- Linux input ---

struct Log : InputSink {
    std::vector<PenReport>   pens;
    std::vector<TouchReport> touches;
    void on_pen(const PenReport& p) override { pens.push_back(p); }
    void on_touch(const TouchReport& t) override { touches.push_back(t); }
};

void test_evdev() {
    EvdevDecoder::Axes ax;
    ax.x = {0, 20000, 100}, ax.y = {0, 10000, 100}, ax.pressure = {0, 4095, 0};
    ax.tilt_x = {-3142, 3142, 3000}, ax.tilt_y = {-60, 60, 0};
    ax.mt_x = {0, 2000, 10}, ax.mt_y = {0, 1000, 10}, ax.mt_major = {0, 255, 0};
    EvdevDecoder d(ax);
    Log          log;
    uint64_t     t    = 0;
    const auto   send = [&](std::initializer_list<std::array<int, 3>> evs) {
        for (const auto& e : evs) d.feed(uint16_t(e[0]), uint16_t(e[1]), e[2], t, log);
        d.feed(ev::SYN, ev::SYN_REPORT, 0, t, log);
        t += 4167;
    };
    send({{ev::KEY, ev::BTN_TOOL_PEN, 1}, {ev::ABS, ev::ABS_X, 10000}, {ev::ABS, ev::ABS_Y, 2500}});
    CHECK(log.pens.size() == 1 && log.pens[0].in_range && !log.pens[0].touching && log.pens[0].x == 0.5f && log.pens[0].y == 0.25f);
    send({{ev::KEY, ev::BTN_TOUCH, 1}, {ev::ABS, ev::ABS_PRESSURE, 4095}, {ev::ABS, ev::ABS_TILT_X, 1571}, {ev::ABS, ev::ABS_TILT_Y, -45}});
    CHECK(log.pens[1].touching && log.pens[1].pressure == 1.0f && std::fabs(log.pens[1].tilt_x - 30) < 0.1f && log.pens[1].tilt_y == -45);
    CHECK(log.pens[1].t_us == 4167);
    send({{ev::KEY, ev::BTN_TOUCH, 0}, {ev::KEY, ev::BTN_TOOL_PEN, 0}});
    CHECK(!log.pens[2].in_range && log.pens[2].pressure == 0);
    send({{ev::KEY, ev::BTN_TOOL_RUBBER, 1}, {ev::KEY, ev::BTN_TOUCH, 1}});
    CHECK(log.pens[3].eraser);
    d.feed(ev::SYN, ev::SYN_DROPPED, 0, t, log);
    CHECK(log.pens.size() == 5 && !log.pens[4].in_range);
    send({{ev::ABS, ev::ABS_X, 1}}); // the rest of the lost packet
    CHECK(log.pens.size() == 5);

    // A touch panel also reports BTN_TOUCH and ABS_X. That is not a pen.
    log = {};
    send({{ev::ABS, ev::MT_SLOT, 0}, {ev::ABS, ev::MT_TRACKING_ID, 40}, {ev::ABS, ev::MT_POSITION_X, 1000}, {ev::ABS, ev::MT_POSITION_Y, 500},
          {ev::ABS, ev::MT_TOUCH_MAJOR, 90}, {ev::KEY, ev::BTN_TOUCH, 1}, {ev::ABS, ev::ABS_X, 1000}});
    CHECK(log.pens.empty() && log.touches.size() == 1 && log.touches[0].phase == Phase::Down && log.touches[0].major_mm == 9.0f);
    send({{ev::ABS, ev::MT_SLOT, 1}, {ev::ABS, ev::MT_TRACKING_ID, 41}, {ev::ABS, ev::MT_TOOL_TYPE, ev::TOOL_PALM}});
    CHECK(log.touches.size() == 2 && log.touches[1].id == 41 && log.touches[1].firmware_palm);
    send({{ev::ABS, ev::MT_SLOT, 0}, {ev::ABS, ev::MT_POSITION_X, 1200}});
    CHECK(log.touches[2].phase == Phase::Move && log.touches[2].x == 0.6f);
    send({{ev::ABS, ev::MT_SLOT, 1}, {ev::ABS, ev::MT_TRACKING_ID, 42}}); // the slot reused with no lift between
    CHECK(log.touches.size() == 5 && log.touches[3].phase == Phase::Up && log.touches[3].id == 41 && log.touches[4].id == 42 && !log.touches[4].firmware_palm);
    send({{ev::ABS, ev::MT_SLOT, 99}, {ev::ABS, ev::MT_TRACKING_ID, 7}}); // no such slot
    CHECK(log.touches.size() == 5);
    d.reset(t, log); // unplugged
    CHECK(log.touches.size() == 7 && log.touches[5].phase == Phase::Up && log.touches[6].phase == Phase::Up);
}

void test_hotplug() {
    TempDir        t;
    const fs::path drm = t.p / "class/drm", in = t.p / "class/input";
    CHECK(scan_dock_state(t.p) == DockState{});
    put(drm / "card0-eDP-1/status", "connected\n");
    put(drm / "card0-eDP-1/modes", "2560x1600\n");
    put(drm / "card0-DP-1/status", "disconnected\n");
    put(drm / "card0-DP-1/modes", "");
    put(in / "input3/id/bustype", "0019\n"); // power button
    put(in / "input3/capabilities/key", "10000000000000 0\n");
    put(in / "input4/id/bustype", "0006\n"); // a keyboard made by software
    put(in / "input4/capabilities/key", "402000007 ff9f207ac14057ff febeffdfffefffff fffffffffffffffe\n");
    CHECK(scan_dock_state(t.p) == DockState{});
    put(drm / "card0-DP-1/status", "connected\n");
    CHECK(!scan_dock_state(t.p).display); // no modes yet
    put(drm / "card0-DP-1/modes", "3840x2160\n1920x1080\n");
    put(in / "input9/id/bustype", "0003\n");
    put(in / "input9/capabilities/key", "402000007 ff9f207ac14057ff febeffdfffefffff fffffffffffffffe\n");
    CHECK((scan_dock_state(t.p) == DockState{true, true, 3840, 2160, "DP-1"}));

    DockDebouncer   b(300);
    const DockState on{true, false, 0, 0, {}}, off{};
    CHECK(!b.update(on, 0) && !b.update(off, 100) && !b.update(on, 200) && !b.update(on, 499));
    CHECK(b.update(on, 500) && b.state() == on && !b.update(on, 600));
    DockDebouncer c(300);
    c.assume(on);
    CHECK(c.state() == on && !c.update(on, 5000) && !c.update(off, 5100) && c.state() == on);
}

// --- the whole interface ---

struct Rig {
    int                    exports = 0, models = 0;
    std::vector<std::string> urls;
    TabletUi               ui{1280, 800, std::make_unique<Canvas>(1280, 800),
                {[this] { ++exports; }, [this] { ++models; }, [this](const std::string& u) { urls.push_back(u); }}};
    uint64_t t = 1000;

    void pen(float x, float y, float p, bool in = true, bool eraser = false) { ui.pen({.x = x, .y = y, .pressure = p, .in_range = in, .eraser = eraser, .t_us = t += 4167}); }
    void stroke(float x0, float y0, float x1, float y1, bool eraser = false) {
        for (int i = 0; i <= 20; ++i) pen(x0 + (x1 - x0) * float(i) / 20, y0 + (y1 - y0) * float(i) / 20, 0.6f, true, eraser);
        pen(x1, y1, 0);
        pen(x1, y1, 0, false);
    }
    void touch(int id, TouchPhase ph, float x, float y, float mm = 8) { ui.touch({.id = id, .phase = ph, .x = x, .y = y, .major_mm = mm, .minor_mm = mm, .t_us = t += 4167}); }
    void tap(const char* label) {
        Rect r;
        CHECK(ui.find_widget(label, r));
        const float x = float(r.x + r.w / 2), y = float(r.y + r.h / 2);
        touch(900, TouchPhase::Down, x, y);
        touch(900, TouchPhase::Up, x, y);
    }
    Rect ink() { return ui.canvas().ink_bounds(); }
};

void test_ui_ink() {
    Rig        r;
    const Rect v = r.ui.canvas_view();
    CHECK(!v.empty() && v.w == 1280);
    const float cx = float(v.x + v.w / 2), cy = float(v.y + v.h / 2);
    CHECK(!r.ui.render().empty() && r.ui.render().empty()); // paints once, then rests
    r.stroke(cx - 100, cy, cx + 100, cy);
    float sx = 0, sy = 0;
    const Rect ink = r.ink();
    r.ui.to_screen(float(ink.x + ink.w / 2), float(ink.y + ink.h / 2), sx, sy);
    CHECK(std::fabs(sx - cx) < 4 && std::fabs(sy - cy) < 4); // ink lands under the pen
    (void)r.ui.render();
    CHECK(r.ui.surface().data()[size_t(cy) * 1280 + size_t(cx)] != 0xFFFFFFFFu);

    // A small stroke repaints a small part.
    r.pen(cx, cy + 60, 0.5f);
    (void)r.ui.render();
    r.pen(cx + 3, cy + 60, 0.5f);
    const Rect d = r.ui.render();
    CHECK(!d.empty() && d.w < 120 && d.h < 120);
    // What is shown piece by piece equals what a full repaint shows.
    for (int i = 0; i < 40; ++i) {
        r.pen(cx + float(i) * 5, cy + 60 + 20 * std::sin(float(i)), 0.2f + float(i) / 60);
        (void)r.ui.render();
    }
    r.pen(cx, cy, 0, false);
    (void)r.ui.render();
    const std::vector<uint32_t> pieces(r.ui.surface().data(), r.ui.surface().data() + 1280 * 800);
    r.ui.relayout();
    (void)r.ui.render();
    CHECK(std::equal(pieces.begin(), pieces.end(), r.ui.surface().data()));

    r.tap("Undo");
    r.tap("Undo");
    CHECK(r.ink().empty());
    r.tap("Redo");
    CHECK(!r.ink().empty());
    r.stroke(cx - 200, cy, cx + 200, cy, true); // the pen's other end
    CHECK(r.ink().empty());

    // The hand lands first and is taken for a finger; then the pen comes.
    const float zoom = r.ui.zoom();
    float       x0, y0, x1, y1;
    r.ui.to_screen(0, 0, x0, y0);
    r.touch(1, TouchPhase::Down, cx, cy);
    r.touch(2, TouchPhase::Down, cx + 100, cy);
    r.touch(2, TouchPhase::Move, cx + 200, cy + 40);
    CHECK(r.ui.zoom() > zoom * 1.5f);
    r.pen(cx, cy, 0);
    r.ui.to_screen(0, 0, x1, y1);
    CHECK(r.ui.zoom() == zoom && x0 == x1 && y0 == y1); // the view is back
    r.touch(2, TouchPhase::Move, cx + 300, cy + 80);
    r.pen(cx, cy, 0, false);
    r.touch(2, TouchPhase::Move, cx + 100, cy + 80);
    CHECK(r.ui.zoom() == zoom);
    r.touch(1, TouchPhase::Up, cx, cy);
    r.touch(2, TouchPhase::Up, cx, cy);

    // One finger slides, two zoom.
    r.touch(3, TouchPhase::Down, cx, cy);
    r.touch(3, TouchPhase::Move, cx + 50, cy + 30);
    r.ui.to_screen(0, 0, x1, y1);
    CHECK(std::fabs(x1 - x0 - 50) < 0.01f && std::fabs(y1 - y0 - 30) < 0.01f);
    r.touch(3, TouchPhase::Up, cx, cy);
    CHECK(r.ink().empty()); // and never draw
    // A palm on a button presses nothing.
    Rect b;
    CHECK(r.ui.find_widget("Save PNG", b));
    r.touch(4, TouchPhase::Down, float(b.x + 5), float(b.y + 5), 40);
    r.touch(4, TouchPhase::Up, float(b.x + 5), float(b.y + 5), 40);
    CHECK(r.exports == 0);
    r.tap("Save PNG");
    CHECK(r.exports == 1);
}

void test_ui_modes() {
    Rig r;
    CHECK(r.ui.mode_is_automatic() && r.ui.mode() == TabletFormFactorMode::HandheldTouch);
    r.tap("Layers");
    CHECK(r.ui.canvas_view().empty());
    r.tap("Add");
    CHECK(r.ui.canvas().layers().size() == 2);
    r.tap("eye Layer 2");
    CHECK(!r.ui.canvas().layers()[1].visible);
    r.tap("Layer 1");
    CHECK(r.ui.canvas().active_layer() == r.ui.canvas().layers()[0].id);
    r.tap("Studio");
    r.ui.set_service_status(0, 1, 1);
    r.tap("Make 3D model");
    CHECK(r.models == 0); // not running
    r.ui.set_service_status(1, 1, 1);
    r.tap("Make 3D model");
    r.tap("Open BriansFlix");
    r.tap("Open controller");
    CHECK(r.models == 1 && r.urls.size() == 2 && r.urls[1] == "http://localhost:8081/controller");
    r.tap("Canvas");

    // The keyboard is attached in the middle of a stroke.
    Rect v = r.ui.canvas_view();
    r.pen(float(v.x + 300), float(v.y + 300), 0.5f);
    r.ui.hardware().set_magnetic_keyboard_attached(true);
    r.pen(float(v.x + 320), float(v.y + 300), 0.5f);
    r.pen(0, 0, 0, false);
    CHECK(!r.ui.canvas().stroking());
    v = r.ui.canvas_view();
    CHECK(v.w < 1280 && v.w > 600);
    // Drag the divider.
    r.ui.mouse_button(float(v.right()), 10, true, false, 0);
    r.ui.mouse_move(640, 10, 0);
    r.ui.mouse_button(640, 10, false, false, 0);
    CHECK(std::abs(r.ui.canvas_view().w - 640) < 3);

    r.ui.resize(1920, 1080);
    r.ui.hardware().set_external_display_connected(true, 1920, 1080);
    v = r.ui.canvas_view();
    CHECK(r.ui.mode() == TabletFormFactorMode::UsbCExternalMonitor && r.ui.windows().layout(r.ui.mode(), {0, 0, 1920, 1000}, 30).size() == 3);
    // Move a window by its title, against the left edge, and off again.
    Rect f;
    const auto frame = [&] {
        for (const auto& p : r.ui.windows().layout(r.ui.mode(), {0, 0, 1920, 1040}, 31))
            if (p.id == TabletUi::kCanvasWindow) return p.frame;
        return Rect{};
    };
    f = frame();
    r.ui.mouse_button(float(f.x + 200), float(f.y + 10), true, false, 0);
    r.ui.mouse_move(float(f.x + 260), float(f.y + 50), 0);
    r.ui.mouse_button(float(f.x + 260), float(f.y + 50), false, false, 0);
    CHECK(std::abs(frame().x - f.x - 60) <= 1 && std::abs(frame().y - f.y - 40) <= 1 && frame().w == f.w);
    f = frame();
    r.ui.mouse_button(float(f.x + 200), float(f.y + 10), true, false, 0);
    r.ui.mouse_move(0, 300, 0);
    r.ui.mouse_button(0, 300, false, false, 0);
    CHECK(r.ui.windows().snap_state(TabletUi::kCanvasWindow) == Snap::Left && frame().x == 0);
    f = frame();
    r.ui.mouse_button(200, 10, true, false, 0);
    r.ui.mouse_button(200, 10, false, false, 0); // a plain click must not unsnap it
    CHECK(r.ui.windows().snap_state(TabletUi::kCanvasWindow) == Snap::Left);

    // By hand: Auto, handheld, keyboard, desktop, Auto.
    for (const auto m : {TabletFormFactorMode::HandheldTouch, TabletFormFactorMode::MagneticKeyboard, TabletFormFactorMode::UsbCExternalMonitor}) {
        r.ui.cycle_mode();
        CHECK(r.ui.mode() == m && !r.ui.mode_is_automatic());
    }
    r.ui.cycle_mode();
    CHECK(r.ui.mode_is_automatic());
    // Silly sizes.
    for (const auto& [w, h] : {std::pair{1, 1}, {0, 0}, {60, 40}, {200, 1500}, {1500, 90}, {7680, 300}}) {
        r.ui.resize(w, h);
        for (int i = 0; i < 4; ++i) {
            r.ui.cycle_mode();
            r.pen(5, 5, 0.5f);
            r.pen(30, 30, 0.5f);
            r.pen(30, 30, 0, false);
            (void)r.ui.render();
        }
    }
}

void test_ui_pad() {
    Rig r;
    r.ui.resize(1920, 1080);
    r.ui.hardware().set_external_display_connected(true, 1920, 1080);
    // A square drawn on the tablet is a square on the monitor.
    const auto pad = [&](float x, float y, float p, bool in = true) { r.ui.pad_pen({.x = x, .y = y, .pressure = p, .in_range = in, .t_us = r.t += 4167}); };
    for (int i = 0; i <= 40; ++i) pad(0.4f + 0.2f * float(i) / 40, 0.5f, 0.3f);
    pad(0.6f, 0.5f, 0, false);
    const int w = r.ink().w;
    r.ui.canvas().undo();
    for (int i = 0; i <= 40; ++i) pad(0.5f, 0.5f + 0.32f * float(i) / 40, 0.3f);
    pad(0.5f, 0.82f, 0, false);
    CHECK(w > 100 && std::abs(r.ink().h - w) < 6);
    r.ui.canvas().undo();
    CHECK(r.ink().empty());

    // Slide the pointer to a button with a finger, and tap.
    Rect b;
    CHECK(r.ui.find_widget("Eraser", b));
    pad(0.5f, 0.5f, 0);
    pad(0.5f, 0.5f, 0, false);
    const Rect  v  = r.ui.canvas_view(); // the pen left the pointer in the middle of the drawing
    const float px = float(v.x) + float(v.w) / 2, py = float(v.y) + float(v.h) / 2;
    const auto at = [&](TouchPhase ph, float x, float y) { r.ui.pad_touch({.id = 1, .phase = ph, .x = x, .y = y, .t_us = r.t += 4167}); };
    at(TouchPhase::Down, 0.9f, 0.9f);
    at(TouchPhase::Move, 0.9f + (float(b.x + b.w / 2) - px) / (1920 * 0.8f), 0.9f + (float(b.y + b.h / 2) - py) * 1.6f / (1920 * 0.8f));
    at(TouchPhase::Up, 0, 0);
    CHECK(r.ui.tool() == Tool::Pen); // sliding is not tapping
    at(TouchPhase::Down, 0.5f, 0.5f);
    at(TouchPhase::Up, 0.5f, 0.5f);
    CHECK(r.ui.tool() == Tool::Eraser && r.ink().empty());
}

// Everything at once, in no order. Finds crashes and broken invariants, best with the sanitizers on.
void test_ui_monkey() {
    std::mt19937 rng(99);
    Rig          r;
    const auto   f = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    for (int i = 0; i < 12000; ++i) {
        const float x = f(-20, float(r.ui.surface().width()) + 20), y = f(-20, float(r.ui.surface().height()) + 20);
        switch (rng() % 16) {
        case 0: case 1: case 2: case 3: r.pen(x, y, f(0, 1)); break;
        case 4: r.pen(x, y, 0, rng() % 2); break;
        case 5: r.touch(int(rng() % 5), TouchPhase::Down, x, y, f(2, 26)); break;
        case 6: r.touch(int(rng() % 5), TouchPhase::Move, x, y, f(2, 26)); break;
        case 7: r.touch(int(rng() % 5), TouchPhase::Up, x, y); break;
        case 8: r.ui.mouse_button(x, y, rng() % 2, rng() % 4 == 0, r.t); break;
        case 9: r.ui.mouse_move(x, y, r.t); break;
        case 10: r.ui.wheel(x, y, f(-3, 3)); break;
        case 11: r.ui.key("behz[]0ys"[rng() % 9], rng() % 2, rng() % 2); break;
        case 12: r.ui.hardware().set_magnetic_keyboard_attached(rng() % 2); break;
        case 13:
            if (rng() % 8 == 0) r.ui.hardware().set_external_display_connected(rng() % 2, 1920, 1080);
            if (rng() % 40 == 0) r.ui.resize(300 + int(rng() % 900), 200 + int(rng() % 600));
            break;
        case 14: r.ui.pad_pen({.x = f(0, 1), .y = f(0, 1), .pressure = f(-0.5f, 1), .in_range = rng() % 4 != 0, .t_us = r.t += 4167}); break;
        case 15: r.ui.pad_touch({.id = int(10 + rng() % 3), .phase = TouchPhase(rng() % 3), .x = f(0, 1), .y = f(0, 1), .t_us = r.t += 4167}); break;
        }
        if (i % 16 == 0) (void)r.ui.render();
        CHECK(std::isfinite(r.ui.zoom()) && r.ui.zoom() > 0);
    }
    // Afterwards it still draws.
    for (int id = 0; id < 5; ++id) r.touch(id, TouchPhase::Up, 0, 0);
    r.pen(0, 0, 0, false);
    r.ui.mouse_button(0, 0, false, false, r.t);
    CHECK(!r.ui.canvas().stroking());
    CHECK(Canvas::deserialize(r.ui.canvas().serialize()) != nullptr);
}

} // namespace

int main() {
    const std::pair<const char*, void (*)()> tests[] = {
        {"pen", test_engine},         {"palm rejection", test_palm}, {"stroke filter", test_filter}, {"canvas", test_canvas},
        {"layers", test_layers},      {"files", test_files},         {"windows", test_windows},      {"evdev", test_evdev},
        {"hotplug", test_hotplug},    {"interface: ink", test_ui_ink}, {"interface: modes", test_ui_modes}, {"interface: dock pad", test_ui_pad},
        {"interface: random input", test_ui_monkey}};
    for (const auto& [name, fn] : tests) {
        const int before = g_failed;
        fn();
        std::printf("%s  %s\n", g_failed == before ? "ok  " : "FAIL", name);
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
