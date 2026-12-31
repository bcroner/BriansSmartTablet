// The window, input and files around TabletUi. Runs on macOS, Linux and Windows with SDL 3.
#include "local_http.hpp"
#include "session.hpp"
#include "tablet_ui.hpp"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef __linux__
#include "evdev_device.hpp"
#include "hotplug.hpp"
#endif

using namespace brians_tablet::shell;

namespace {

struct Options {
    bool        fullscreen = false, evdev = false, light = false;
    int         frames = 0; // stop after this many; for tests
    std::string folder;
};

struct Services {
    std::atomic<int>  up[3]{-1, -1, -1};
    std::atomic<bool> stop{false};
};

class App {
public:
    bool start(const Options& o) {
        opt_ = o;
        SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
        SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "0");
        SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
        SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
        SDL_SetAppMetadata("BriansSmartTablet", "0.2.0", "com.bcroner.brianssmarttablet");
        if (!SDL_Init(SDL_INIT_VIDEO)) return fail("SDL could not start");
        SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
        if (o.fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
        window_ = SDL_CreateWindow("BriansSmartTablet", 1280, 800, flags);
        if (!window_) return fail("could not open a window");
        renderer_ = SDL_CreateRenderer(window_, nullptr);
        if (!renderer_) return fail("could not start drawing");
        SDL_SetRenderVSync(renderer_, 1);

        session_ = std::make_unique<Session>(o.folder.empty() ? Session::default_folder() : std::filesystem::path(o.folder));
        std::string note;
        auto        canvas = session_->load(2560, 1600, note);
        int         w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window_, &w, &h);
        ui_ = std::make_unique<TabletUi>(w, h, std::move(canvas),
                                         TabletUi::Host{[this] { export_png(); }, [this] { say(session_->make_model(ui_->canvas())); },
                                                        [this](const std::string& url) {
                                                            if (!SDL_OpenURL(url.c_str())) say("Could not open " + url);
                                                        }});
        if (o.light || SDL_GetSystemTheme() == SDL_SYSTEM_THEME_LIGHT) ui_->set_theme(Theme::Light);
        if (!note.empty()) say(note);
        watch_services();
#ifdef __linux__
        if (o.evdev) {
            for (auto& d : brians_tablet::linux_input::EvdevDevice::open_all()) {
                d->grab();
                devices_.push_back(std::move(d));
            }
            if (devices_.empty()) say("No pen or touch screen could be opened. Is this user in the input group?");
        }
#endif
        check_hardware(true);
        return true;
    }

    int run() {
        int frames = 0;
        while (!quit_) {
            // Sleeps until something happens; wakes up now and then for the clockwork below.
            SDL_Event e;
            bool      any = SDL_WaitEventTimeout(&e, evdev_active() ? 1 : 50);
            while (any) {
                handle(e);
                any = SDL_PollEvent(&e);
            }
            poll_evdev();
            const uint64_t now = SDL_GetTicks();
            check_hardware(false);
            ui_->tick(now);
            if (const std::string r = session_->take_result(); !r.empty()) say(r);
            ui_->set_service_status(services_->up[0], services_->up[1], services_->up[2]);
            if (now - last_save_ > 10000 && !ui_->canvas().stroking()) {
                last_save_ = now;
                save();
            }
            present();
            if (opt_.frames && ++frames >= opt_.frames) break;
        }
        return save() ? 0 : 1;
    }

    ~App() {
        services_->stop = true;
        if (texture_) SDL_DestroyTexture(texture_);
        if (renderer_) SDL_DestroyRenderer(renderer_);
        close_pad();
        if (window_) SDL_DestroyWindow(window_);
        SDL_Quit();
    }

private:
    static bool fail(const char* what) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "%s: %s", what, SDL_GetError());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "BriansSmartTablet", (std::string(what) + ": " + SDL_GetError()).c_str(), nullptr);
        return false;
    }

    void say(std::string text) { ui_->set_message(std::move(text), SDL_GetTicks()); }

    bool save() {
        if (session_->save(ui_->canvas())) return true;
        say("The drawing could not be saved. Is the disk full?");
        return false;
    }

    void export_png() {
        const auto p = session_->export_png(ui_->canvas());
        say(p.empty() ? "The picture could not be written" : "Saved " + p.string());
    }

    // Looks every few seconds whether the three local services answer.
    void watch_services() {
        std::thread([s = services_] {
            while (!s->stop) {
                s->up[0] = local_port_open(kAssetGeneratorPort);
                s->up[1] = local_port_open(kBriansFlixPort);
                s->up[2] = local_port_open(kGenerativeGamingPort);
                for (int i = 0; i < 50 && !s->stop; ++i) SDL_Delay(100);
            }
        }).detach();
    }

    // --- keyboard and monitor ---
    void check_hardware(bool now) {
        const uint64_t t = SDL_GetTicks();
        if (!now && t - last_hw_ < 100) return;
        last_hw_ = t;
        bool     keyboard = SDL_HasKeyboard(), display = false;
        uint32_t w = 0, h = 0, hz = 60;
        int      n = 0;
        if (SDL_DisplayID* ids = SDL_GetDisplays(&n)) {
            // The first display is the tablet's own.
            if (n > 1)
                if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(ids[1])) {
                    display     = true;
                    ext_        = ids[1];
                    own_        = ids[0];
                    const float d = m->pixel_density > 0 ? m->pixel_density : 1.0f;
                    w  = uint32_t(float(m->w) * d);
                    h  = uint32_t(float(m->h) * d);
                    hz = uint32_t(m->refresh_rate + 0.5f);
                }
            SDL_free(ids);
        }
