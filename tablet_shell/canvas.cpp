#include "canvas.hpp"
#include "image_io.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace brians_tablet::shell {
namespace {

constexpr uint32_t div255(uint32_t v) noexcept { return (v + 128 + ((v + 128) >> 8)) >> 8; }

template <class T> std::unique_ptr<T> clone(const std::unique_ptr<T>& p) { return p ? std::make_unique<T>(*p) : nullptr; }

bool all_clear(const Canvas::Tile& t) {
    return std::all_of(t.begin(), t.end(), [](uint8_t v) { return v == 0; });
}

} // namespace

Canvas::Canvas(int width, int height)
    : width_(std::clamp(width, 1, kMaxSide)), height_(std::clamp(height, 1, kMaxSide)),
      cols_((width_ + kTile - 1) / kTile), rows_((height_ + kTile - 1) / kTile),
      flat_(size_t(cols_) * size_t(rows_)), flat_dirty_(size_t(cols_) * size_t(rows_), 0) {
    add_layer("Layer 1");
    undo_.clear();
    undo_bytes_ = 0;
    revision_   = 0;
}

Canvas::Layer* Canvas::find(int id) {
    for (auto& l : layers_)
        if (l->id == id) return l.get();
    return nullptr;
}
const Canvas::Layer* Canvas::find(int id) const { return const_cast<Canvas*>(this)->find(id); }

void Canvas::touch_all() {
    std::fill(flat_dirty_.begin(), flat_dirty_.end(), uint8_t(1));
    ++revision_;
}
void Canvas::touch_layer(const Layer& l) {
    for (size_t i = 0; i < l.tiles.size(); ++i)
        if (l.tiles[i]) flat_dirty_[i] = 1;
    ++revision_;
}

std::vector<Canvas::LayerInfo> Canvas::layers() const {
    std::vector<LayerInfo> out;
    for (const auto& l : layers_) out.push_back({l->id, l->name, l->visible, l->opacity});
    return out;
}

bool Canvas::set_active_layer(int id) {
    if (stroking_ || !find(id)) return false;
    active_ = id;
    return true;
}

int Canvas::add_layer(std::string name) {
    if (stroking_ || layers_.size() >= size_t(kMaxLayers)) return 0;
    auto l   = std::make_unique<Layer>();
    l->id    = next_id_++;
    l->name  = name.empty() ? "Layer " + std::to_string(l->id) : std::move(name);
    l->tiles.resize(flat_.size());
    size_t at = layers_.size();
    for (size_t i = 0; i < layers_.size(); ++i)
        if (layers_[i]->id == active_) at = i + 1;
    Edit inverse{.kind = Edit::Kind::RemoveLayer, .layer = l->id, .position = at, .active = active_};
    const int id = l->id;
    layers_.insert(layers_.begin() + std::ptrdiff_t(at), std::move(l));
    active_ = id;
    record(std::move(inverse));
    ++revision_;
    return id;
}

bool Canvas::remove_layer(int id) {
    if (stroking_ || layers_.size() < 2 || !find(id)) return false;
    size_t at = 0;
    while (layers_[at]->id != id) ++at;
    const int next = active_ == id ? layers_[at > 0 ? at - 1 : 1]->id : active_;
    record(apply({.kind = Edit::Kind::RemoveLayer, .layer = id, .position = at, .active = next}));
    return true;
}

bool Canvas::move_layer(int id, int delta) {
    if (stroking_) return false;
    for (size_t i = 0; i < layers_.size(); ++i) {
        if (layers_[i]->id != id) continue;
        const std::ptrdiff_t to = std::ptrdiff_t(i) + delta;
        if (delta == 0 || to < 0 || to >= std::ptrdiff_t(layers_.size())) return false;
        auto l = std::move(layers_[i]);
        layers_.erase(layers_.begin() + std::ptrdiff_t(i));
        layers_.insert(layers_.begin() + to, std::move(l));
        touch_all();
        return true;
    }
    return false;
}

