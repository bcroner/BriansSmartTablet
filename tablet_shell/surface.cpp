#include "surface.hpp"
#include <algorithm>
#include <cmath>

namespace brians_tablet::shell {
namespace {
#include "font_data.inc"

int glyph_index(char ch) {
    const int c = static_cast<unsigned char>(ch);
    return c >= 32 && c < 127 ? c - 32 : '?' - 32;
}
} // namespace

void Surface::resize(int w, int h) {
    w_ = std::max(w, 0);
    h_ = std::max(h, 0);
    px_.assign(size_t(w_) * size_t(h_), 0xFF000000u);
    clip_ = {0, 0, w_, h_};
}

void Surface::blend(uint32_t& d, Color c, uint32_t a) const noexcept {
    const uint32_t k  = 255 - a;
    const auto     ch = [&](uint32_t s, int shift) { return ((s * a + ((d >> shift) & 255) * k + 127) / 255) << shift; };
    d = 0xFF000000u | ch(c.r, 0) | ch(c.g, 8) | ch(c.b, 16);
}

void Surface::fill(const Rect& rect, Color c, float alpha) {
    const Rect     r = rect.intersect(clip_);
    const uint32_t a = uint32_t(std::clamp(alpha, 0.0f, 1.0f) * 255.0f + 0.5f);
    for (int y = r.y; y < r.bottom(); ++y) {
        uint32_t* p = row(y);
        if (a == 255) std::fill(p + r.x, p + r.right(), pack(c));
        else
            for (int x = r.x; x < r.right(); ++x) blend(p[x], c, a);
    }
}

void Surface::round_rect(const Rect& rect, float radius, Color c, float alpha) {
    const Rect  r    = rect.intersect(clip_);
    const float half = float(std::min(rect.w, rect.h)) * 0.5f;
    radius           = std::clamp(radius, 0.0f, std::max(half, 0.0f));
    const float x0 = float(rect.x) + radius, x1 = float(rect.right()) - radius;
    const float y0 = float(rect.y) + radius, y1 = float(rect.bottom()) - radius;
    for (int y = r.y; y < r.bottom(); ++y) {
        uint32_t*   p  = row(y);
        const float cy = float(y) + 0.5f, dy = cy - std::clamp(cy, y0, y1);
        for (int x = r.x; x < r.right(); ++x) {
            const float cx = float(x) + 0.5f, dx = cx - std::clamp(cx, x0, x1);
            float       cover = 1.0f;
            if (dx != 0.0f && dy != 0.0f) cover = std::clamp(radius + 0.5f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
            if (const auto a = uint32_t(cover * alpha * 255.0f + 0.5f)) blend(p[x], c, std::min(a, 255u));
        }
    }
}

void Surface::circle(float cx, float cy, float radius, Color c, float alpha) {
    line(cx, cy, cx, cy, radius * 2, radius * 2, c, alpha);
}

void Surface::line(float ax, float ay, float bx, float by, float wa, float wb, Color c, float alpha) {
    const float ra = wa * 0.5f, rb = wb * 0.5f, pad = std::max(ra, rb) + 1.0f;
    const Rect  box = Rect{int(std::floor(std::min(ax, bx) - pad)), int(std::floor(std::min(ay, by) - pad)),
                          int(std::ceil(std::fabs(ax - bx) + 2 * pad)) + 1, int(std::ceil(std::fabs(ay - by) + 2 * pad)) + 1}
                         .intersect(clip_);
    const float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
    for (int y = box.y; y < box.bottom(); ++y) {
        uint32_t* p = row(y);
        for (int x = box.x; x < box.right(); ++x) {
            const float qx = float(x) + 0.5f - ax, qy = float(y) + 0.5f - ay;
            const float t     = len2 > 0 ? std::clamp((qx * dx + qy * dy) / len2, 0.0f, 1.0f) : 0.0f;
            const float d     = std::hypot(qx - t * dx, qy - t * dy);
            const float cover = std::clamp(ra + t * (rb - ra) + 0.5f - d, 0.0f, 1.0f);
            if (const auto a = uint32_t(cover * alpha * 255.0f + 0.5f)) blend(p[x], c, std::min(a, 255u));
        }
    }
}

// Shrinks the 40 px master by averaging the area under each target pixel.
const Surface::Glyph& Surface::glyph(int size_px, int index) {
    auto& set = glyphs_[size_px];
    if (set.empty()) set.resize(95);
    Glyph& g = set[size_t(index)];
    if (!g.cover.empty()) return g;

    const FontGlyph& f    = kFontGlyphs[index];
    const float      step = float(kFontSize) / float(size_px);
    g.w = int(std::ceil(float(f.width) / step)) + 1;
    g.h = int(std::ceil(float(kFontHeight) / step));
    g.cover.assign(size_t(g.w) * size_t(g.h), 0);
    const auto at = [&](int x, int y) -> float {
        if (x < 0 || y < 0 || x >= f.width || y >= kFontHeight) return 0;
        const int i = f.offset + y * f.width + x;
        return float((kFontData[i / 2] >> (i % 2 * 4)) & 15) * 17.0f;
    };
    for (int y = 0; y < g.h; ++y)
        for (int x = 0; x < g.w; ++x) {
            const float x0 = float(x) * step, x1 = x0 + step, y0 = float(y) * step, y1 = y0 + step;
            float       sum = 0;
            for (int sy = int(y0); float(sy) < y1; ++sy)
                for (int sx = int(x0); float(sx) < x1; ++sx)
                    sum += at(sx, sy) * (std::min(x1, float(sx + 1)) - std::max(x0, float(sx))) *
                           (std::min(y1, float(sy + 1)) - std::max(y0, float(sy)));
            g.cover[size_t(y) * size_t(g.w) + size_t(x)] = uint8_t(std::min(255.0f, sum / (step * step) + 0.5f));
        }
    return g;
}

float Surface::text(float x, float y, int size_px, Color c, std::string_view s, float max_x) {
    if (size_px < 4) return x;
    const float k = float(size_px) / float(kFontSize);
    for (const char ch : s) {
        const int    i = glyph_index(ch);
        const float  adv = kFontGlyphs[i].advance * k;
        if (x + adv > max_x) break;
        const Glyph& g  = glyph(size_px, i);
        const int    ox = int(std::lround(x - 2.0f * k)), oy = int(std::lround(y));
        const Rect   r  = Rect{ox, oy, g.w, g.h}.intersect(clip_);
        for (int py = r.y; py < r.bottom(); ++py) {
            uint32_t* p = row(py);
            for (int px = r.x; px < r.right(); ++px)
                if (const uint32_t a = g.cover[size_t(py - oy) * size_t(g.w) + size_t(px - ox)]) blend(p[px], c, a);
        }
        x += adv;
    }
    return x;
}

float Surface::text_width(int size_px, std::string_view s) const {
    float w = 0;
    for (const char ch : s) w += kFontGlyphs[glyph_index(ch)].advance;
    return w * float(size_px) / float(kFontSize);
}

} // namespace brians_tablet::shell