#ifdef __linux__
        const auto seen = brians_tablet::linux_input::scan_dock_state();
        // SDL reports a keyboard even when only a virtual one exists.
        keyboard = seen.keyboard;
        if (!display && seen.display && n == 1 && opt_.fullscreen) {
            // The compositor drives only the external one, lid-closed style.
            display = true;
            w       = seen.width;
            h       = seen.height;
        }
        if (now) debounce_.assume({keyboard, display, w, h, {}});
        else debounce_.update({keyboard, display, w, h, {}}, t);
        const auto& s = debounce_.state();
        apply_hardware(s.keyboard, s.display, s.width, s.height, hz);
#else
        apply_hardware(keyboard, display, w, h, hz);
#endif
    }

    void apply_hardware(bool keyboard, bool display, uint32_t w, uint32_t h, uint32_t hz) {
        ui_->hardware().set_magnetic_keyboard_attached(keyboard);
        ui_->hardware().set_external_display_connected(display, w, h, hz);
        // Full screen means that this is the tablet's shell: move to the monitor, and turn the
        // tablet's own panel into a pen surface.
        const bool docked = opt_.fullscreen && ext_ && ui_->mode() == TabletFormFactorMode::UsbCExternalMonitor && display;
        if (docked == bool(pad_) || !own_) return;
        if (docked) {
            move_to(window_, ext_);
            pad_ = SDL_CreateWindow("Pen and touch", 1280, 800, SDL_WINDOW_HIDDEN);
            if (!pad_) return;
            move_to(pad_, own_);
            SDL_ShowWindow(pad_);
            if (SDL_Surface* s = SDL_GetWindowSurface(pad_)) {
                SDL_FillSurfaceRect(s, nullptr, SDL_MapSurfaceRGB(s, 24, 27, 34));
                SDL_UpdateWindowSurface(pad_);
            }
            SDL_RaiseWindow(window_);
        } else {
            close_pad();
            move_to(window_, own_);
        }
    }

    static void move_to(SDL_Window* w, SDL_DisplayID d) {
        SDL_SetWindowFullscreen(w, false);
        SDL_SyncWindow(w);
        SDL_SetWindowPosition(w, int(SDL_WINDOWPOS_CENTERED_DISPLAY(d)), int(SDL_WINDOWPOS_CENTERED_DISPLAY(d)));
        SDL_SetWindowFullscreen(w, true);
        SDL_SyncWindow(w);
    }

    void close_pad() {
        if (pad_) SDL_DestroyWindow(pad_);
        pad_ = nullptr;
    }

    // --- events ---
    [[nodiscard]] bool on_pad(SDL_WindowID id) const { return pad_ && id == SDL_GetWindowID(pad_); }

    void send_pen(SDL_WindowID win, float x, float y, uint64_t ns) {
        PenInput p = pen_;
        p.t_us     = ns / 1000;
        // The tip switch can close before the first pressure value arrives.
        p.pressure = pen_touching_ ? std::max(pen_.pressure, 1.0f / 4095.0f) : 0.0f;
        if (on_pad(win)) {
            int w = 1, h = 1;
            SDL_GetWindowSize(pad_, &w, &h);
            p.x = x / float(w);
            p.y = y / float(h);
            ui_->pad_pen(p);
        } else {
            const float d = SDL_GetWindowPixelDensity(window_);
            p.x           = x * d;
            p.y           = y * d;
            ui_->pen(p);
        }
        pen_x_ = x;
        pen_y_ = y;
    }

    void handle(const SDL_Event& e) {
        const float d = SDL_GetWindowPixelDensity(window_);
        switch (e.type) {
        case SDL_EVENT_QUIT: quit_ = true; break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (!on_pad(e.window.windowID)) quit_ = true;
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            if (e.window.windowID == SDL_GetWindowID(window_)) {
                ui_->resize(e.window.data1, e.window.data2);
                lost_ = true;
            }
            break;
        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_RENDER_TARGETS_RESET: lost_ = true; break;
        case SDL_EVENT_RENDER_DEVICE_RESET:
            if (texture_) SDL_DestroyTexture(texture_);
            texture_ = nullptr;
            break;

        case SDL_EVENT_PEN_PROXIMITY_IN: pen_ = {}; pen_.in_range = true; break;
        case SDL_EVENT_PEN_PROXIMITY_OUT:
            pen_touching_ = false;
            pen_.in_range = false;
            send_pen(e.pproximity.windowID, pen_x_, pen_y_, e.pproximity.timestamp);
            break;
        case SDL_EVENT_PEN_DOWN:
        case SDL_EVENT_PEN_UP:
            pen_touching_ = e.ptouch.down;
            pen_.eraser   = e.ptouch.eraser;
            pen_.in_range = true;
            send_pen(e.ptouch.windowID, e.ptouch.x, e.ptouch.y, e.ptouch.timestamp);
            if (!e.ptouch.down) pen_.pressure = 0;
            break;
        case SDL_EVENT_PEN_MOTION:
            pen_.in_range = true;
            send_pen(e.pmotion.windowID, e.pmotion.x, e.pmotion.y, e.pmotion.timestamp);
            break;
        case SDL_EVENT_PEN_AXIS: // applies to the next position; SDL sends one event per axis
            if (e.paxis.axis == SDL_PEN_AXIS_PRESSURE) pen_.pressure = e.paxis.value;
            else if (e.paxis.axis == SDL_PEN_AXIS_XTILT) pen_.tilt_x = e.paxis.value;
            else if (e.paxis.axis == SDL_PEN_AXIS_YTILT) pen_.tilt_y = e.paxis.value;
            break;

        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: {
            if (SDL_GetTouchDeviceType(e.tfinger.touchID) != SDL_TOUCH_DEVICE_DIRECT) break; // a laptop's trackpad
            TouchInput t{.id    = int32_t(e.tfinger.fingerID & 0x7fffffff),
                         .phase = e.type == SDL_EVENT_FINGER_DOWN ? TouchPhase::Down : e.type == SDL_EVENT_FINGER_MOTION ? TouchPhase::Move : TouchPhase::Up,
                         .x     = e.tfinger.x,
                         .y     = e.tfinger.y,
                         .t_us  = e.tfinger.timestamp / 1000};
            if (on_pad(e.tfinger.windowID)) {
                ui_->pad_touch(t);
            } else {
                t.x *= float(ui_->surface().width());
                t.y *= float(ui_->surface().height());
                ui_->touch(t);
            }
            break;
        }

        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.which == SDL_TOUCH_MOUSEID || e.button.which == SDL_PEN_MOUSEID || on_pad(e.button.windowID)) break;
            SDL_CaptureMouse(e.button.down);
            ui_->mouse_button(e.button.x * d, e.button.y * d, e.button.down, e.button.button != SDL_BUTTON_LEFT, e.button.timestamp / 1000);
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (e.motion.which == SDL_TOUCH_MOUSEID || e.motion.which == SDL_PEN_MOUSEID || on_pad(e.motion.windowID)) break;
            ui_->mouse_move(e.motion.x * d, e.motion.y * d, e.motion.timestamp / 1000);
            break;
        case SDL_EVENT_MOUSE_WHEEL: ui_->wheel(e.wheel.mouse_x * d, e.wheel.mouse_y * d, e.wheel.y); break;

        case SDL_EVENT_KEY_DOWN: {
            const bool ctrl = (e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0, shift = (e.key.mod & SDL_KMOD_SHIFT) != 0;
            if (ctrl && e.key.key == SDLK_LEFT) ui_->snap_focused(Snap::Left);
            else if (ctrl && e.key.key == SDLK_RIGHT) ui_->snap_focused(Snap::Right);
            else if (ctrl && e.key.key == SDLK_UP) ui_->snap_focused(Snap::Maximized);
            else if (ctrl && e.key.key == SDLK_DOWN) ui_->snap_focused(Snap::None);
            else if (ctrl && e.key.key == SDLK_Q) quit_ = true;
            else if (e.key.key == SDLK_F4 && !e.key.repeat) ui_->cycle_mode();
            else if (e.key.key > 0 && e.key.key < 128) ui_->key(char(e.key.key), ctrl, shift);
            break;
        }
        default: break;
        }
    }

    // --- raw Linux input: contact sizes and firmware palm flags, which SDL does not pass on ---