bool Canvas::set_layer_visible(int id, bool visible) {
    Layer* l = find(id);
    if (!l || stroking_) return false;
    if (l->visible != visible) {
        l->visible = visible;
        touch_layer(*l);
    }
    return true;
}

bool Canvas::set_layer_opacity(int id, float opacity) {
    Layer* l = find(id);
    if (!l || !std::isfinite(opacity)) return false;
    opacity = std::clamp(opacity, 0.0f, 1.0f);
    if (l->opacity != opacity) {
        l->opacity = opacity;
        touch_layer(*l);
    }
    return true;
}

bool Canvas::clear_layer(int id) {
    Layer* l = find(id);
    if (!l || stroking_) return false;
    Edit e{.kind = Edit::Kind::Paint, .layer = id};
    for (size_t i = 0; i < l->tiles.size(); ++i)
        if (l->tiles[i]) e.tiles.emplace_back(int(i), nullptr);
    if (e.tiles.empty()) return false;
    record(apply(std::move(e)));
    return true;
}

bool Canvas::begin_stroke(Color color, bool erase) {
    const Layer* l = find(active_);
    if (stroking_ || !l || !l->visible) return false;
    stroking_      = true;
    erase_         = erase;
    color_         = color;
    has_last_      = false;
    stroke_bounds_ = {};
    stroke_tiles_.clear();
    return true;
}

Rect Canvas::stroke_to(const InkPoint& p) {
    if (!stroking_ || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.width) || !std::isfinite(p.opacity))
        return {};
    const InkPoint a = has_last_ ? last_ : p;
    last_     = p;
    has_last_ = true;

    // One capsule from the last point to this one, with radius and opacity running along it.
    const float ra = std::max(a.width, 0.0f) * 0.5f, rb = std::max(p.width, 0.0f) * 0.5f;
    const float pad = std::max(ra, rb) + 1.0f;
    const auto  lo  = [](float v, int max) { return int(std::floor(std::clamp(v, 0.0f, float(max)))); };
    const auto  hi  = [](float v, int max) { return int(std::ceil(std::clamp(v, 0.0f, float(max)))); };
    const int x0 = lo(std::min(a.x, p.x) - pad, width_), x1 = hi(std::max(a.x, p.x) + pad, width_);
    const int y0 = lo(std::min(a.y, p.y) - pad, height_), y1 = hi(std::max(a.y, p.y) + pad, height_);
    const Rect box{x0, y0, x1 - x0, y1 - y0};
    if (box.empty()) return {};

    Layer&      layer = *find(active_);
    const float dx = p.x - a.x, dy = p.y - a.y, len2 = dx * dx + dy * dy;

    for (int ty = y0 / kTile; ty <= (y1 - 1) / kTile; ++ty) {
        for (int tx = x0 / kTile; tx <= (x1 - 1) / kTile; ++tx) {
            const int  ti = ty * cols_ + tx;
            const Rect r  = box.intersect({tx * kTile, ty * kTile, kTile, kTile});
            TilePtr&   dst = layer.tiles[size_t(ti)];
            if (erase_ && !dst) continue;
            StrokeTile* st = nullptr;

            for (int y = r.y; y < r.bottom(); ++y) {
                for (int x = r.x; x < r.right(); ++x) {
                    const float qx = float(x) + 0.5f - a.x, qy = float(y) + 0.5f - a.y;
                    const float t  = len2 > 0 ? std::clamp((qx * dx + qy * dy) / len2, 0.0f, 1.0f) : 0.0f;
                    const float ex = qx - t * dx, ey = qy - t * dy;
                    const float rad = ra + t * (rb - ra);
                    const float d2 = ex * ex + ey * ey, reach = rad + 0.5f;
                    if (d2 >= reach * reach) continue;
                    float cover = std::min(reach - std::sqrt(d2), 1.0f);
                    if (rad < 0.5f) cover *= rad * 2.0f; // thinner than a pixel: fainter, not wider
                    const float   alpha = cover * std::clamp(a.opacity + t * (p.opacity - a.opacity), 0.0f, 1.0f);
                    const uint8_t m     = uint8_t(std::lround(alpha * 255.0f));
                    if (m == 0) continue;

                    if (!st) {
                        st = &stroke_tiles_[ti];
                        if (!st->mask) {
                            st->mask   = std::make_unique<std::array<uint8_t, size_t(kTile) * kTile>>();
                            st->before = clone(dst);
                        }
                        if (!dst) dst = std::make_unique<Tile>();
                        flat_dirty_[size_t(ti)] = 1;
                    }
                    const size_t px   = size_t(y - ty * kTile) * kTile + size_t(x - tx * kTile);
                    uint8_t&     mask = (*st->mask)[px];
                    if (m <= mask) continue;
                    mask = m;

                    static constexpr uint8_t none[4]{};
                    const uint8_t* was  = st->before ? &(*st->before)[px * 4] : none;
                    uint8_t*       now  = &(*dst)[px * 4];
                    const uint32_t keep = 255u - m;
                    if (erase_) {
                        for (int c = 0; c < 4; ++c) now[c] = uint8_t(div255(was[c] * keep));
                    } else {
                        now[0] = uint8_t(div255(uint32_t(color_.r) * m + was[0] * keep));
                        now[1] = uint8_t(div255(uint32_t(color_.g) * m + was[1] * keep));
                        now[2] = uint8_t(div255(uint32_t(color_.b) * m + was[2] * keep));
                        now[3] = uint8_t(div255(255u * m + was[3] * keep));
                    }
                }
            }
        }
    }
    stroke_bounds_ = stroke_bounds_.unite(box);
    ++revision_;
    return box;
}

