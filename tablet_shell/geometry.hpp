#pragma once
#include <algorithm>

namespace brians_tablet::shell {

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;

    [[nodiscard]] bool empty() const noexcept { return w <= 0 || h <= 0; }
    [[nodiscard]] int  right() const noexcept { return x + w; }
    [[nodiscard]] int  bottom() const noexcept { return y + h; }
    [[nodiscard]] bool contains(float px, float py) const noexcept {
        return px >= float(x) && py >= float(y) && px < float(right()) && py < float(bottom());
    }
    [[nodiscard]] Rect intersect(const Rect& o) const noexcept {
        const int l = std::max(x, o.x), t = std::max(y, o.y);
        const int r = std::min(right(), o.right()), b = std::min(bottom(), o.bottom());
        return r > l && b > t ? Rect{l, t, r - l, b - t} : Rect{};
    }
    [[nodiscard]] Rect unite(const Rect& o) const noexcept {
        if (empty()) return o;
        if (o.empty()) return *this;
        const int l = std::min(x, o.x), t = std::min(y, o.y);
        return {l, t, std::max(right(), o.right()) - l, std::max(bottom(), o.bottom()) - t};
    }
    [[nodiscard]] Rect inset(int d) const noexcept { return {x + d, y + d, w - 2 * d, h - 2 * d}; }
    bool operator==(const Rect&) const = default;
};

} // namespace brians_tablet::shell