#ifdef __linux__
    struct Sink : brians_tablet::linux_input::InputSink {
        App* app = nullptr;
        void on_pen(const brians_tablet::linux_input::PenReport& r) override {
            PenInput p{.x = r.x, .y = r.y, .pressure = r.touching ? std::max(r.pressure, 1.0f / 4095.0f) : 0.0f, .tilt_x = r.tilt_x,
                       .tilt_y = r.tilt_y, .in_range = r.in_range, .eraser = r.eraser, .t_us = r.t_us};
            if (app->pad_) return app->ui_->pad_pen(p);
            p.x *= float(app->ui_->surface().width());
            p.y *= float(app->ui_->surface().height());
            app->ui_->pen(p);
        }
        void on_touch(const brians_tablet::linux_input::TouchReport& r) override {
            TouchInput t{.id = r.id, .phase = TouchPhase(int(r.phase)), .x = r.x, .y = r.y, .major_mm = r.major_mm, .minor_mm = r.minor_mm,
                         .firmware_palm = r.firmware_palm, .t_us = r.t_us};
            if (app->pad_) return app->ui_->pad_touch(t);
            t.x *= float(app->ui_->surface().width());
            t.y *= float(app->ui_->surface().height());
            app->ui_->touch(t);
        }
    } sink_;
    std::vector<std::unique_ptr<brians_tablet::linux_input::EvdevDevice>> devices_;
    brians_tablet::linux_input::DockDebouncer                             debounce_;
    [[nodiscard]] bool evdev_active() const { return !devices_.empty(); }
    void               poll_evdev() {
        sink_.app = this;
        std::erase_if(devices_, [&](auto& dev) { return !dev->poll(sink_); });
    }