void Canvas::end_stroke() {
    if (!stroking_) return;
    stroking_ = false;
    Edit   e{.kind = Edit::Kind::Paint, .layer = active_};
    Layer& layer = *find(active_);
    for (auto& [ti, st] : stroke_tiles_) {
        TilePtr& now = layer.tiles[size_t(ti)];
        if (erase_ && now && all_clear(*now)) now.reset();
        e.tiles.emplace_back(ti, std::move(st.before));
    }
    stroke_tiles_.clear();
    if (!e.tiles.empty()) record(std::move(e));
}

Rect Canvas::cancel_stroke() {
    if (!stroking_) return {};
    stroking_    = false;
    Layer& layer = *find(active_);
    for (auto& [ti, st] : stroke_tiles_) {
        layer.tiles[size_t(ti)] = std::move(st.before);
        flat_dirty_[size_t(ti)] = 1;
    }
    stroke_tiles_.clear();
    ++revision_;
    return std::exchange(stroke_bounds_, {});
}

Canvas::Edit Canvas::apply(Edit e) {
    Edit inv{.kind = e.kind, .layer = e.layer, .position = e.position, .active = active_};
    switch (e.kind) {
    case Edit::Kind::Paint: {
        Layer& l = *find(e.layer);
        for (auto& [ti, tile] : e.tiles) {
            inv.tiles.emplace_back(ti, std::exchange(l.tiles[size_t(ti)], std::move(tile)));
            flat_dirty_[size_t(ti)] = 1;
        }
        active_ = e.layer;
        break;
    }
    case Edit::Kind::RemoveLayer:
        inv.kind   = Edit::Kind::InsertLayer;
        inv.stored = std::move(layers_[e.position]);
        layers_.erase(layers_.begin() + std::ptrdiff_t(e.position));
        active_ = e.active;
        touch_all();
        break;
    case Edit::Kind::InsertLayer:
        inv.kind = Edit::Kind::RemoveLayer;
        layers_.insert(layers_.begin() + std::ptrdiff_t(e.position), std::move(e.stored));
        active_ = e.active;
        touch_all();
        break;
    }
    ++revision_;
    return inv;
}

