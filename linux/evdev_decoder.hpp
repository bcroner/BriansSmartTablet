#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace brians_tablet::linux_input {

// The few evdev codes used here (values from linux/input-event-codes.h), so that the decoder
// also builds and is tested on systems without the Linux headers.
namespace ev {
inline constexpr uint16_t SYN = 0, KEY = 1, ABS = 3;
inline constexpr uint16_t SYN_REPORT = 0, SYN_DROPPED = 3;
inline constexpr uint16_t BTN_TOOL_PEN = 0x140, BTN_TOOL_RUBBER = 0x141, BTN_TOUCH = 0x14a;
inline constexpr uint16_t ABS_X = 0x00, ABS_Y = 0x01, ABS_PRESSURE = 0x18, ABS_TILT_X = 0x1a, ABS_TILT_Y = 0x1b;
inline constexpr uint16_t MT_SLOT = 0x2f, MT_TOUCH_MAJOR = 0x30, MT_TOUCH_MINOR = 0x31, MT_POSITION_X = 0x35,
                          MT_POSITION_Y = 0x36, MT_TOOL_TYPE = 0x37, MT_TRACKING_ID = 0x39;
inline constexpr int32_t TOOL_PALM = 2;
} // namespace ev

struct AxisRange {
    int32_t min = 0, max = 0;
    int32_t resolution = 0; // units per mm; for tilt, units per radian; 0 = not given
};

enum class Phase : uint8_t { Down, Move, Up };

struct PenReport {
    bool     in_range, touching, eraser;
    float    x, y;           // 0..1
    float    pressure;       // 0..1
    float    tilt_x, tilt_y; // degrees
    uint64_t t_us;
};

struct TouchReport {
    int32_t  id; // unique for as long as the finger is down
    Phase    phase;
    float    x, y; // 0..1
    float    major_mm, minor_mm;
    bool     firmware_palm;
    uint64_t t_us;
};

class InputSink {
public:
    virtual ~InputSink() = default;
    virtual void on_pen(const PenReport&)     = 0;
    virtual void on_touch(const TouchReport&) = 0;
};

// Turns raw evdev events of one device (a pen, or a multitouch panel with protocol B slots)
// into whole reports. Nothing goes out before SYN_REPORT, so a position is never half updated.
class EvdevDecoder {
public:
    static constexpr int kSlots = 16;

    struct Axes {
        AxisRange x, y, pressure, tilt_x, tilt_y;
        AxisRange mt_x, mt_y, mt_major, mt_minor;
    };

    explicit EvdevDecoder(Axes axes) : axes_(axes) {}

    void feed(uint16_t type, uint16_t code, int32_t value, uint64_t t_us, InputSink& sink);

    // Ends every contact and takes the pen out of range: after lost events, or on unplug.
    void reset(uint64_t t_us, InputSink& sink);

private:
    struct Slot {
        int32_t id = -1, x = 0, y = 0, major = 0, minor = 0, tool = 0;
        int32_t reported = -1; // the id the sink knows about
        bool    changed  = false;
    };
    void report(uint64_t t_us, InputSink& sink);

    Axes                     axes_;
    std::array<Slot, kSlots> slots_{};
    int                      slot_     = 0;
    bool                     dropping_ = false;
    bool pen_ = false, rubber_ = false, touch_ = false, pen_changed_ = false, pen_reported_ = false;
    int32_t px_ = 0, py_ = 0, pp_ = 0, ptx_ = 0, pty_ = 0;
};

} // namespace brians_tablet::linux_input
