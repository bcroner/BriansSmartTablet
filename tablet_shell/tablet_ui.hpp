#pragma once
#include "canvas.hpp"
#include "desktop_dock_mode.hpp"
#include "stroke_filter.hpp"
#include "stylus_touch_engine.hpp"
#include "surface.hpp"
#include "window_manager.hpp"
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace brians_tablet::shell {

enum class Tool : uint8_t { Pen, Eraser, Hand };
enum class TouchPhase : uint8_t { Down, Move, Up };
enum class Theme : uint8_t { Dark, Light };

struct PenInput {
    float    x = 0, y = 0; // screen pixels
    float    pressure = 0; // 0 = hovering
    float    tilt_x = 0, tilt_y = 0;
    bool     in_range = true;
    bool     eraser   = false;
    uint64_t t_us     = 0;
};

struct TouchInput {
    int32_t    id    = 0;
    TouchPhase phase = TouchPhase::Down;
    float      x = 0, y = 0; // screen pixels
    float      major_mm = 0, minor_mm = 0;
    bool       firmware_palm = false;
    uint64_t   t_us = 0;
};

// The whole tablet interface. It takes input in screen pixels and draws into memory, and knows
// nothing about the operating system, so tests and screenshots run without a display.
class TabletUi {
public:
    // What the program around it has to do.
    struct Host {
        std::function<void()>                   export_png;
        std::function<void()>                   make_model;
        std::function<void(const std::string&)> open_url;
    };

    TabletUi(int width, int height, std::unique_ptr<Canvas> canvas, Host host = {});

    void resize(int width, int height);

    // --- hardware ---
    ConvergenceShellManager& hardware() noexcept { return shell_; }
    // Overrides what the hardware says; cycle_mode() is Auto, handheld, keyboard, dock.
    void                               cycle_mode();
    [[nodiscard]] bool                 mode_is_automatic() const noexcept { return manual_mode_ == 0; }
    [[nodiscard]] TabletFormFactorMode mode() const noexcept;

    // --- input ---
    void pen(const PenInput& p);
    void touch(const TouchInput& t);
    void mouse_button(float x, float y, bool down, bool pan_button, uint64_t t_us);
    void mouse_move(float x, float y, uint64_t t_us);
    void wheel(float x, float y, float steps);
    // key is a lower-case letter or one of [ ] 0. Returns false if it means nothing.
    bool key(char key, bool ctrl, bool shift);
    void snap_focused(Snap s);

    // While docked, the tablet's own panel is a second surface with no picture. The pen there
    // draws on the part of the drawing you can see; a finger moves a pointer. x and y are 0..1.
    void pad_pen(PenInput p);
    void pad_touch(TouchInput t);

    // --- output ---
    // Repaints what changed and returns it. Empty = nothing to show.
    Rect                         render();
    [[nodiscard]] const Surface& surface() const noexcept { return surface_; }

    void set_message(std::string text, uint64_t now_ms, uint64_t for_ms = 5000);
    void tick(uint64_t now_ms);
    void set_theme(Theme t);
    // Shown on the Studio cards. Negative = not checked yet.
    void set_service_status(int asset_generator, int flix, int gaming);

    [[nodiscard]] Canvas&                  canvas() noexcept { return *canvas_; }
    [[nodiscard]] const StylusTouchEngine& engine() const noexcept { return engine_; }
    [[nodiscard]] WindowManager&           windows() noexcept { return wm_; }
    void                                   relayout();
    void                                   set_tool(Tool t);
    void                                   set_color(Color c);
    void                                   set_brush(float scale);
    [[nodiscard]] Tool                     tool() const noexcept { return tool_; }
    [[nodiscard]] Color                    color() const noexcept { return color_; }
    [[nodiscard]] float                    brush() const noexcept { return brush_; }
    [[nodiscard]] float                    zoom() const noexcept { return zoom_; }
    [[nodiscard]] Rect                     canvas_view() const;                // screen pixels; empty if hidden
    [[nodiscard]] bool                     find_widget(const std::string& label, Rect& out) const; // for tests
    void                                   to_screen(float cx, float cy, float& sx, float& sy) const;

    static constexpr int kCanvasWindow = 1, kLayersWindow = 2, kStudioWindow = 3;

private:
    enum class Act : uint8_t {
        None, Tool, Brush, Swatch, Undo, Redo, Fit, Export, LayerSelect, LayerVisible, LayerOpacity, LayerAdd,
        LayerRemove, LayerUp, LayerDown, LayerClear, Hue, Sat, Val, MakeModel, OpenFlix, OpenGaming, Focus, Mode,
        WinMin, WinMax
    };
    enum class Kind : uint8_t { Button, Slider, Swatch, Label, Heading, Eye, Row, Card };
    struct Widget {
        Rect        r;
        Kind        kind;
        Act         act = Act::None;
        int         arg = 0;
        std::string label{};
        bool        on = false, enabled = true;
        float       value = 0;
        Color       color{};
    };
    struct Win {
        Placement           p;
        std::vector<Widget> widgets;
        Rect                view; // the drawing area, only in the canvas window
    };
    struct Grab {
        enum class What : uint8_t { None, Press, Slider, Move, Resize, Split } what = What::None;
        int   window = 0;
        Act   act    = Act::None;
        int   arg    = 0;
        Rect  r{};
        float dx = 0, dy = 0;
    };

    [[nodiscard]] int  dp(float v) const noexcept { return int(v * scale_ + 0.5f); }
    void               build_canvas_window(Win& w);
    void               build_layers_window(Win& w);
    void               build_studio_window(Win& w);
    void               build_bar();
    void               fit_view();
    void               place_view(const Rect& before);
    void               zoom_at(float x, float y, float factor);
    void               paint(const Rect& region);
    void               paint_canvas(const Rect& view);
    void               paint_widget(const Widget& w, const Rect& clip);
    void               invalidate(const Rect& r) { dirty_ = dirty_.unite(r); }
    void               invalidate_all() { dirty_ = {0, 0, surface_.width(), surface_.height()}; }

    bool               ui_down(float x, float y); // true if it hit something other than the drawing
    void               ui_move(float x, float y);
    void               ui_up(float x, float y);
    void               act(Act a, int arg, float value);
    [[nodiscard]] Win* window_at(float x, float y);

    [[nodiscard]] InkPoint ink(float x, float y, const StrokeOutput& o) const;
    void                   stroke_begin(float x, float y, const StrokeOutput& o, bool erase, uint64_t t);
    void                   stroke_add(float x, float y, const StrokeOutput& o, uint64_t t);
    void                   stroke_end();
    void                   stroke_cancel();
    void                   drop_touches();
    void                   ink_changed(const Rect& canvas_rect);
    [[nodiscard]] Rect     screen_rect(const Rect& canvas_rect) const;
    void                   move_cursor(float x, float y);

    Surface                 surface_;
    std::unique_ptr<Canvas> canvas_;
    Host                    host_;
    ConvergenceShellManager shell_;
    WindowManager           wm_;
    StylusTouchEngine       engine_;
    StrokeFilter            filter_;
    int                     manual_mode_ = 0;
    float                   scale_       = 1;
    Theme                   theme_       = Theme::Dark;

    std::vector<Win>    wins_; // back to front
    std::vector<Widget> bar_;
    Rect                bar_rect_{}, work_{};
    Rect                dirty_{};
    Rect                ghost_{}; // the predicted tip drawn last time

    Tool  tool_  = Tool::Pen;
    Color color_{24, 28, 36};
    float hue_ = 0.6f, sat_ = 0.3f, val_ = 0.14f;
    float brush_ = 1.0f;

    float zoom_ = 1, ox_ = 0, oy_ = 0; // screen = canvas * zoom + o
    bool  fitted_ = true;
    Rect  last_view_{};

    enum class Owner : uint8_t { None, Pen, Mouse, Touch } grab_owner_ = Owner::None, stroke_owner_ = Owner::None;
    Grab     grab_{};
    bool     pen_down_ = false, mouse_down_ = false, mouse_pan_ = false;
    float    pan_x_ = 0, pan_y_ = 0;
    bool     pen_pan_ = false, erasing_ = false;
    int32_t  grab_touch_ = -1;

    struct Finger { float x, y; };
    std::map<int32_t, Finger> fingers_; // on the drawing
    float                     undo_zoom_ = 1, undo_ox_ = 0, undo_oy_ = 0;
    bool                      undo_fitted_ = true;

    // Docked: pointer driven by the tablet's panel.
    float                     cur_x_ = 0, cur_y_ = 0;
    bool                      cur_shown_ = false;
    std::map<int32_t, Finger> pad_fingers_;
    float                     pad_travel_ = 0;
    uint64_t                  pad_t0_     = 0;
    size_t                    pad_most_   = 0;

    std::string message_;
    uint64_t    message_until_ = 0;
    int         service_[3]    = {-1, -1, -1};
};

} // namespace brians_tablet::shell