void Canvas::record(Edit e) {
    const auto weigh = [](const std::vector<TilePtr>& tiles) {
        size_t n = 0;
        for (const auto& t : tiles) n += t ? sizeof(Tile) : 0;
        return n;
    };
    e.bytes = 64;
    for (const auto& [ti, t] : e.tiles) e.bytes += t ? sizeof(Tile) : 16;
    if (e.stored) e.bytes += weigh(e.stored->tiles);
    redo_.clear();
    undo_bytes_ += e.bytes;
    undo_.push_back(std::move(e));
    set_undo_budget(undo_budget_);
}

void Canvas::set_undo_budget(size_t bytes) {
    undo_budget_ = bytes;
    size_t drop  = 0;
    while (undo_bytes_ > undo_budget_ && drop + 1 < undo_.size()) undo_bytes_ -= undo_[drop++].bytes;
    undo_.erase(undo_.begin(), undo_.begin() + std::ptrdiff_t(drop));
}

bool Canvas::undo() {
    if (stroking_ || undo_.empty()) return false;
    Edit e = std::move(undo_.back());
    undo_.pop_back();
    undo_bytes_ -= e.bytes;
    const size_t bytes = e.bytes;
    // Layers may have been reordered since; look the layer up again.
    if (e.kind == Edit::Kind::RemoveLayer)
        for (size_t i = 0; i < layers_.size(); ++i)
            if (layers_[i]->id == e.layer) e.position = i;
    e.position = std::min(e.position, layers_.size());
    Edit inv   = apply(std::move(e));
    inv.bytes  = bytes;
    redo_.push_back(std::move(inv));
    return true;
}

bool Canvas::redo() {
    if (stroking_ || redo_.empty()) return false;
    Edit e = std::move(redo_.back());
    redo_.pop_back();
    const size_t bytes = e.bytes;
    if (e.kind == Edit::Kind::RemoveLayer)
        for (size_t i = 0; i < layers_.size(); ++i)
            if (layers_[i]->id == e.layer) e.position = i;
    e.position = std::min(e.position, layers_.size());
    Edit inv   = apply(std::move(e));
    inv.bytes  = bytes;
    undo_bytes_ += bytes;
    undo_.push_back(std::move(inv));
    return true;
}

const Canvas::Tile* Canvas::flat_tile(int tx, int ty) {
    if (tx < 0 || ty < 0 || tx >= cols_ || ty >= rows_) return nullptr;
    const size_t ti = size_t(ty) * size_t(cols_) + size_t(tx);
    if (flat_dirty_[ti]) {
        flat_dirty_[ti] = 0;
        TilePtr out;
        for (const auto& l : layers_) {
            const uint32_t op = uint32_t(std::lround(l->opacity * 255.0f));
            const Tile*    s  = l->tiles[ti].get();
            if (!s || !l->visible || op == 0) continue;
            if (!out) out = std::make_unique<Tile>();
            Tile& d = *out;
            for (size_t i = 0; i < s->size(); i += 4) {
                const uint32_t sa = div255((*s)[i + 3] * op);
                if (sa == 0) continue;
                for (size_t c = 0; c < 4; ++c)
                    d[i + c] = uint8_t(std::min(255u, div255((*s)[i + c] * op) + div255(d[i + c] * (255u - sa))));
            }
        }
        flat_[ti] = std::move(out);
    }
    return flat_[ti].get();
}

