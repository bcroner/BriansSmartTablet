#include "evdev_device.hpp"
#include <array>
#include <cerrno>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace brians_tablet::linux_input {
namespace {

using Bits = std::array<unsigned long, KEY_MAX / (sizeof(long) * CHAR_BIT) + 1>;

bool has(const Bits& b, int n) {
    constexpr int w = sizeof(long) * CHAR_BIT;
    return (b[size_t(n / w)] >> (n % w)) & 1UL;
}

AxisRange axis(int fd, const Bits& abs, int code) {
    input_absinfo i{};
    if (!has(abs, code) || ioctl(fd, EVIOCGABS(code), &i) < 0) return {};
    return {i.minimum, i.maximum, i.resolution};
}

} // namespace

std::unique_ptr<EvdevDevice> EvdevDevice::open(const std::string& path, std::string& error) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        error = path + ": " + std::strerror(errno);
        return nullptr;
    }
    Bits key{}, abs{};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key), key.data()) < 0 || ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs.data()) < 0) {
        error = path + ": not an input device";
        ::close(fd);
        return nullptr;
    }
    const bool pen   = has(key, BTN_TOOL_PEN) && has(abs, ABS_X) && has(abs, ABS_Y);
    const bool touch = has(abs, ABS_MT_SLOT) && has(abs, ABS_MT_POSITION_X) && has(abs, ABS_MT_POSITION_Y);
    unsigned long props = 0;
    ioctl(fd, EVIOCGPROP(sizeof props), &props);
    const bool direct = (props >> INPUT_PROP_DIRECT) & 1UL; // a screen, not a laptop trackpad
    if (!pen && !(touch && direct)) {
        error = path + ": neither a pen nor a touch screen";
        ::close(fd);
        return nullptr;
    }
    char name[256] = "unnamed device";
    ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
    EvdevDecoder::Axes a;
    a.x        = axis(fd, abs, ABS_X);
    a.y        = axis(fd, abs, ABS_Y);
    a.pressure = axis(fd, abs, ABS_PRESSURE);
    a.tilt_x   = axis(fd, abs, ABS_TILT_X);
    a.tilt_y   = axis(fd, abs, ABS_TILT_Y);
    a.mt_x     = axis(fd, abs, ABS_MT_POSITION_X);
    a.mt_y     = axis(fd, abs, ABS_MT_POSITION_Y);
    a.mt_major = axis(fd, abs, ABS_MT_TOUCH_MAJOR);
    a.mt_minor = axis(fd, abs, ABS_MT_TOUCH_MINOR);
    // Monotonic time cannot jump when the clock is set.
    int clock = CLOCK_MONOTONIC;
    ioctl(fd, EVIOCSCLOCKID, &clock);
    return std::unique_ptr<EvdevDevice>(new EvdevDevice(fd, name, pen, a));
}

std::vector<std::unique_ptr<EvdevDevice>> EvdevDevice::open_all() {
    std::vector<std::unique_ptr<EvdevDevice>> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/dev/input", ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->path().filename().string().starts_with("event")) continue;
        std::string why;
        if (auto d = open(it->path().string(), why)) out.push_back(std::move(d));
    }
    return out;
}

EvdevDevice::~EvdevDevice() { ::close(fd_); }

bool EvdevDevice::grab() { return ioctl(fd_, EVIOCGRAB, 1) == 0; }

bool EvdevDevice::poll(InputSink& sink) {
    std::array<input_event, 64> buf;
    for (;;) {
        const ssize_t n = ::read(fd_, buf.data(), sizeof buf);
        if (n > 0) {
            for (size_t i = 0; i < size_t(n) / sizeof(input_event); ++i) {
                const input_event& e = buf[i];
                last_t_ = uint64_t(e.input_event_sec) * 1000000u + uint64_t(e.input_event_usec);
                decoder_.feed(e.type, e.code, e.value, last_t_, sink);
            }
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return true;
        decoder_.reset(last_t_, sink); // unplugged
        return false;
    }
}

} // namespace brians_tablet::linux_input
