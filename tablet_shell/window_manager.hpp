#pragma once
#include "desktop_dock_mode.hpp"
#include "geometry.hpp"
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace brians_tablet::shell {

enum class Snap : uint8_t { None, Left, Right, Maximized };

struct Placement {
    int  id;
    Rect frame;   // title bar included
    Rect content; // without the title bar
    bool decorated;
    bool focused;
};

// One set of windows, three ways to lay it out:
//   handheld - the front window fills the screen;
//   keyboard - the two most recent windows share the screen;
//   dock     - free windows that move, resize, snap, minimize and overlap.
// Free positions are stored as fractions of the work area. They survive undocking, and a
// different monitor gets the same arrangement at its own size.
class WindowManager {
public:
    int open(std::string title, float fx, float fy, float fw, float fh, int min_w = 320, int min_h = 240) {
        windows_.push_back({next_id_, std::move(title), fx, fy, fw, fh, min_w, min_h, Snap::None, false});
        return next_id_++;
    }

    void close(int id) { std::erase_if(windows_, [&](const Window& w) { return w.id == id; }); }

    // To the front, and back from minimized.
    void focus(int id) {
        for (size_t i = 0; i < windows_.size(); ++i)
            if (windows_[i].id == id) {
                Window w    = std::move(windows_[i]);
                w.minimized = false;
                windows_.erase(windows_.begin() + std::ptrdiff_t(i));
                windows_.push_back(std::move(w));
                return;
            }
    }

    void minimize(int id) {
        if (Window* w = find(id)) w->minimized = true;
    }
    void snap(int id, Snap s) {
        if (Window* w = find(id)) w->snap = s;
    }
    void toggle_maximized(int id) {
        if (Window* w = find(id)) w->snap = w->snap == Snap::Maximized ? Snap::None : Snap::Maximized;
    }

    // Where the divider sits in keyboard mode.
    void set_split(float ratio) { split_ = std::clamp(ratio, 0.25f, 0.75f); }

    void set_frame(int id, const Rect& f, const Rect& work) {
        Window* w = find(id);
        if (!w || work.empty()) return;
        w->snap = Snap::None;
        w->fx = float(f.x - work.x) / float(work.w);
        w->fy = float(f.y - work.y) / float(work.h);
        w->fw = float(f.w) / float(work.w);
        w->fh = float(f.h) / float(work.h);
    }

    [[nodiscard]] int focused() const {
        for (size_t i = windows_.size(); i-- > 0;)
            if (!windows_[i].minimized) return windows_[i].id;
        return 0;
    }
    [[nodiscard]] bool minimized(int id) const {
        const Window* w = find(id);
        return w && w->minimized;
    }
    [[nodiscard]] Snap snap_state(int id) const {
        const Window* w = find(id);
        return w ? w->snap : Snap::None;
    }
    [[nodiscard]] const std::string& title(int id) const {
        static const std::string none;
        const Window* w = find(id);
        return w ? w->title : none;
    }

    // Visible windows, back to front. scale turns min sizes into pixels.
    [[nodiscard]] std::vector<Placement> layout(TabletFormFactorMode mode, const Rect& work, int title_h,
                                                float scale = 1.0f) const {
        std::vector<Placement> out;
        std::vector<const Window*> shown;
        for (const Window& w : windows_)
            if (!w.minimized) shown.push_back(&w);
        if (shown.empty() || work.empty()) return out;
        const int front = shown.back()->id;

        if (mode == TabletFormFactorMode::HandheldTouch) {
            out.push_back({front, work, work, false, true});
        } else if (mode == TabletFormFactorMode::MagneticKeyboard) {
            if (shown.size() == 1) {
                out.push_back(decorated(front, work, title_h, true));
            } else {
                // Sides go by window age, not focus, so that nothing jumps when you click across.
                const Window *a = shown[shown.size() - 2], *b = shown.back();
                if (a->id > b->id) std::swap(a, b);
                const int left = int(float(work.w) * split_);
                out.push_back(decorated(a->id, {work.x, work.y, left, work.h}, title_h, a->id == front));
                out.push_back(decorated(b->id, {work.x + left, work.y, work.w - left, work.h}, title_h, b->id == front));
            }
        } else {
            for (const Window* w : shown) out.push_back(decorated(w->id, free_frame(*w, work, scale), title_h, w->id == front));
        }
        return out;
    }

private:
    struct Window {
        int         id;
        std::string title;
        float       fx, fy, fw, fh;
        int         min_w, min_h;
        Snap        snap;
        bool        minimized;
    };

    static Placement decorated(int id, const Rect& f, int title_h, bool focused) {
        return {id, f, {f.x, f.y + title_h, f.w, std::max(0, f.h - title_h)}, true, focused};
    }

    static Rect free_frame(const Window& w, const Rect& work, float scale) {
        const int half = work.w / 2;
        switch (w.snap) {
        case Snap::Maximized: return work;
        case Snap::Left: return {work.x, work.y, half, work.h};
        case Snap::Right: return {work.x + half, work.y, work.w - half, work.h};
        case Snap::None: break;
        }
        Rect f;
        f.w = std::clamp(int(std::lround(w.fw * float(work.w))), std::min(int(float(w.min_w) * scale), work.w), work.w);
        f.h = std::clamp(int(std::lround(w.fh * float(work.h))), std::min(int(float(w.min_h) * scale), work.h), work.h);
        // Part of the title bar must always stay where it can be grabbed.
        const int grab = std::min(int(80 * scale), f.w);
        f.x = std::clamp(work.x + int(std::lround(w.fx * float(work.w))), work.x + grab - f.w, work.right() - grab);
        f.y = std::clamp(work.y + int(std::lround(w.fy * float(work.h))), work.y,
                         std::max(work.y, work.bottom() - int(40 * scale)));
        return f;
    }

    Window* find(int id) {
        for (auto& w : windows_)
            if (w.id == id) return &w;
        return nullptr;
    }
    const Window* find(int id) const { return const_cast<WindowManager*>(this)->find(id); }

    std::vector<Window> windows_; // back to front
    int                 next_id_ = 1;
    float               split_   = 0.64f;
};

} // namespace brians_tablet::shell
