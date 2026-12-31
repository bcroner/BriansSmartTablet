#include "tablet_ui.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

namespace brians_tablet::shell {
namespace {

using Mode = TabletFormFactorMode;

struct Palette {
    Color desk, panel, title, title_front, control, control_on, text, dim, accent, on_accent, line;
};
constexpr Palette kDark{{17, 20, 26},    {30, 34, 43},    {38, 43, 54},    {52, 59, 75},  {48, 54, 68}, {46, 93, 168},
                        {232, 236, 243}, {154, 164, 181}, {110, 168, 255}, {255, 255, 255}, {62, 70, 87}};
constexpr Palette kLight{{205, 211, 220}, {246, 247, 250}, {228, 232, 239}, {204, 215, 235}, {226, 230, 238}, {44, 98, 189},
                         {26, 31, 41},    {92, 102, 120},  {44, 98, 189},   {255, 255, 255}, {198, 205, 216}};

constexpr Color kSwatches[] = {{24, 28, 36},   {214, 48, 49},  {232, 126, 32}, {243, 196, 48},
                               {46, 160, 90},  {38, 128, 214}, {120, 76, 190}, {255, 255, 255}};

constexpr float kPanelAspect = 1.6f; // the tablet's own 2560 x 1600 panel

Color from_hsv(float h, float s, float v) {
    const auto f = [&](float n) {
        const float k = std::fmod(n + h * 6.0f, 6.0f);
        return uint8_t(std::lround(255.0f * v * (1.0f - s * std::clamp(std::min(k, 4.0f - k), 0.0f, 1.0f))));
    };
    return {f(5), f(3), f(1)};
}

void to_hsv(Color c, float& h, float& s, float& v) {
    const float r = float(c.r) / 255, g = float(c.g) / 255, b = float(c.b) / 255;
    v             = std::max({r, g, b});
    const float d = v - std::min({r, g, b});
    if (d <= 0) {
        s = 0; // grey has no hue; keep the old one
        return;
    }
    s = d / v;
    h = v == r ? (g - b) / d : v == g ? 2 + (b - r) / d : 4 + (r - g) / d;
    h = (h < 0 ? h + 6 : h) / 6;
}

// The brush slider is logarithmic: 0.1x to 8x.
float brush_to_slider(float b) { return std::log(b / 0.1f) / std::log(80.0f); }
float slider_to_brush(float s) { return 0.1f * std::pow(80.0f, s); }

} // namespace

TabletUi::TabletUi(int width, int height, std::unique_ptr<Canvas> canvas, Host host)
    : canvas_(std::move(canvas)), host_(std::move(host)) {
    wm_.open("Canvas", 0.02f, 0.03f, 0.66f, 0.92f, 480, 360);
    wm_.open("Layers", 0.70f, 0.03f, 0.28f, 0.52f, 300, 420);
    wm_.open("Studio", 0.70f, 0.57f, 0.28f, 0.38f, 300, 380);
    wm_.focus(kLayersWindow); // what keyboard mode shows beside the drawing
    wm_.focus(kCanvasWindow);
    shell_.on_change([this](const DisplayProfile&, const DisplayProfile&) { relayout(); });
    resize(width, height);
}

TabletFormFactorMode TabletUi::mode() const noexcept {
    return manual_mode_ == 0 ? shell_.profile().mode : Mode(manual_mode_ - 1);
}

void TabletUi::cycle_mode() {
    manual_mode_ = (manual_mode_ + 1) % 4;
    relayout();
}

void TabletUi::resize(int width, int height) {
    surface_.resize(width, height);
    relayout();
}

void TabletUi::set_theme(Theme t) {
    theme_ = t;
    invalidate_all();
}

void TabletUi::set_message(std::string text, uint64_t now_ms, uint64_t for_ms) {
    message_       = std::move(text);
    message_until_ = now_ms + for_ms;
    relayout();
}

void TabletUi::tick(uint64_t now_ms) {
    if (!message_.empty() && now_ms >= message_until_) {
        message_.clear();
        relayout();
    }
}

void TabletUi::set_service_status(int asset_generator, int flix, int gaming) {
    const int next[3] = {asset_generator, flix, gaming};
    if (std::equal(next, next + 3, service_)) return;
    std::copy(next, next + 3, service_);
    relayout();
}

// --- layout -------------------------------------------------------------------------------------

void TabletUi::relayout() {
    const int w = surface_.width(), h = surface_.height();
    if (w <= 0 || h <= 0) return;
    const bool hand = mode() == Mode::HandheldTouch;
    // Fingers need bigger targets than a mouse on a monitor at arm's length.
    scale_ = mode() == Mode::UsbCExternalMonitor ? std::clamp(float(h) / 1200.0f, 0.75f, 4.0f)
                                                 : std::clamp(std::min(float(w) / 1280.0f, float(h) / 800.0f), 0.6f, 4.0f);
    const int bar = dp(hand ? 56 : 44);
    bar_rect_     = {0, h - bar, w, bar};
    work_         = {0, 0, w, h - bar};

    const Rect before = canvas_view();
    wins_.clear();
    for (const Placement& p : wm_.layout(mode(), work_, dp(34), scale_)) {
        Win win{.p = p, .widgets = {}, .view = {}};
        if (p.id == kCanvasWindow) build_canvas_window(win);
        else if (p.id == kLayersWindow) build_layers_window(win);
        else build_studio_window(win);
        wins_.push_back(std::move(win));
    }
    build_bar();
    place_view(before);
    invalidate_all();
}

// Keeps the same spot of the drawing in the middle when its window changes.
void TabletUi::place_view(const Rect& before) {
    const Rect now = canvas_view();
    if (now.empty()) return;
    if (last_view_.empty() || fitted_) {
        last_view_ = now;
        fit_view();
        return;
    }
    const Rect was = before.empty() ? last_view_ : before;
    ox_ += float(now.x) + float(now.w) / 2 - (float(was.x) + float(was.w) / 2);
    oy_ += float(now.y) + float(now.h) / 2 - (float(was.y) + float(was.h) / 2);
    last_view_ = now;
}

void TabletUi::fit_view() {
    const Rect v = canvas_view();
    fitted_      = true;
    if (v.empty()) return;
    zoom_ = 0.97f * std::min(float(v.w) / float(canvas_->width()), float(v.h) / float(canvas_->height()));
    ox_   = float(v.x) + (float(v.w) - float(canvas_->width()) * zoom_) / 2;
    oy_   = float(v.y) + (float(v.h) - float(canvas_->height()) * zoom_) / 2;
    invalidate(v);
}

void TabletUi::zoom_at(float x, float y, float factor) {
    const float z = std::clamp(zoom_ * factor, 0.02f, 32.0f);
    ox_ = x - (x - ox_) * z / zoom_;
    oy_ = y - (y - oy_) * z / zoom_;
    zoom_   = z;
    fitted_ = false;
    invalidate(canvas_view());
}

Rect TabletUi::canvas_view() const {
    for (const Win& w : wins_)
        if (w.p.id == kCanvasWindow) return w.view;
    return {};
}

void TabletUi::build_canvas_window(Win& w) {
    const Rect c    = w.p.content;
    const int  pad  = dp(8), btn = dp(mode() == Mode::UsbCExternalMonitor ? 32 : 40);
    int        x    = c.x + pad, y = c.y + pad;
    const auto next = [&](int width) {
        if (x + width > c.right() - pad && x > c.x + pad) {
            x = c.x + pad;
            y += btn + pad;
        }
        const Rect r{x, y, std::min(width, std::max(0, c.w - 2 * pad)), btn};
        x += width + dp(6);
        return r;
    };
    const auto button = [&](const char* label, Act a, int arg, bool on, bool enabled = true) {
        const int width = int(surface_.text_width(dp(15), label)) + dp(24);
        w.widgets.push_back({.r = next(width), .kind = Kind::Button, .act = a, .arg = arg, .label = label, .on = on, .enabled = enabled});
    };
    button("Pen", Act::Tool, int(Tool::Pen), tool_ == Tool::Pen);
    button("Eraser", Act::Tool, int(Tool::Eraser), tool_ == Tool::Eraser);
    button("Hand", Act::Tool, int(Tool::Hand), tool_ == Tool::Hand);
    x += dp(6);
    w.widgets.push_back({.r = next(dp(170)), .kind = Kind::Slider, .act = Act::Brush, .label = "Size", .value = brush_to_slider(brush_)});
    x += dp(6);
    for (int i = 0; i < int(std::size(kSwatches)); ++i)
        w.widgets.push_back({.r = next(btn), .kind = Kind::Swatch, .act = Act::Swatch, .arg = i, .on = kSwatches[i] == color_, .color = kSwatches[i]});
    x += dp(6);
    button("Undo", Act::Undo, 0, false, canvas_->can_undo());
    button("Redo", Act::Redo, 0, false, canvas_->can_redo());
    button("Fit", Act::Fit, 0, false);
    button("Save PNG", Act::Export, 0, false);
    const int top = y + btn + pad;
    w.view        = {c.x, top, c.w, std::max(0, c.bottom() - top)};
}

void TabletUi::build_layers_window(Win& w) {
    const Rect c   = w.p.content;
    const int  pad = dp(12), row = dp(40), gap = dp(6);
    const int  x = c.x + pad, width = std::max(0, c.w - 2 * pad);
    int        y = c.y + pad;
    const auto label = [&](Kind k, std::string s, int h) {
        w.widgets.push_back({.r = {x, y, width, h}, .kind = k, .label = std::move(s)});
        y += h;
    };
    const auto buttons = [&](std::initializer_list<std::tuple<const char*, Act, bool>> list) {
        const int each = (width - gap * int(list.size() - 1)) / int(list.size());
        int       bx   = x;
        for (const auto& [text, a, enabled] : list) {
            w.widgets.push_back({.r = {bx, y, each, row}, .kind = Kind::Button, .act = a, .label = text, .enabled = enabled});
            bx += each + gap;
        }
        y += row + gap;
    };

    label(Kind::Heading, "Color", dp(28));
    w.widgets.push_back({.r = {x, y, row, 3 * dp(32)}, .kind = Kind::Swatch, .color = color_});
    const Act   acts[]   = {Act::Hue, Act::Sat, Act::Val};
    const char* names[]  = {"Hue", "Saturation", "Brightness"};
    const float values[] = {hue_, sat_, val_};
    for (int i = 0; i < 3; ++i) {
        w.widgets.push_back({.r = {x + row + pad, y, std::max(0, width - row - pad), dp(28)}, .kind = Kind::Slider, .act = acts[i], .label = names[i], .value = values[i]});
        y += dp(32);
    }
    y += dp(10);

    const auto   layers = canvas_->layers();
    const int    active = canvas_->active_layer();
    const size_t n      = layers.size();
    size_t       at     = 0;
    for (size_t i = 0; i < n; ++i)
        if (layers[i].id == active) at = i;
    label(Kind::Heading, "Layers", dp(28));
    w.widgets.push_back({.r = {x, y, width, dp(28)}, .kind = Kind::Slider, .act = Act::LayerOpacity, .arg = active, .label = "Opacity", .value = layers[at].opacity});
    y += dp(28) + gap;
    buttons({{"Add", Act::LayerAdd, n < size_t(Canvas::kMaxLayers)}, {"Delete", Act::LayerRemove, n > 1}, {"Clear", Act::LayerClear, true}});
    buttons({{"Move up", Act::LayerUp, at + 1 < n}, {"Move down", Act::LayerDown, at > 0}});

    // Top layer first. If they do not all fit, keep the active one in sight.
    const int fits  = std::max(1, (c.bottom() - pad - y + gap) / (row + gap));
    const int index = int(n - 1 - at);
    const int first = std::clamp(index - fits + 1, 0, std::max(0, int(n) - fits));
    for (int i = first; i < std::min(int(n), first + fits); ++i) {
        const auto& l = layers[n - 1 - size_t(i)];
        w.widgets.push_back({.r = {x, y, row, row}, .kind = Kind::Eye, .act = Act::LayerVisible, .arg = l.id, .label = "eye " + l.name, .on = l.visible});
        w.widgets.push_back({.r = {x + row + gap, y, width - row - gap, row}, .kind = Kind::Row, .act = Act::LayerSelect, .arg = l.id, .label = l.name, .on = l.id == active, .enabled = l.visible});
        y += row + gap;
    }
}

void TabletUi::build_studio_window(Win& w) {
    const Rect  c   = w.p.content;
    const int   pad = dp(12), row = dp(40), gap = dp(10);
    const int   x = c.x + pad, width = std::max(0, c.w - 2 * pad);
    const int   card = std::min(dp(122), (c.h - 2 * pad - 2 * gap) / 3);
    int         y = c.y + pad;
    const struct { const char *name, *what, *button; Act act; int service; } cards[] = {
        {"BriansAssetGenerator", "Turn this drawing into a 3D model", "Make 3D model", Act::MakeModel, 0},
        {"BriansFlix", "Films and series", "Open BriansFlix", Act::OpenFlix, 1},
        {"GenerativeGaming", "This tablet as the controller", "Open controller", Act::OpenGaming, 2}};
    for (const auto& k : cards) {
        w.widgets.push_back({.r = {x, y, width, card}, .kind = Kind::Card});
        const int in = dp(12);
        w.widgets.push_back({.r = {x + in, y + dp(8), width - 2 * in, dp(24)}, .kind = Kind::Heading, .label = k.name});
        const int   s    = service_[k.service];
        std::string what = k.what;
        if (s == 0) what += " - not running";
        w.widgets.push_back({.r = {x + in, y + dp(32), width - 2 * in, dp(22)}, .kind = Kind::Label, .label = what});
        // Under the text, or beside it when the window is too short for that.
        const bool beside = card < dp(108);
        const int  bw     = std::min(width - 2 * in, dp(beside ? 130 : 190));
        const Rect at     = beside ? Rect{x + width - in - bw, y + (card - std::min(row, card)) / 2, bw, std::min(row, card)}
                                   : Rect{x + in, y + card - row - dp(8), bw, row};
        if (beside)
            for (size_t i = w.widgets.size() - 2; i < w.widgets.size(); ++i) w.widgets[i].r.w = std::max(0, at.x - in / 2 - w.widgets[i].r.x);
        w.widgets.push_back({.r = at, .kind = Kind::Button, .act = k.act, .label = k.button, .enabled = s != 0});
        y += card + gap;
    }
}

void TabletUi::build_bar() {
    bar_.clear();
    const int pad = dp(6), h = bar_rect_.h - 2 * pad, y = bar_rect_.y + pad;
    int       x = pad;
    const int front = wm_.focused();
    for (const int id : {kCanvasWindow, kLayersWindow, kStudioWindow}) {
        const int width = dp(120);
        bar_.push_back({.r = {x, y, width, h}, .kind = Kind::Button, .act = Act::Focus, .arg = id, .label = wm_.title(id), .on = id == front});
        x += width + pad;
    }
    static constexpr const char* names[] = {"Handheld", "Keyboard", "Desktop"};
    const std::string            label   = std::string(manual_mode_ == 0 ? "Auto: " : "") + names[size_t(mode())];
    const int                    width   = int(surface_.text_width(dp(15), "Auto: Handheld")) + dp(28);
    const Rect                   r{bar_rect_.right() - pad - width, y, width, h};
    bar_.push_back({.r = r, .kind = Kind::Button, .act = Act::Mode, .label = label});
    if (!message_.empty()) bar_.push_back({.r = {x + pad, y, std::max(0, r.x - x - 2 * pad), h}, .kind = Kind::Label, .label = message_});
}

bool TabletUi::find_widget(const std::string& label, Rect& out) const {
    const auto look = [&](const std::vector<Widget>& ws) {
        for (const Widget& w : ws)
            if (w.act != Act::None && w.label == label) {
                out = w.r;
                return true;
            }
        return false;
    };
    for (size_t i = wins_.size(); i-- > 0;)
        if (look(wins_[i].widgets)) return true;
    return look(bar_);
}

// --- actions ------------------------------------------------------------------------------------

void TabletUi::set_tool(Tool t) {
    tool_ = t;
    relayout();
}
void TabletUi::set_color(Color c) {
    color_ = c;
    to_hsv(c, hue_, sat_, val_);
    if (tool_ != Tool::Pen) tool_ = Tool::Pen;
    relayout();
}
void TabletUi::set_brush(float scale) {
    brush_ = std::clamp(scale, 0.1f, 8.0f);
    relayout();
}

void TabletUi::act(Act a, int arg, float value) {
    const int layer = canvas_->active_layer();
    if (stroke_owner_ != Owner::None) return; // not in the middle of a line
    switch (a) {
    case Act::None: return;
    case Act::Tool: set_tool(Tool(arg)); return;
    case Act::Brush: set_brush(slider_to_brush(value)); return;
    case Act::Swatch: set_color(kSwatches[arg]); return;
    case Act::Undo: canvas_->undo(); break;
    case Act::Redo: canvas_->redo(); break;
    case Act::Fit: fit_view(); break;
    case Act::Export:
        if (host_.export_png) host_.export_png();
        return;
    case Act::LayerSelect: canvas_->set_active_layer(arg); break;
    case Act::LayerVisible:
        for (const auto& l : canvas_->layers())
            if (l.id == arg) canvas_->set_layer_visible(arg, !l.visible);
        break;
    case Act::LayerOpacity: canvas_->set_layer_opacity(arg, value); break;
    case Act::LayerAdd: canvas_->add_layer(); break;
    case Act::LayerRemove: canvas_->remove_layer(layer); break;
    case Act::LayerUp: canvas_->move_layer(layer, 1); break;
    case Act::LayerDown: canvas_->move_layer(layer, -1); break;
    case Act::LayerClear: canvas_->clear_layer(layer); break;
    case Act::Hue:
    case Act::Sat:
    case Act::Val:
        (a == Act::Hue ? hue_ : a == Act::Sat ? sat_ : val_) = value;
        color_ = from_hsv(hue_, sat_, val_);
        break;
    case Act::MakeModel:
        if (host_.make_model) host_.make_model();
        return;
    case Act::OpenFlix:
        if (host_.open_url) host_.open_url("http://localhost:8400");
        return;
    case Act::OpenGaming:
        if (host_.open_url) host_.open_url("http://localhost:8081/controller");
        return;
    case Act::Focus:
        // On a desktop, clicking the front window's button puts it away.
        if (mode() == Mode::UsbCExternalMonitor && wm_.focused() == arg) wm_.minimize(arg);
        else wm_.focus(arg);
        break;
    case Act::Mode: cycle_mode(); return;
    case Act::WinMin: wm_.minimize(arg); break;
    case Act::WinMax: wm_.toggle_maximized(arg); break;
    }
    relayout();
}

bool TabletUi::key(char k, bool ctrl, bool shift) {
    if (ctrl) {
        switch (k) {
        case 'z': act(shift ? Act::Redo : Act::Undo, 0, 0); return true;
        case 'y': act(Act::Redo, 0, 0); return true;
        case 's': act(Act::Export, 0, 0); return true;
        default: return false;
        }
    }
    switch (k) {
    case 'b': set_tool(Tool::Pen); return true;
    case 'e': set_tool(Tool::Eraser); return true;
    case 'h': set_tool(Tool::Hand); return true;
    case '[': set_brush(brush_ / 1.2f); return true;
    case ']': set_brush(brush_ * 1.2f); return true;
    case '0': act(Act::Fit, 0, 0); return true;
    default: return false;
    }
}

void TabletUi::snap_focused(Snap s) {
    if (mode() != Mode::UsbCExternalMonitor) return;
    wm_.snap(wm_.focused(), s);
    relayout();
}

// --- buttons, sliders and windows ---------------------------------------------------------------

TabletUi::Win* TabletUi::window_at(float x, float y) {
    for (size_t i = wins_.size(); i-- > 0;)
        if (wins_[i].p.frame.contains(x, y)) return &wins_[i];
    return nullptr;
}

bool TabletUi::ui_down(float x, float y) {
    grab_          = {};
    const auto hit = [&](const std::vector<Widget>& ws, int window) {
        for (const Widget& w : ws) {
            if (w.act == Act::None || !w.r.contains(x, y)) continue;
            if (!w.enabled && w.kind != Kind::Row) return true;
            grab_ = {.what = w.kind == Kind::Slider ? Grab::What::Slider : Grab::What::Press, .window = window, .act = w.act, .arg = w.arg, .r = w.r};
            if (w.kind == Kind::Slider) ui_move(x, y);
            return true;
        }
        return false;
    };
    if (bar_rect_.contains(x, y)) {
        hit(bar_, 0);
        return true;
    }
    Win* w = window_at(x, y);
    if (!w) return true; // the desktop
    const Placement p = w->p;

    // The divider between two windows.
    if (mode() == Mode::MagneticKeyboard && wins_.size() == 2) {
        const float edge = float(std::max(wins_[0].p.frame.x, wins_[1].p.frame.x));
        if (std::fabs(x - edge) < float(dp(7)) && y < float(p.content.y)) {
            grab_ = {.what = Grab::What::Split};
            return true;
        }
    }
    if (!p.focused) {
        wm_.focus(p.id);
        relayout();
        w = window_at(x, y);
        if (!w) return true;
    }
    if (w->p.decorated && mode() == Mode::UsbCExternalMonitor) {
        const Rect f = w->p.frame;
        const int  g = dp(18);
        if (Rect{f.right() - g, f.bottom() - g, g, g}.contains(x, y)) {
            grab_ = {.what = Grab::What::Resize, .window = p.id, .dx = float(f.right()) - x, .dy = float(f.bottom()) - y};
            return true;
        }
        if (y < float(w->p.content.y)) {
            const int b = w->p.content.y - f.y;
            if (x >= float(f.right() - b)) grab_ = {.what = Grab::What::Press, .act = Act::WinMax, .arg = p.id, .r = {f.right() - b, f.y, b, b}};
            else if (x >= float(f.right() - 2 * b)) grab_ = {.what = Grab::What::Press, .act = Act::WinMin, .arg = p.id, .r = {f.right() - 2 * b, f.y, b, b}};
            else grab_ = {.what = Grab::What::Move, .window = p.id, .dx = x - float(f.x), .dy = y - float(f.y)};
            return true;
        }
    }
    if (hit(w->widgets, p.id)) return true;
    return !w->view.contains(x, y);
}

void TabletUi::ui_move(float x, float y) {
    switch (grab_.what) {
    case Grab::What::Slider: {
        const float pad = float(dp(8));
        act(grab_.act, grab_.arg, std::clamp((x - float(grab_.r.x) - pad) / std::max(1.0f, float(grab_.r.w) - 2 * pad), 0.0f, 1.0f));
        break;
    }
    case Grab::What::Split:
        wm_.set_split((x - float(work_.x)) / float(work_.w));
        relayout();
        break;
    case Grab::What::Move:
    case Grab::What::Resize:
        for (const Win& w : wins_) {
            if (w.p.id != grab_.window) continue;
            Rect f = w.p.frame;
            if (grab_.what == Grab::What::Resize) {
                f.w = std::max(dp(300), int(x + grab_.dx) - f.x);
                f.h = std::max(dp(240), int(y + grab_.dy) - f.y);
            } else {
                const Rect was = f;
                if (int(x - grab_.dx) == f.x && int(y - grab_.dy) == f.y) return;
                if (wm_.snap_state(w.p.id) != Snap::None) { // pulled off the edge: back to a free size
                    wm_.snap(w.p.id, Snap::None);
                    for (const Placement& p : wm_.layout(mode(), work_, dp(34), scale_))
                        if (p.id == w.p.id) f = p.frame;
                    grab_.dx *= float(f.w) / float(std::max(1, was.w));
                }
                f.x = int(x - grab_.dx);
                f.y = int(y - grab_.dy);
            }
            wm_.set_frame(w.p.id, f, work_);
            break;
        }
        relayout();
        break;
    default: break;
    }
}

void TabletUi::ui_up(float x, float y) {
    const Grab g = std::exchange(grab_, {});
    if (g.what == Grab::What::Press && g.r.contains(x, y)) act(g.act, g.arg, 0);
    if (g.what == Grab::What::Move) {
        const float edge = float(dp(6));
        const Snap  s    = y <= edge ? Snap::Maximized : x <= edge ? Snap::Left : x >= float(work_.right()) - edge ? Snap::Right : Snap::None;
        if (s != Snap::None) {
            wm_.snap(g.window, s);
            relayout();
        }
    }
}

// --- ink ----------------------------------------------------------------------------------------

void TabletUi::to_screen(float cx, float cy, float& sx, float& sy) const {
    sx = cx * zoom_ + ox_;
    sy = cy * zoom_ + oy_;
}

InkPoint TabletUi::ink(float x, float y, const StrokeOutput& o) const {
    // Pressure makes the eraser wider, never weaker: half-erased lines look like dirt.
    return {(x - ox_) / zoom_, (y - oy_) / zoom_, o.stroke_width_px * brush_ * (erasing_ ? 2.0f : 1.0f), erasing_ ? 1.0f : o.opacity};
}

Rect TabletUi::screen_rect(const Rect& c) const {
    if (c.empty()) return {};
    const int x0 = int(std::floor(float(c.x) * zoom_ + ox_)) - 1, y0 = int(std::floor(float(c.y) * zoom_ + oy_)) - 1;
    const int x1 = int(std::ceil(float(c.right()) * zoom_ + ox_)) + 1, y1 = int(std::ceil(float(c.bottom()) * zoom_ + oy_)) + 1;
    return Rect{x0, y0, x1 - x0, y1 - y0}.intersect(canvas_view());
}

void TabletUi::ink_changed(const Rect& c) { invalidate(screen_rect(c)); }

void TabletUi::stroke_begin(float x, float y, const StrokeOutput& o, bool erase, uint64_t t) {
    erasing_ = erase || tool_ == Tool::Eraser;
    if (!canvas_->begin_stroke(color_, erasing_)) return;
    // The filter works in canvas pixels, the hand in screen pixels: scale its sensitivity.
    filter_ = StrokeFilter(6.0, 0.02 * double(zoom_));
    filter_.begin(ink(x, y, o), t, [&](const InkPoint& p) { ink_changed(canvas_->stroke_to(p)); });
}
void TabletUi::stroke_add(float x, float y, const StrokeOutput& o, uint64_t t) {
    if (!canvas_->stroking()) return;
    filter_.add(ink(x, y, o), t, [&](const InkPoint& p) { ink_changed(canvas_->stroke_to(p)); });
}
void TabletUi::stroke_end() {
    stroke_owner_ = Owner::None;
    if (!canvas_->stroking()) return;
    filter_.end([&](const InkPoint& p) { ink_changed(canvas_->stroke_to(p)); });
    const bool could_undo = canvas_->can_undo(), could_redo = canvas_->can_redo();
    canvas_->end_stroke();
    if (could_undo != canvas_->can_undo() || could_redo != canvas_->can_redo()) relayout();
}
void TabletUi::stroke_cancel() {
    stroke_owner_ = Owner::None;
    ink_changed(canvas_->cancel_stroke());
}

void TabletUi::pen(const PenInput& p) {
    const float w = float(std::max(1, surface_.width())), h = float(std::max(1, surface_.height()));
    if (p.in_range) {
        const StrokeOutput o = engine_.process_sample({PointerKind::ActiveStylus, p.x / w, p.y / h, p.pressure, p.tilt_x, p.tilt_y, p.t_us});
        engine_.drain_retracted([&](int32_t) { drop_touches(); });
        if (o.accepted) {
            if (!pen_down_) {
                pen_down_ = true;
                if (stroke_owner_ != Owner::None || grab_owner_ != Owner::None) return;
                if (ui_down(p.x, p.y)) {
                    grab_owner_ = Owner::Pen;
                } else if (tool_ == Tool::Hand && !p.eraser) {
                    pen_pan_ = true;
                    pan_x_   = p.x;
                    pan_y_   = p.y;
                } else {
                    stroke_owner_ = Owner::Pen;
                    stroke_begin(p.x, p.y, o, p.eraser, p.t_us);
                }
            } else if (stroke_owner_ == Owner::Pen) {
                stroke_add(p.x, p.y, o, p.t_us);
            } else if (grab_owner_ == Owner::Pen) {
                ui_move(p.x, p.y);
            } else if (pen_pan_) {
                ox_ += p.x - pan_x_;
                oy_ += p.y - pan_y_;
                pan_x_  = p.x;
                pan_y_  = p.y;
                fitted_ = false;
                invalidate(canvas_view());
            }
            return;
        }
    }
    if (pen_down_) {
        pen_down_ = pen_pan_ = false;
        if (stroke_owner_ == Owner::Pen) stroke_end();
        if (grab_owner_ == Owner::Pen) {
            grab_owner_ = Owner::None;
            ui_up(p.x, p.y);
        }
    }
    if (!p.in_range) engine_.lift_stylus();
}

// A hand that turned out to be a palm: put everything it did back.
void TabletUi::drop_touches() {
    if (!fingers_.empty()) {
        zoom_   = undo_zoom_;
        ox_     = undo_ox_;
        oy_     = undo_oy_;
        fitted_ = undo_fitted_;
        fingers_.clear();
        invalidate(canvas_view());
    }
    if (grab_owner_ == Owner::Touch) {
        grab_owner_ = Owner::None;
        grab_       = {};
        grab_touch_ = -1;
    }
}

void TabletUi::touch(const TouchInput& t) {
    if (t.phase == TouchPhase::Up) {
        engine_.release_contact(t.id);
        fingers_.erase(t.id);
        if (grab_owner_ == Owner::Touch && grab_touch_ == t.id) {
            grab_owner_ = Owner::None;
            grab_touch_ = -1;
            ui_up(t.x, t.y);
        }
        return;
    }
    const float w = float(std::max(1, surface_.width())), h = float(std::max(1, surface_.height()));
    const StrokeOutput o = engine_.process_sample({t.firmware_palm ? PointerKind::PalmContact : PointerKind::FingerTouch, t.x / w, t.y / h,
                                                   0.5f, 0, 0, t.t_us, t.id, t.major_mm, t.minor_mm});
    engine_.drain_retracted([&](int32_t) { drop_touches(); });
    if (!o.accepted) return;

    if (t.phase == TouchPhase::Down) {
        if (fingers_.empty() && grab_owner_ == Owner::None && ui_down(t.x, t.y)) {
            grab_owner_ = Owner::Touch;
            grab_touch_ = t.id;
            return;
        }
        if (grab_owner_ != Owner::None || !canvas_view().contains(t.x, t.y)) return;
        if (fingers_.empty()) {
            undo_zoom_ = zoom_, undo_ox_ = ox_, undo_oy_ = oy_, undo_fitted_ = fitted_;
        }
        if (fingers_.size() < 2) fingers_[t.id] = {t.x, t.y};
        return;
    }
    if (grab_owner_ == Owner::Touch && grab_touch_ == t.id) {
        ui_move(t.x, t.y);
        return;
    }
    const auto it = fingers_.find(t.id);
    if (it == fingers_.end()) return;
    if (fingers_.size() == 1) {
        ox_ += t.x - it->second.x;
        oy_ += t.y - it->second.y;
    } else {
        const Finger& other = fingers_.begin() == it ? std::next(it)->second : fingers_.begin()->second;
        const float   was   = std::hypot(it->second.x - other.x, it->second.y - other.y);
        const float   now   = std::hypot(t.x - other.x, t.y - other.y);
        if (was > 1 && now > 1) zoom_at((it->second.x + other.x) / 2, (it->second.y + other.y) / 2, now / was);
        ox_ += (t.x - it->second.x) / 2;
        oy_ += (t.y - it->second.y) / 2;
    }
    fitted_    = false;
    it->second = {t.x, t.y};
    invalidate(canvas_view());
}

void TabletUi::mouse_button(float x, float y, bool down, bool pan_button, uint64_t t) {
    if (down) {
        if (mouse_down_ || mouse_pan_ || grab_owner_ != Owner::None || stroke_owner_ != Owner::None) return;
        if (pan_button) {
            const Win* w = window_at(x, y);
            if (!w || !w->view.contains(x, y)) return;
        } else {
            mouse_down_ = true;
            if (ui_down(x, y)) {
                grab_owner_ = Owner::Mouse;
                return;
            }
        }
        if (pan_button || tool_ == Tool::Hand) {
            mouse_pan_ = true;
            pan_x_     = x;
            pan_y_     = y;
            return;
        }
        stroke_owner_ = Owner::Mouse;
        stroke_begin(x, y, {true, 8.0f, 1.0f}, false, t);
        return;
    }
    mouse_down_ = mouse_pan_ = false;
    if (stroke_owner_ == Owner::Mouse) {
        stroke_add(x, y, {true, 8.0f, 1.0f}, t);
        stroke_end();
    }
    if (grab_owner_ == Owner::Mouse) {
        grab_owner_ = Owner::None;
        ui_up(x, y);
    }
}

void TabletUi::mouse_move(float x, float y, uint64_t t) {
    if (stroke_owner_ == Owner::Mouse) stroke_add(x, y, {true, 8.0f, 1.0f}, t);
    else if (grab_owner_ == Owner::Mouse) ui_move(x, y);
    else if (mouse_pan_) {
        ox_ += x - pan_x_;
        oy_ += y - pan_y_;
        pan_x_  = x;
        pan_y_  = y;
        fitted_ = false;
        invalidate(canvas_view());
    }
}

void TabletUi::wheel(float x, float y, float steps) {
    const Win* w = window_at(x, y);
    if (w && w->view.contains(x, y) && stroke_owner_ == Owner::None) zoom_at(x, y, std::pow(1.15f, std::clamp(steps, -5.0f, 5.0f)));
}

// --- the tablet as pen surface and trackpad ------------------------------------------------------

void TabletUi::pad_pen(PenInput p) {
    // The largest area of the panel's own shape inside the view, so that circles stay round.
    const Rect  v = canvas_view();
    const float w = std::min(float(v.w), float(v.h) * kPanelAspect), h = w / kPanelAspect;
    p.x = float(v.x) + (float(v.w) - w) / 2 + p.x * w;
    p.y = float(v.y) + (float(v.h) - h) / 2 + p.y * h;
    move_cursor(p.x, p.y);
    if (v.empty()) p.pressure = 0;
    else if (wm_.focused() != kCanvasWindow && p.pressure > 0 && !pen_down_) { // the drawing may be covered
        wm_.focus(kCanvasWindow);
        relayout();
    }
    pen(p);
}

void TabletUi::move_cursor(float x, float y) {
    const int s = dp(28);
    if (cur_shown_) invalidate({int(cur_x_) - 2, int(cur_y_) - 2, s, s});
    cur_x_     = std::clamp(x, 0.0f, float(std::max(0, surface_.width() - 1)));
    cur_y_     = std::clamp(y, 0.0f, float(std::max(0, surface_.height() - 1)));
    cur_shown_ = true;
    invalidate({int(cur_x_) - 2, int(cur_y_) - 2, s, s});
}

void TabletUi::pad_touch(TouchInput t) {
    constexpr float kTapTravel = 0.012f; // of the panel's width
    constexpr uint64_t kTapUs  = 250000;
    if (t.phase == TouchPhase::Up) {
        engine_.release_contact(t.id);
        if (pad_fingers_.erase(t.id) && pad_fingers_.empty() && pad_most_ == 1 && pad_travel_ < kTapTravel && t.t_us - pad_t0_ < kTapUs) {
            // Buttons act on a tap. A tap on the drawing leaves nothing: ink comes from the pen.
            if (grab_owner_ == Owner::None && stroke_owner_ == Owner::None && ui_down(cur_x_, cur_y_)) ui_up(cur_x_, cur_y_);
        }
        return;
    }
    const StrokeOutput o = engine_.process_sample({t.firmware_palm ? PointerKind::PalmContact : PointerKind::FingerTouch, t.x, t.y, 0.5f, 0, 0,
                                                   t.t_us, t.id, t.major_mm, t.minor_mm});
    engine_.drain_retracted([&](int32_t id) { pad_fingers_.erase(id); });
    if (!o.accepted) return;
    if (t.phase == TouchPhase::Down) {
        if (pad_fingers_.empty()) {
            pad_t0_     = t.t_us;
            pad_travel_ = 0;
            pad_most_   = 0;
            if (!cur_shown_) move_cursor(float(surface_.width()) / 2, float(surface_.height()) / 2);
        }
        pad_fingers_[t.id] = {t.x, t.y};
        pad_most_          = std::max(pad_most_, pad_fingers_.size());
        return;
    }
    const auto it = pad_fingers_.find(t.id);
    if (it == pad_fingers_.end()) return;
    const float dx = t.x - it->second.x, dy = t.y - it->second.y;
    it->second     = {t.x, t.y};
    pad_travel_ += std::hypot(dx, dy);
    const float sx = dx * float(surface_.width()) * 0.8f, sy = dy / kPanelAspect * float(surface_.width()) * 0.8f;
    if (pad_fingers_.size() == 1) {
        move_cursor(cur_x_ + sx, cur_y_ + sy);
    } else if (stroke_owner_ == Owner::None) { // two fingers slide the drawing
        ox_ += sx / 2;
        oy_ += sy / 2;
        fitted_ = false;
        invalidate(canvas_view());
    }
}

// --- painting -----------------------------------------------------------------------------------

Rect TabletUi::render() {
    // Take back last frame's guess about where the pen is going, and make a new one.
    invalidate(ghost_);
    ghost_ = {};
    InkPoint from, to;
    if (stroke_owner_ == Owner::Pen && canvas_->stroking() && !erasing_) {
        from = filter_.predict(0);
        to   = filter_.predict(8.0f);
        const float r = to.width / 2 + 2;
        ghost_ = screen_rect({int(std::min(from.x, to.x) - r), int(std::min(from.y, to.y) - r),
                              int(std::fabs(from.x - to.x) + 2 * r) + 2, int(std::fabs(from.y - to.y) + 2 * r) + 2});
        invalidate(ghost_);
    }
    const Rect r = dirty_.intersect({0, 0, surface_.width(), surface_.height()});
    dirty_       = {};
    if (r.empty()) return r;
    paint(r);
    if (!ghost_.empty() && !wins_.empty() && wins_.back().p.id == kCanvasWindow) {
        surface_.set_clip(ghost_.intersect(r));
        float x0, y0, x1, y1;
        to_screen(from.x, from.y, x0, y0);
        to_screen(to.x, to.y, x1, y1);
        const float width = to.width * zoom_;
        surface_.line(x0, y0, x1, y1, width, width * 0.8f, color_, to.opacity);
    }
    if (cur_shown_ && mode() == Mode::UsbCExternalMonitor) {
        surface_.set_clip(r);
        const float s = float(dp(16));
        for (const auto& [c, grow] : {std::pair{Color{255, 255, 255}, 3.0f}, {Color{20, 20, 24}, 0.0f}}) {
            const float k = scale_ * 2.2f + grow;
            surface_.line(cur_x_ + 1, cur_y_ + 1, cur_x_ + 1, cur_y_ + s, k, k, c);
            surface_.line(cur_x_ + 1, cur_y_ + 1, cur_x_ + s * 0.72f, cur_y_ + s * 0.72f, k, k, c);
            surface_.line(cur_x_ + 1, cur_y_ + s, cur_x_ + s * 0.72f, cur_y_ + s * 0.72f, k, k, c);
        }
    }
    surface_.set_clip({0, 0, surface_.width(), surface_.height()});
    return r;
}

void TabletUi::paint(const Rect& region) {
    const Palette& c = theme_ == Theme::Dark ? kDark : kLight;
    // Common case while drawing: the change lies inside the front window's drawing area.
    const bool only_ink = !wins_.empty() && wins_.back().view.intersect(region) == region;
    if (!only_ink) {
        surface_.set_clip(region.intersect(work_));
        surface_.fill(work_, c.desk);
    }
    for (const Win& w : wins_) {
        if (only_ink && &w != &wins_.back()) continue;
        const Rect clip = region.intersect(w.p.frame).intersect(work_);
        if (clip.empty()) continue;
        surface_.set_clip(clip);
        if (!only_ink) {
            surface_.fill(w.p.content, c.panel);
            if (w.p.decorated) {
                const Rect f = w.p.frame;
                const Rect title{f.x, f.y, f.w, w.p.content.y - f.y};
                surface_.fill(title, w.p.focused ? c.title_front : c.title);
                const int ts = dp(15), ty = title.y + (title.h - dp(18)) / 2, b = title.h;
                surface_.text(float(f.x + dp(12)), float(ty), ts, w.p.focused ? c.text : c.dim, wm_.title(w.p.id), float(f.right() - 2 * b));
                if (mode() == Mode::UsbCExternalMonitor) {
                    const float cy = float(title.y) + float(b) / 2, d = float(dp(5)), lw = std::max(1.5f, scale_ * 1.5f);
                    const float mx = float(f.right() - b) - float(b) / 2, xx = float(f.right()) - float(b) / 2;
                    surface_.line(mx - d, cy + d, mx + d, cy + d, lw, lw, c.text);
                    for (const auto& [x0, y0, x1, y1] : {std::array{-d, -d, d, -d}, {d, -d, d, d}, {d, d, -d, d}, {-d, d, -d, -d}})
                        surface_.line(xx + x0, cy + y0, xx + x1, cy + y1, lw, lw, c.text);
                }
            }
            for (const Widget& k : w.widgets) paint_widget(k, clip);
        }
        if (!w.view.empty()) {
            surface_.set_clip(clip.intersect(w.view));
            paint_canvas(w.view);
        }
        if (!only_ink && w.p.decorated) { // a thin edge, so that overlapping windows stay apart
            surface_.set_clip(clip);
            const Rect f = w.p.frame;
            surface_.fill({f.x, f.y, f.w, 1}, c.line);
            surface_.fill({f.x, f.bottom() - 1, f.w, 1}, c.line);
            surface_.fill({f.x, f.y, 1, f.h}, c.line);
            surface_.fill({f.right() - 1, f.y, 1, f.h}, c.line);
            if (mode() == Mode::UsbCExternalMonitor)
                for (const int d : {5, 10}) {
                    const float x = float(f.right() - dp(3)), y = float(f.bottom() - dp(3)), k = float(dp(float(d)));
                    surface_.line(x - k, y, x, y - k, scale_ * 1.5f, scale_ * 1.5f, c.dim);
                }
        }
    }
    const Rect bar = region.intersect(bar_rect_);
    if (!bar.empty()) {
        surface_.set_clip(bar);
        surface_.fill(bar_rect_, c.panel);
        surface_.fill({bar_rect_.x, bar_rect_.y, bar_rect_.w, 1}, c.line);
        for (const Widget& k : bar_) paint_widget(k, bar);
    }
}

void TabletUi::paint_widget(const Widget& w, const Rect& clip) {
    if (clip.intersect(w.r).empty()) return;
    const Palette& c  = theme_ == Theme::Dark ? kDark : kLight;
    const int      ts = dp(15);
    const float    fx = float(w.r.x), fy = float(w.r.y), fw = float(w.r.w), fh = float(w.r.h);
    const float    ty = fy + (fh - float(dp(18))) / 2;
    const float    round = float(dp(8));
    switch (w.kind) {
    case Kind::Button: {
        surface_.round_rect(w.r, round, w.on ? c.control_on : c.control, w.enabled ? 1.0f : 0.45f);
        const float tw = surface_.text_width(ts, w.label);
        surface_.text(fx + std::max(4.0f, (fw - tw) / 2), ty, ts, !w.enabled ? c.dim : w.on ? c.on_accent : c.text, w.label, fx + fw);
        break;
    }
    case Kind::Row:
        surface_.round_rect(w.r, round, w.on ? c.control_on : c.control);
        surface_.text(fx + float(dp(12)), ty, ts, w.on ? c.on_accent : w.enabled ? c.text : c.dim, w.label, fx + fw - float(dp(8)));
        break;
    case Kind::Slider: {
        const float pad = float(dp(8)), y = fy + fh - float(dp(9)), k = fx + pad + (fw - 2 * pad) * std::clamp(w.value, 0.0f, 1.0f);
        const float lw = float(dp(4));
        surface_.text(fx + pad, fy - float(dp(1)), dp(12), c.dim, w.label, fx + fw);
        surface_.line(fx + pad, y, fx + fw - pad, y, lw, lw, c.control);
        surface_.line(fx + pad, y, k, y, lw, lw, c.accent);
        surface_.circle(k, y, float(dp(7)), c.accent);
        break;
    }
    case Kind::Swatch: {
        const Rect  in = w.r.inset(dp(5));
        if (w.on) surface_.round_rect(w.r.inset(dp(1)), round, c.accent);
        surface_.round_rect(w.r.inset(dp(4)), round * 0.8f, w.on ? c.panel : c.line);
        surface_.round_rect(in, round * 0.7f, w.color);
        break;
    }
    case Kind::Eye: {
        surface_.round_rect(w.r, round, c.control);
        const float cx = fx + fw / 2, cy = fy + fh / 2, r = float(dp(9)), lw = scale_ * 1.8f;
        const Color ink = w.on ? c.text : c.dim;
        for (const float s : {-1.0f, 1.0f}) {
            float px = cx - r, py = cy;
            for (int i = 1; i <= 8; ++i) {
                const float a = float(i) / 8, nx = cx - r + 2 * r * a, ny = cy + s * std::sin(a * 3.14159f) * r * 0.62f;
                surface_.line(px, py, nx, ny, lw, lw, ink);
                px = nx;
                py = ny;
            }
        }
        if (w.on) surface_.circle(cx, cy, float(dp(3)), ink);
        else surface_.line(cx - r * 0.8f, cy + r * 0.8f, cx + r * 0.8f, cy - r * 0.8f, lw, lw, ink);
        break;
    }
    case Kind::Card: surface_.round_rect(w.r, float(dp(10)), c.title); break;
    case Kind::Heading: surface_.text(fx, fy, dp(17), c.text, w.label, fx + fw); break;
    case Kind::Label: surface_.text(fx, fy + (fh - float(dp(16))) / 2, dp(14), c.dim, w.label, fx + fw); break;
    }
}

void TabletUi::paint_canvas(const Rect& view) {
    const Rect     r    = surface_.clip().intersect(view);
    const Palette& c    = theme_ == Theme::Dark ? kDark : kLight;
    const uint32_t desk = Surface::pack(c.desk);
    if (r.empty()) return;
    const int cw = canvas_->width(), ch = canvas_->height();

    // Look the merged tiles up first; after that, painting only reads and can use several threads.
    const float inv = 1.0f / zoom_;
    const int   t   = Canvas::kTile;
    const auto  cell = [&](float s, float o, int max) { return std::clamp(int(std::floor((s - o) * inv)), 0, max - 1) / t; };
    const int   tx0 = std::max(0, cell(float(r.x) - 1, ox_, cw) - (zoom_ < 1 ? 1 : 0)), tx1 = std::min((cw - 1) / t, cell(float(r.right()) + 1, ox_, cw) + 1);
    const int   ty0 = std::max(0, cell(float(r.y) - 1, oy_, ch) - (zoom_ < 1 ? 1 : 0)), ty1 = std::min((ch - 1) / t, cell(float(r.bottom()) + 1, oy_, ch) + 1);
    const int   cols = tx1 - tx0 + 1;
    std::vector<const uint8_t*> tiles(size_t(cols) * size_t(ty1 - ty0 + 1));
    for (int ty = ty0; ty <= ty1; ++ty)
        for (int tx = tx0; tx <= tx1; ++tx) {
            const Canvas::Tile* p = canvas_->flat_tile(tx, ty);
            tiles[size_t(ty - ty0) * size_t(cols) + size_t(tx - tx0)] = p ? p->data() : nullptr;
        }
    static constexpr uint8_t none[4]{};
    const auto at = [&](int x, int y) -> const uint8_t* {
        x = std::clamp(x, 0, cw - 1);
        y = std::clamp(y, 0, ch - 1);
        const int tx = x / t, ty = y / t;
        if (tx < tx0 || tx > tx1 || ty < ty0 || ty > ty1) return none;
        const uint8_t* p = tiles[size_t(ty - ty0) * size_t(cols) + size_t(tx - tx0)];
        return p ? p + (size_t(y % t) * size_t(t) + size_t(x % t)) * 4 : none;
    };
    const bool nearest = zoom_ >= 3.0f || std::fabs(zoom_ - 1.0f) < 1e-4f;
    // Zoomed out, one screen pixel covers several canvas pixels: average more of them.
    const int n = zoom_ >= 0.5f ? 1 : zoom_ >= 0.25f ? 2 : 3;

    const auto rows = [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            uint32_t*   out = surface_.row(y);
            const float cy  = (float(y) + 0.5f - oy_) * inv;
            for (int x = r.x; x < r.right(); ++x) {
                const float cx = (float(x) + 0.5f - ox_) * inv;
                if (cx < 0 || cy < 0 || cx >= float(cw) || cy >= float(ch)) {
                    out[x] = desk;
                    continue;
                }
                uint32_t p[4]{};
                if (nearest) {
                    const uint8_t* s = at(int(cx), int(cy));
                    for (int k = 0; k < 4; ++k) p[k] = s[k];
                } else {
                    for (int sy = 0; sy < n; ++sy)
                        for (int sx = 0; sx < n; ++sx) {
                            const float ux = cx + ((float(sx) + 0.5f) / float(n) - 0.5f) * inv - 0.5f;
                            const float uy = cy + ((float(sy) + 0.5f) / float(n) - 0.5f) * inv - 0.5f;
                            const int   ix = int(std::floor(ux)), iy = int(std::floor(uy));
                            const uint32_t fx = uint32_t((ux - float(ix)) * 256.0f), fy = uint32_t((uy - float(iy)) * 256.0f);
                            const uint8_t *a = at(ix, iy), *b = at(ix + 1, iy), *d = at(ix, iy + 1), *e = at(ix + 1, iy + 1);
                            if (a == none && b == none && d == none && e == none) continue;
                            for (int k = 0; k < 4; ++k)
                                p[k] += ((a[k] * (256 - fx) + b[k] * fx) * (256 - fy) + (d[k] * (256 - fx) + e[k] * fx) * fy + 32768) >> 16;
                        }
                    if (n > 1)
                        for (uint32_t& v : p) v = (v + uint32_t(n * n) / 2) / uint32_t(n * n);
                }
                const uint32_t paper = 255 - std::min(p[3], 255u);
                out[x] = std::min(p[0] + paper, 255u) | std::min(p[1] + paper, 255u) << 8 | std::min(p[2] + paper, 255u) << 16 | 0xFF000000u;
            }
        }
    };
    const int workers = int(std::clamp<unsigned>(std::thread::hardware_concurrency(), 1, 8));
    if (workers == 1 || int64_t(r.w) * r.h < 200000) {
        rows(r.y, r.bottom());
        return;
    }
    std::vector<std::thread> pool;
    for (int i = 0; i < workers; ++i) pool.emplace_back(rows, r.y + r.h * i / workers, r.y + r.h * (i + 1) / workers);
    for (auto& th : pool) th.join();
}

} // namespace brians_tablet::shell