Rect Canvas::ink_bounds() {
    int l = width_, t = height_, r = 0, b = 0;
    for (int ty = 0; ty < rows_; ++ty)
        for (int tx = 0; tx < cols_; ++tx) {
            const Tile* tile = flat_tile(tx, ty);
            if (!tile) continue;
            for (int y = 0; y < kTile; ++y)
                for (int x = 0; x < kTile; ++x)
                    if ((*tile)[(size_t(y) * kTile + size_t(x)) * 4 + 3]) {
                        l = std::min(l, tx * kTile + x);
                        r = std::max(r, tx * kTile + x + 1);
                        t = std::min(t, ty * kTile + y);
                        b = std::max(b, ty * kTile + y + 1);
                    }
        }
    return r > l ? Rect{l, t, r - l, b - t} : Rect{};
}

std::vector<uint8_t> Canvas::flatten(const Rect& region, bool white_paper) {
    if (region.empty()) return {};
    std::vector<uint8_t> out(size_t(region.w) * size_t(region.h) * 4, white_paper ? 255 : 0);
    const Rect           in = region.intersect({0, 0, width_, height_});
    for (int y = in.y; y < in.bottom(); ++y)
        for (int x = in.x; x < in.right(); ++x) {
            const Tile* t = flat_tile(x / kTile, y / kTile);
            if (!t) continue;
            const uint8_t* s = &(*t)[(size_t(y % kTile) * kTile + size_t(x % kTile)) * 4];
            uint8_t*       d = &out[(size_t(y - region.y) * size_t(region.w) + size_t(x - region.x)) * 4];
            const uint32_t a = s[3];
            if (a == 0) continue;
            for (int c = 0; c < 3; ++c)
                d[c] = white_paper ? uint8_t(std::min(255u, s[c] + 255u - a)) : uint8_t(std::min(255u, (s[c] * 255u + a / 2) / a));
            d[3] = white_paper ? 255 : uint8_t(a);
        }
    return out;
}

// --- project file ---------------------------------------------------------------------------
// "BTAB" version width height active layer_count
//   per layer: name, visible, opacity, tile_count, then per tile: index, byte_count, RLE pixels
// CRC-32 of everything before it. All integers are 32-bit little-endian.
// RLE: a control byte c, then c < 128: c + 1 literal pixels; c >= 128: one pixel, c - 126 times.
namespace {

constexpr uint32_t kMagic = 0x42415442; // "BTAB"
constexpr uint32_t kVersion = 1;

void put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int s = 0; s < 32; s += 8) v.push_back(uint8_t(x >> s));
}

struct Reader {
    std::span<const uint8_t> d;
    size_t                   at = 0;
    std::span<const uint8_t> take(size_t n) {
        if (n > d.size() - at) throw std::runtime_error("short file");
        at += n;
        return d.subspan(at - n, n);
    }
    uint32_t u32() {
        const auto b = take(4);
        return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
    }
};

void pack(const Canvas::Tile& t, std::vector<uint8_t>& out) {
    constexpr size_t n = size_t(Canvas::kTile) * Canvas::kTile;
    const auto same = [&](size_t a, size_t b) { return std::memcmp(&t[a * 4], &t[b * 4], 4) == 0; };
    for (size_t i = 0; i < n;) {
        size_t run = 1;
        while (i + run < n && run < 129 && same(i, i + run)) ++run;
        if (run >= 2) {
            out.push_back(uint8_t(run + 126));
            out.insert(out.end(), &t[i * 4], &t[i * 4] + 4);
            i += run;
            continue;
        }
        size_t lit = 1;
        while (i + lit < n && lit < 128 && !(i + lit + 1 < n && same(i + lit, i + lit + 1))) ++lit;
        out.push_back(uint8_t(lit - 1));
        out.insert(out.end(), t.data() + i * 4, t.data() + (i + lit) * 4);
        i += lit;
    }
}

