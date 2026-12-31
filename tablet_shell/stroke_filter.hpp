#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace brians_tablet::shell {

struct InkPoint {
    float x = 0, y = 0; // canvas pixels
    float width   = 0;  // canvas pixels
    float opacity = 0;  // 0..1
};

// Turns pen samples that arrive at any rate (a 60 Hz mouse, a 133 Hz or 240 Hz pen, in bursts
// or not) into smooth ink points exactly 1/240 s apart.
//
// Smoothing is a One Euro filter (Casiez, Roussel and Vogel, 2012): strong when the pen is slow,
// where the hand's tremor shows, and nearly off when it is fast, where lag would show. Between
// samples the path is a cubic whose slope carries over from one segment to the next, so a slow
// device still draws curves and not polygons. It never waits for a later sample.
class StrokeFilter {
public:
    static constexpr double kRateHz   = 240.0;
    static constexpr double kPeriodUs = 1e6 / kRateHz;

    // Lower min_cutoff_hz = steadier slow lines. Higher beta = less lag in fast ones.
    // beta is per canvas pixel per second.
    explicit StrokeFilter(double min_cutoff_hz = 6.0, double beta = 0.02) noexcept
        : min_cutoff_(min_cutoff_hz), beta_(beta) {}

    template <class Emit> void begin(const InkPoint& p, uint64_t t_us, Emit&& emit) {
        prev_ = raw_ = p;
        prev_t_ = double(t_us);
        next_t_ = prev_t_ + kPeriodUs;
        speed_ = slope_x_ = slope_y_ = 0;
        emit(p);
    }

    template <class Emit> void add(const InkPoint& p, uint64_t t_us, Emit&& emit) {
        const double t = double(t_us);
        double dt = t - prev_t_;
        if (dt <= 0) return; // duplicate or out-of-order report
        // A pen held still sends nothing. Do not fill the pause with points.
        if (dt > 100000.0) {
            dt = 100000.0;
            prev_t_ = t - dt;
            next_t_ = std::max(next_t_, prev_t_ + kPeriodUs);
            slope_x_ = slope_y_ = 0;
        }

        const double dts = dt * 1e-6;
        const double v   = std::hypot(double(p.x - raw_.x), double(p.y - raw_.y)) / dts;
        speed_ += alpha(4.0, dts) * (v - speed_);
        const float a  = float(alpha(min_cutoff_ + beta_ * speed_, dts));
        const float ap = float(alpha(20.0, dts)); // pressure gets its own, fixed smoothing
        InkPoint cur{prev_.x + a * (p.x - prev_.x), prev_.y + a * (p.y - prev_.y),
                     prev_.width + ap * (p.width - prev_.width),
                     prev_.opacity + ap * (p.opacity - prev_.opacity)};

        const double end_x = (cur.x - prev_.x) / dt, end_y = (cur.y - prev_.y) / dt;
        while (next_t_ <= t) {
            const double u = (next_t_ - prev_t_) / dt, u2 = u * u, u3 = u2 * u;
            const double h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
            const float  f   = float(u);
            emit(InkPoint{float(h00 * prev_.x + h10 * dt * slope_x_ + h01 * cur.x + h11 * dt * end_x),
                          float(h00 * prev_.y + h10 * dt * slope_y_ + h01 * cur.y + h11 * dt * end_y),
                          prev_.width + f * (cur.width - prev_.width),
                          prev_.opacity + f * (cur.opacity - prev_.opacity)});
            next_t_ += kPeriodUs;
        }
        prev_ = cur;
        raw_  = p;
        prev_t_ = t;
        slope_x_ = end_x;
        slope_y_ = end_y;
    }

    // The pen left the glass: finish at the place where it really was.
    template <class Emit> void end(Emit&& emit) {
        InkPoint last = prev_;
        last.x = raw_.x;
        last.y = raw_.y;
        emit(last);
    }

    // Where the pen will be ahead_ms from its last sample. Only ever drawn as a preview.
    [[nodiscard]] InkPoint predict(float ahead_ms) const noexcept {
        const double us = std::clamp(double(ahead_ms), 0.0, 24.0) * 1000.0;
        InkPoint     p  = prev_;
        p.x = raw_.x + float(slope_x_ * us);
        p.y = raw_.y + float(slope_y_ * us);
        return p;
    }

private:
    static double alpha(double cutoff_hz, double dt_s) noexcept {
        const double tau = 1.0 / (2.0 * std::numbers::pi * cutoff_hz);
        return 1.0 / (1.0 + tau / dt_s);
    }

    double   min_cutoff_, beta_;
    InkPoint prev_{}, raw_{};
    double   prev_t_ = 0, next_t_ = 0;
    double   speed_ = 0, slope_x_ = 0, slope_y_ = 0;
};

} // namespace brians_tablet::shell