#else
    [[nodiscard]] bool evdev_active() const { return false; }
    void               poll_evdev() {}
#endif

    // --- picture ---
    void present() {
        const Surface& s = ui_->surface();
        if (s.width() <= 0 || s.height() <= 0) return;
        Rect  r  = ui_->render();
        float tw = 0, th = 0;
        if (texture_) SDL_GetTextureSize(texture_, &tw, &th);
        if (!texture_ || int(tw) != s.width() || int(th) != s.height()) {
            if (texture_) SDL_DestroyTexture(texture_);
            texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, s.width(), s.height());
            if (!texture_) return;
            SDL_SetTextureBlendMode(texture_, SDL_BLENDMODE_NONE);
            r = {0, 0, s.width(), s.height()};
        }
        if (r.empty() && !lost_) return;
        if (lost_) r = {0, 0, s.width(), s.height()};
        lost_ = false;
        const SDL_Rect sr{r.x, r.y, r.w, r.h};
        SDL_UpdateTexture(texture_, &sr, s.data() + size_t(r.y) * size_t(s.width()) + r.x, s.width() * 4);
        SDL_RenderClear(renderer_);
        SDL_RenderTexture(renderer_, texture_, nullptr, nullptr);
        SDL_RenderPresent(renderer_);
    }

    Options                   opt_;
    SDL_Window *              window_ = nullptr, *pad_ = nullptr;
    SDL_Renderer*             renderer_ = nullptr;
    SDL_Texture*              texture_  = nullptr;
    SDL_DisplayID             own_ = 0, ext_ = 0;
    std::unique_ptr<Session>  session_;
    std::unique_ptr<TabletUi> ui_;
    std::shared_ptr<Services> services_ = std::make_shared<Services>();
    PenInput                  pen_{};
    bool                      pen_touching_ = false, quit_ = false, lost_ = true;
    float                     pen_x_ = 0, pen_y_ = 0;
    uint64_t                  last_save_ = 0, last_hw_ = 0;
};

} // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--fullscreen") o.fullscreen = true;
        else if (a == "--light") o.light = true;
        else if (a == "--evdev") o.evdev = true;
        else if (a == "--folder" && i + 1 < argc) o.folder = argv[++i];
        else if (a == "--frames" && i + 1 < argc) o.frames = std::max(1, std::atoi(argv[++i]));
        else {
            SDL_Log("options: --fullscreen  --light  --folder DIR  --evdev (Linux: read pen and touch directly)");
            return a == "--help" ? 0 : 2;
        }
    }
    App app;
    return app.start(o) ? app.run() : 1;
}
