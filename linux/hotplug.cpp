#include "hotplug.hpp"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <vector>

namespace brians_tablet::linux_input {
namespace {

namespace fs = std::filesystem;

std::string first_line(const fs::path& p) {
    std::ifstream f(p);
    std::string   s;
    std::getline(f, s);
    return s;
}

std::vector<fs::path> children(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code       ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) out.push_back(it->path());
    std::sort(out.begin(), out.end());
    return out;
}

// capabilities/key is a bitmap in hex words, highest word first. Only a real keyboard has all
// the letters; volume buttons, pens and remotes do not.
bool has_all_letters(const std::string& caps) {
    std::vector<uint64_t> words;
    for (size_t i = 0; i < caps.size();) {
        const size_t e = std::min(caps.find(' ', i), caps.size());
        if (e > i) {
            unsigned long long w = 0;
            if (std::sscanf(caps.substr(i, e - i).c_str(), "%llx", &w) != 1) return false;
            words.push_back(w);
        }
        i = e + 1;
    }
    if (words.empty()) return false;
    uint64_t letters = 0;
    for (const auto& [from, to] : {std::pair{16, 25}, {30, 38}, {44, 50}}) // Q-P, A-L, Z-M
        for (int k = from; k <= to; ++k) letters |= uint64_t(1) << k;
    // On 32-bit kernels a word holds 32 bits.
    uint64_t low = words.back();
    if (sizeof(long) == 4 && words.size() > 1) low |= words[words.size() - 2] << 32;
    return (low & letters) == letters;
}

} // namespace

DockState scan_dock_state(const fs::path& sysfs) {
    DockState s;
    for (const fs::path& p : children(sysfs / "class/drm")) {
        const std::string dir  = p.filename().string(); // card0-DP-1
        const size_t      dash = dir.find('-');
        if (!dir.starts_with("card") || dash == std::string::npos) continue;
        const std::string name = dir.substr(dash + 1);
        const bool panel = name.starts_with("eDP") || name.starts_with("DSI") || name.starts_with("LVDS") ||
                           name.starts_with("DPI") || name.starts_with("Writeback");
        if (panel || first_line(p / "status") != "connected") continue;
        unsigned w = 0, h = 0;
        if (std::sscanf(first_line(p / "modes").c_str(), "%ux%u", &w, &h) != 2 || w == 0 || h == 0) continue;
        s.display   = true;
        s.width     = w;
        s.height    = h;
        s.connector = name;
        break;
    }
    for (const fs::path& p : children(sysfs / "class/input")) {
        if (!p.filename().string().starts_with("input")) continue;
        const std::string bus = first_line(p / "id/bustype");
        // USB, Bluetooth, I2C, SPI. Not virtual keyboards made by software.
        if (bus != "0003" && bus != "0005" && bus != "0018" && bus != "001c") continue;
        if (has_all_letters(first_line(p / "capabilities/key"))) s.keyboard = true;
    }
    return s;
}

} // namespace brians_tablet::linux_input
