#pragma once
#include "geometry.hpp"
#include "stroke_filter.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace brians_tablet::shell {

struct Color {
    uint8_t r = 0, g = 0, b = 0;
    bool operator==(const Color&) const = default;
};

// A drawing: a stack of layers cut into 256 x 256 tiles. A tile exists only where there is ink,
// so an empty layer costs nothing.
//
// Within one stroke, ink never stacks on itself: where a translucent stroke crosses its own
// path, the strongest pass counts, as with a real marker. That also makes cancelling exact.
class Canvas {
public:
    static constexpr int kTile      = 256;
    static constexpr int kMaxSide   = 16384;
    static constexpr int kMaxLayers = 32;

    using Tile = std::array<uint8_t, size_t(kTile) * kTile * 4>; // premultiplied RGBA

    struct LayerInfo {
        int         id;
        std::string name;
        bool        visible;
        float       opacity;
    };

    Canvas(int width, int height);

    [[nodiscard]] int width() const noexcept { return width_; }
    [[nodiscard]] int height() const noexcept { return height_; }

    // --- layers, bottom to top ---
    [[nodiscard]] std::vector<LayerInfo> layers() const;
    [[nodiscard]] int                    active_layer() const noexcept { return active_; }
    bool                                 set_active_layer(int id);
    int                                  add_layer(std::string name = {}); // above the active one; 0 if full
    bool                                 remove_layer(int id);             // never the last one
    bool                                 move_layer(int id, int delta);
    bool                                 set_layer_visible(int id, bool visible);
    bool                                 set_layer_opacity(int id, float opacity);
    bool                                 clear_layer(int id);

    // --- strokes: begin, any number of points, then end or cancel ---
    bool               begin_stroke(Color color, bool erase); // false if the active layer is hidden
    Rect               stroke_to(const InkPoint& p);          // returns the changed pixels
    void               end_stroke();
    Rect               cancel_stroke(); // as if it had never been drawn
    [[nodiscard]] bool stroking() const noexcept { return stroking_; }

    bool               undo();
    bool               redo();
    [[nodiscard]] bool can_undo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool can_redo() const noexcept { return !redo_.empty(); }
    void               set_undo_budget(size_t bytes);

    // Goes up with every change; compare with an older value to know whether to save.
    [[nodiscard]] uint64_t revision() const noexcept { return revision_; }

    // All visible layers merged. Null where there is no ink. Valid until the next change.
    [[nodiscard]] const Tile* flat_tile(int tx, int ty);

    // The box around all visible ink.
    [[nodiscard]] Rect ink_bounds();

    // Straight-alpha RGBA of a region, on white paper or transparent.
    [[nodiscard]] std::vector<uint8_t> flatten(const Rect& region, bool white_paper);

    [[nodiscard]] std::vector<uint8_t>           serialize() const;
    [[nodiscard]] static std::unique_ptr<Canvas> deserialize(std::span<const uint8_t> data);

private:
    using TilePtr = std::unique_ptr<Tile>;
    struct Layer {
        int                  id;
        std::string          name;
        bool                 visible = true;
        float                opacity = 1.0f;
        std::vector<TilePtr> tiles;
    };
    struct Edit {
        enum class Kind : uint8_t { Paint, RemoveLayer, InsertLayer } kind = Kind::Paint;
        int                                      layer = 0;
        std::vector<std::pair<int, TilePtr>>     tiles{};  // Paint: contents to put back
        std::unique_ptr<Layer>                   stored{}; // InsertLayer
        size_t                                   position = 0;
        int                                      active   = 0;
        size_t                                   bytes    = 0;
    };

    Layer*       find(int id);
    const Layer* find(int id) const;
    Edit         apply(Edit e); // performs e and returns its inverse
    void         record(Edit e);
    void         touch_all();
    void         touch_layer(const Layer& l);

    int width_, height_, cols_, rows_;
    std::vector<std::unique_ptr<Layer>> layers_;
    int active_ = 0, next_id_ = 1;

    std::vector<TilePtr> flat_;
    std::vector<uint8_t> flat_dirty_;

    bool     stroking_ = false, erase_ = false, has_last_ = false;
    Color    color_{};
    InkPoint last_{};
    Rect     stroke_bounds_{};
    struct StrokeTile {
        TilePtr                                              before;
        std::unique_ptr<std::array<uint8_t, size_t(kTile) * kTile>> mask;
    };
    std::unordered_map<int, StrokeTile> stroke_tiles_;

    std::vector<Edit> undo_, redo_;
    size_t            undo_bytes_ = 0, undo_budget_ = size_t(256) << 20;
    uint64_t          revision_ = 0;
};

} // namespace brians_tablet::shell
