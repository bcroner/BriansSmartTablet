#include "evdev_decoder.hpp"
#include <algorithm>

namespace brians_tablet::linux_input {
namespace {

float norm(int32_t v, const AxisRange& a) {
    if (a.max <= a.min) return 0.0f;
    return std::clamp(float(double(v) - a.min) / float(double(a.max) - a.min), 0.0f, 1.0f);
}

float tilt_degrees(int32_t v, const AxisRange& a) {
    const float deg = a.resolution > 0 ? float(v) / float(a.resolution) * 57.29578f : float(v);
    return std::clamp(deg, -90.0f, 90.0f);
}

// The size of a contact is in its own unit if the driver gives one, otherwise in position units.
float to_mm(int32_t v, const AxisRange& own, const AxisRange& position) {
    const int32_t res = own.resolution > 0 ? own.resolution : position.resolution;
    return res > 0 ? float(std::max(v, 0)) / float(res) : 0.0f;
}

} // namespace

void EvdevDecoder::feed(uint16_t type, uint16_t code, int32_t value, uint64_t t_us, InputSink& sink) {
    if (type == ev::SYN) {
        if (code == ev::SYN_DROPPED) {
            // The kernel's buffer overflowed. What we believe is down may not be any more.
            dropping_ = true;
            reset(t_us, sink);
        } else if (code == ev::SYN_REPORT) {
            if (!dropping_) report(t_us, sink);
            dropping_ = false;
        }
        return;
    }
    if (dropping_) return;

    if (type == ev::KEY) {
        if (code == ev::BTN_TOOL_PEN) pen_ = value != 0, pen_changed_ = true;
        else if (code == ev::BTN_TOOL_RUBBER) rubber_ = value != 0, pen_changed_ = true;
        else if (code == ev::BTN_TOUCH) touch_ = value != 0, pen_changed_ = true;
        return;
    }
    if (type != ev::ABS) return;

    switch (code) {
    case ev::ABS_X: px_ = value; pen_changed_ = true; return;
    case ev::ABS_Y: py_ = value; pen_changed_ = true; return;
    case ev::ABS_PRESSURE: pp_ = value; pen_changed_ = true; return;
    case ev::ABS_TILT_X: ptx_ = value; pen_changed_ = true; return;
    case ev::ABS_TILT_Y: pty_ = value; pen_changed_ = true; return;
    case ev::MT_SLOT: slot_ = value; return;
    default: break;
    }
    if (slot_ < 0 || slot_ >= kSlots) return;
    Slot& s = slots_[size_t(slot_)];
    switch (code) {
    case ev::MT_TRACKING_ID:
        s.id = value;
        // A new contact does not inherit the last one's shape.
        if (value >= 0) s.major = s.minor = s.tool = 0;
        break;
    case ev::MT_POSITION_X: s.x = value; break;
    case ev::MT_POSITION_Y: s.y = value; break;
    case ev::MT_TOUCH_MAJOR: s.major = value; break;
    case ev::MT_TOUCH_MINOR: s.minor = value; break;
    case ev::MT_TOOL_TYPE: s.tool = value; break;
    default: return;
    }
    s.changed = true;
}

void EvdevDecoder::report(uint64_t t_us, InputSink& sink) {
    // The pen first: a palm in the same report has to find the pen already there.
    // Touch panels also send BTN_TOUCH and ABS_X, but never BTN_TOOL_PEN.
    const bool in_range = pen_ || rubber_;
    if (pen_changed_ && (in_range || pen_reported_)) {
        sink.on_pen({in_range, in_range && touch_, rubber_, norm(px_, axes_.x), norm(py_, axes_.y),
                     in_range && touch_ ? norm(pp_, axes_.pressure) : 0.0f, tilt_degrees(ptx_, axes_.tilt_x),
                     tilt_degrees(pty_, axes_.tilt_y), t_us});
        pen_reported_ = in_range;
    }
    pen_changed_ = false;

    for (Slot& s : slots_) {
        if (!s.changed) continue;
        s.changed = false;
        TouchReport r{s.reported, Phase::Up, norm(s.x, axes_.mt_x), norm(s.y, axes_.mt_y),
                      to_mm(s.major, axes_.mt_major, axes_.mt_x),
                      to_mm(s.minor ? s.minor : s.major, axes_.mt_minor, axes_.mt_x), s.tool == ev::TOOL_PALM, t_us};
        if (s.reported >= 0 && s.reported != s.id) {
            sink.on_touch(r); // lifted, or the slot went straight to a new finger
            s.reported = -1;
        }
        if (s.id >= 0) {
            r.phase    = s.reported == s.id ? Phase::Move : Phase::Down;
            r.id       = s.id;
            s.reported = s.id;
            sink.on_touch(r);
        }
    }
}

void EvdevDecoder::reset(uint64_t t_us, InputSink& sink) {
    pen_ = rubber_ = touch_ = false;
    pen_changed_            = pen_reported_;
    for (Slot& s : slots_) {
        s.id      = -1;
        s.changed = s.reported >= 0;
    }
    report(t_us, sink);
}

} // namespace brians_tablet::linux_input
