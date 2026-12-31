#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace brians_tablet::shell {

enum class PointerKind : uint8_t {
    FingerTouch,
    ActiveStylus,
    PalmContact // the touch controller's own firmware says this contact is a palm
};

struct DigitizerSample {
    PointerKind kind;
    float       x_norm;       // 0.0 .. 1.0
    float       y_norm;       // 0.0 .. 1.0
    float       pressure;     // 0.0 .. 1.0 (quantized to 4096 levels)
    float       tilt_x_deg;   // -60 .. +60 deg
    float       tilt_y_deg;   // -60 .. +60 deg
    uint64_t    timestamp_us;
    int32_t     contact_id = -1;   // touch tracking id; -1 = untracked, judged sample by sample
    float       major_mm   = 0.0f; // contact ellipse; 0 = the panel does not report it
    float       minor_mm   = 0.0f;
};

struct StrokeOutput {
    bool  accepted;
    float stroke_width_px;
    float opacity;
};

struct PalmPolicy {
    float palm_major_mm = 22.0f;  // a thumb pad is about 15-18 mm long, a palm edge 25 mm and up
    float palm_area_mm2 = 260.0f;
};

// Decides, sample by sample, what may leave ink.
//
//  * Pen: accepted while it touches the glass. A hovering pen leaves no ink, but it already
//    blocks touch, so the hand that arrives with it never draws.
//  * Touch: rejected if the firmware calls it a palm, if its contact patch is palm-sized, or
//    if the pen is in range. A rejected contact stays rejected until it leaves the glass, so a
//    resting hand does not start drawing when the pen moves away.
//  * A palm often lands before the pen is seen. Contacts that were accepted and turn out to be
//    a palm are reported by drain_retracted(), and the caller takes their effect back.
class StylusTouchEngine {
public:
    static constexpr int kPressureLevels = 4096;
    static constexpr int kMaxContacts    = 16;

    StylusTouchEngine() noexcept = default;
    explicit StylusTouchEngine(PalmPolicy policy) noexcept : policy_(policy) {}

    [[nodiscard]] static float quantize_pressure(float p) noexcept {
        constexpr float top = float(kPressureLevels - 1);
        return std::round(std::clamp(p, 0.0f, 1.0f) * top) / top;
    }

    StrokeOutput process_sample(const DigitizerSample& s) noexcept {
        constexpr StrokeOutput rejected{.accepted = false, .stroke_width_px = 0.0f, .opacity = 0.0f};
        if (!finite(s)) return rejected;

        if (s.kind == PointerKind::ActiveStylus) {
            if (!stylus_in_range_) {
                stylus_in_range_ = true;
                for (auto& c : contacts_)
                    if (c.used && !c.rejected) retract(c);
            }
            const float p = quantize_pressure(s.pressure);
            if (p <= 0.0f) return rejected; // hovering
            accepted_samples_++;
            const float tilt  = std::hypot(s.tilt_x_deg, s.tilt_y_deg);
            const float boost = 1.0f + std::clamp(tilt / 60.0f, 0.0f, 1.0f) * 1.5f;
            return {.accepted        = true,
                    .stroke_width_px = (1.5f + p * 14.0f) * boost,
                    .opacity         = 0.25f + p * 0.75f};
        }

        const bool palm = s.kind == PointerKind::PalmContact || palm_sized(s) || stylus_in_range_;
        if (s.contact_id < 0) return palm ? reject() : accept_touch();

        Contact* c = track(s.contact_id);
        if (!c) return reject(); // more than 16 contacts at once is not a hand drawing
        if (palm && !c->rejected) {
            if (c->accepted_any) retract(*c);
            c->rejected = true;
        }
        if (c->rejected) return reject();
        c->accepted_any = true;
        return accept_touch();
    }

    // The pen left detection range.
    void lift_stylus() noexcept { stylus_in_range_ = false; }

    // The touch left the glass; its id may be reused.
    void release_contact(int32_t id) noexcept {
        for (auto& c : contacts_)
            if (c.used && c.id == id) c = {};
    }

    void release_all_contacts() noexcept { contacts_.fill({}); }

    // Calls f(contact_id) once for each contact that was accepted and has since been judged a palm.
    template <class F> void drain_retracted(F&& f) {
        const int n = retracted_count_;
        retracted_count_ = 0;
        for (int i = 0; i < n; ++i) f(retracted_[size_t(i)]);
    }

    [[nodiscard]] bool     stylus_in_range() const noexcept { return stylus_in_range_; }
    [[nodiscard]] uint64_t accepted_count() const noexcept { return accepted_samples_; }
    [[nodiscard]] uint64_t rejected_palm_count() const noexcept { return rejected_palm_samples_; }

private:
    struct Contact {
        int32_t id           = 0;
        bool    used         = false;
        bool    rejected     = false;
        bool    accepted_any = false;
    };

    static bool finite(const DigitizerSample& s) noexcept {
        return std::isfinite(s.x_norm) && std::isfinite(s.y_norm) && std::isfinite(s.pressure) &&
               std::isfinite(s.tilt_x_deg) && std::isfinite(s.tilt_y_deg) && std::isfinite(s.major_mm) &&
               std::isfinite(s.minor_mm);
    }

    [[nodiscard]] bool palm_sized(const DigitizerSample& s) const noexcept {
        constexpr float quarter_pi = 0.785398f;
        return s.major_mm >= policy_.palm_major_mm ||
               s.major_mm * s.minor_mm * quarter_pi >= policy_.palm_area_mm2;
    }

    Contact* track(int32_t id) noexcept {
        Contact* free = nullptr;
        for (auto& c : contacts_) {
            if (c.used && c.id == id) return &c;
            if (!c.used && !free) free = &c;
        }
        if (free) *free = {.id = id, .used = true};
        return free;
    }

    void retract(Contact& c) noexcept {
        c.rejected = true;
        if (retracted_count_ < kMaxContacts) retracted_[size_t(retracted_count_++)] = c.id;
    }

    StrokeOutput reject() noexcept {
        rejected_palm_samples_++;
        return {.accepted = false, .stroke_width_px = 0.0f, .opacity = 0.0f};
    }
    StrokeOutput accept_touch() noexcept {
        accepted_samples_++;
        return {.accepted = true, .stroke_width_px = 8.0f, .opacity = 1.0f};
    }

    PalmPolicy                        policy_{};
    bool                              stylus_in_range_ = false;
    std::array<Contact, kMaxContacts> contacts_{};
    std::array<int32_t, kMaxContacts> retracted_{};
    int                               retracted_count_       = 0;
    uint64_t                          accepted_samples_      = 0;
    uint64_t                          rejected_palm_samples_ = 0;
};

} // namespace brians_tablet::shell