void unpack(std::span<const uint8_t> in, Canvas::Tile& t) {
    Reader r{in};
    size_t o = 0;
    while (o < t.size()) {
        const uint32_t c   = r.take(1)[0];
        const size_t   px  = c < 128 ? c + 1 : c - 126;
        if (px * 4 > t.size() - o) throw std::runtime_error("bad tile");
        if (c < 128) {
            const auto s = r.take(px * 4);
            std::copy(s.begin(), s.end(), t.begin() + std::ptrdiff_t(o));
        } else {
            const auto s = r.take(4);
            for (size_t i = 0; i < px; ++i) std::copy(s.begin(), s.end(), t.begin() + std::ptrdiff_t(o + i * 4));
        }
        o += px * 4;
    }
    if (r.at != in.size()) throw std::runtime_error("bad tile");
    for (size_t i = 0; i < t.size(); i += 4) // premultiplied: no channel above alpha
        for (size_t c = 0; c < 3; ++c) t[i + c] = std::min(t[i + c], t[i + 3]);
}

} // namespace

std::vector<uint8_t> Canvas::serialize() const {
    std::vector<uint8_t> v;
    put32(v, kMagic);
    put32(v, kVersion);
    put32(v, uint32_t(width_));
    put32(v, uint32_t(height_));
    uint32_t active = 0;
    for (size_t i = 0; i < layers_.size(); ++i)
        if (layers_[i]->id == active_) active = uint32_t(i);
    put32(v, active);
    put32(v, uint32_t(layers_.size()));
    std::vector<uint8_t> packed;
    for (const auto& l : layers_) {
        put32(v, uint32_t(l->name.size()));
        v.insert(v.end(), l->name.begin(), l->name.end());
        put32(v, l->visible);
        put32(v, uint32_t(std::lround(l->opacity * 65535.0f)));
        put32(v, uint32_t(std::count_if(l->tiles.begin(), l->tiles.end(), [](const auto& t) { return bool(t); })));
        for (size_t i = 0; i < l->tiles.size(); ++i) {
            if (!l->tiles[i]) continue;
            packed.clear();
            pack(*l->tiles[i], packed);
            put32(v, uint32_t(i));
            put32(v, uint32_t(packed.size()));
            v.insert(v.end(), packed.begin(), packed.end());
        }
    }
    put32(v, crc32(v));
    return v;
}

std::unique_ptr<Canvas> Canvas::deserialize(std::span<const uint8_t> data) {
    try {
        if (data.size() < 28) return nullptr;
        Reader tail{data.last(4)};
        data = data.first(data.size() - 4);
        if (tail.u32() != crc32(data)) return nullptr;
        Reader r{data};
        if (r.u32() != kMagic || r.u32() != kVersion) return nullptr;
        const uint32_t w = r.u32(), h = r.u32(), active = r.u32(), count = r.u32();
        if (w == 0 || h == 0 || w > uint32_t(kMaxSide) || h > uint32_t(kMaxSide) || count == 0 ||
            count > uint32_t(kMaxLayers) || active >= count)
            return nullptr;
        auto c = std::make_unique<Canvas>(int(w), int(h));
        c->layers_.clear();
        for (uint32_t i = 0; i < count; ++i) {
            auto       l    = std::make_unique<Layer>();
            const auto name = r.take(r.u32());
            l->id           = c->next_id_++;
            l->name.assign(name.begin(), name.end());
            l->visible = r.u32() != 0;
            l->opacity = float(std::min(r.u32(), 65535u)) / 65535.0f;
            l->tiles.resize(c->flat_.size());
            const uint32_t tiles = r.u32();
            for (uint32_t k = 0; k < tiles; ++k) {
                const uint32_t ti   = r.u32();
                const uint32_t size = r.u32();
                if (ti >= l->tiles.size()) return nullptr;
                l->tiles[ti] = std::make_unique<Tile>();
                unpack(r.take(size), *l->tiles[ti]);
            }
            c->layers_.push_back(std::move(l));
        }
        if (r.at != data.size()) return nullptr;
        c->active_ = c->layers_[active]->id;
        c->touch_all();
        c->revision_ = 0;
        return c;
    } catch (const std::exception&) {
        return nullptr;
    }
}

} // namespace brians_tablet::shell
