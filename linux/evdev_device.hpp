#pragma once
#include "evdev_decoder.hpp"
#include <memory>
#include <string>
#include <vector>

namespace brians_tablet::linux_input {

// A pen or touch panel under /dev/input. Linux only.
class EvdevDevice {
public:
    // Null if the file is not a readable pen or multitouch device; error says why.
    static std::unique_ptr<EvdevDevice> open(const std::string& path, std::string& error);

    // Every pen and touch panel this user may read.
    static std::vector<std::unique_ptr<EvdevDevice>> open_all();

    ~EvdevDevice();
    EvdevDevice(const EvdevDevice&)            = delete;
    EvdevDevice& operator=(const EvdevDevice&) = delete;

    // Handles everything that is waiting. False once the device is gone.
    bool poll(InputSink& sink);

    // Takes the device away from the desktop, so that events do not arrive twice.
    bool grab();

    [[nodiscard]] int                fd() const noexcept { return fd_; }
    [[nodiscard]] const std::string& name() const noexcept { return name_; }
    [[nodiscard]] bool               is_pen() const noexcept { return pen_; }

private:
    EvdevDevice(int fd, std::string name, bool pen, EvdevDecoder::Axes axes)
        : fd_(fd), name_(std::move(name)), pen_(pen), decoder_(axes) {}
    int          fd_;
    std::string  name_;
    bool         pen_;
    EvdevDecoder decoder_;
    uint64_t     last_t_ = 0;
};

} // namespace brians_tablet::linux_input
