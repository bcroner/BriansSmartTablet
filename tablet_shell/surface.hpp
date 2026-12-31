#pragma once
#include "canvas.hpp"
#include "geometry.hpp"
#include <cstdint>
#include <map>
#include <string_view>
#include <vector>

namespace brians_tablet::shell {

// A block of RGBA pixels (red in the lowest byte) and the few things the shell draws with.
class Surface {
public:
    void resize(int w, int h);

    [[nodiscard]] int             width() const noexcept { return w_; }
    [[nodiscard]] int             height() const noexcept { return h_; }
    [[nodiscard]] const uint32_t* data() const noexcept { return px_.data(); }
    [[nodiscard]] uint32_t*       row(int y) noexcept { return &px_[size_t(y) * size_t(w_)]; }

    void               set_clip(const Rect& r) noexcept { clip_ = r.intersect({0, 0, w_, h_}); }
    [[nodiscard]] Rect clip() const noexcept { return clip_; }

    void fill(const Rect& r, Color c, float alpha = 1.0f);
    void round_rect(const Rect& r, float radius, Color c, float alpha = 1.0f);
    void circle(float cx, float cy, float radius, Color c, float alpha = 1.0f);
    void line(float x0, float y0, float x1, float y1, float width0, float width1, Color c, float alpha = 1.0f);

    // y is the top of the line. Returns the x after the last letter. Text stops before max_x.
    float               text(float x, float y, int size_px, Color c, std::string_view s, float max_x = 1e9f);
    [[nodiscard]] float text_width(int size_px, std::string_view s) const;

    [[nodiscard]] static constexpr uint32_t pack(Color c) noexcept {
        return uint32_t(c.r) | uint32_t(c.g) << 8 | uint32_t(c.b) << 16 | 0xFF000000u;
    }

private:
    struct Glyph {
        int                  w = 0, h = 0;
        std::vector<uint8_t> cover;
    };
    const Glyph& glyph(int size_px, int index);
    void         blend(uint32_t& d, Color c, uint32_t a) const noexcept;

    int                                w_ = 0, h_ = 0;
    std::vector<uint32_t>              px_;
    Rect                               clip_{};
    std::map<int, std::vector<Glyph>>  glyphs_;
};

} // namespace brians_tablet::shell
