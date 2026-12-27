#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace brians_tablet::shell {

enum class PointerKind : uint8_t {
    FingerTouch,
    ActiveStylus,
    PalmContact
};

struct DigitizerSample {
    PointerKind kind;
    float       x_norm;        // 0.0 .. 1.0
    float       y_norm;        // 0.0 .. 1.0
    float       pressure;      // 0.0 .. 1.0 (4096 levels)
    float       tilt_x_deg;    // -60 .. +60 deg
    float       tilt_y_deg;    // -60 .. +60 deg
    uint64_t    timestamp_us;
};

struct StrokeOutput {
    bool  accepted;
    float stroke_width_px;
    float opacity;
};

// 240Hz Low-Latency Stylus & Touch Digitizer Processor with Hardware Palm Rejection
class StylusTouchEngine {
public:
    StylusTouchEngine() noexcept = default;

    StrokeOutput process_sample(const DigitizerSample& s) noexcept {
        if (s.kind == PointerKind::ActiveStylus) {
            stylus_hover_or_active_ = (s.pressure > 0.0f);
            float clamped_p = std::clamp(s.pressure, 0.0f, 1.0f);
            float tilt_mag = std::sqrt(s.tilt_x_deg * s.tilt_x_deg + s.tilt_y_deg * s.tilt_y_deg);
            float tilt_shade_boost = 1.0f + std::clamp(tilt_mag / 60.0f, 0.0f, 1.0f) * 1.5f;
            accepted_samples_++;
            return StrokeOutput{
                .accepted        = true,
                .stroke_width_px = (1.5f + clamped_p * 14.0f) * tilt_shade_boost,
                .opacity         = 0.25f + clamped_p * 0.75f
            };
        }

        // Reject palm or stray finger touches while active stylus is engaged
        if (s.kind == PointerKind::PalmContact || stylus_hover_or_active_) {
            rejected_palm_samples_++;
            return StrokeOutput{.accepted = false, .stroke_width_px = 0.0f, .opacity = 0.0f};
        }

        accepted_samples_++;
        return StrokeOutput{.accepted = true, .stroke_width_px = 8.0f, .opacity = 1.0f};
    }

    void lift_stylus() noexcept { stylus_hover_or_active_ = false; }

    [[nodiscard]] uint64_t accepted_count() const noexcept { return accepted_samples_; }
    [[nodiscard]] uint64_t rejected_palm_count() const noexcept { return rejected_palm_samples_; }

private:
    bool     stylus_hover_or_active_ = false;
    uint64_t accepted_samples_       = 0;
    uint64_t rejected_palm_samples_  = 0;
};

} // namespace brians_tablet::shell
