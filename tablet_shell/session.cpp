#include "session.hpp"
#include "image_io.hpp"
#include "local_http.hpp"
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <thread>
#include <utility>

namespace brians_tablet::shell {

namespace fs = std::filesystem;

Session::Session(fs::path folder) : folder_(fs::absolute(folder)) {}

fs::path Session::default_folder() {
    for (const char* v : {"HOME", "USERPROFILE"})
        if (const char* home = std::getenv(v); home && *home) return fs::path(home) / "BriansSmartTablet";
    return "BriansSmartTablet";
}

std::unique_ptr<Canvas> Session::load(int width, int height, std::string& note) {
    const fs::path       file = folder_ / "canvas.btab";
    std::error_code      ec;
    std::vector<uint8_t> data;
    if (fs::exists(file, ec)) {
        if (read_file(file, data))
            if (auto c = Canvas::deserialize(data)) return c;
        fs::path aside = folder_ / "canvas-unreadable.btab";
        for (int i = 2; fs::exists(aside, ec); ++i) aside = folder_ / ("canvas-unreadable-" + std::to_string(i) + ".btab");
        fs::rename(file, aside, ec);
        note = "The saved drawing could not be read. It was kept as " + aside.filename().string();
    }
    return std::make_unique<Canvas>(width, height);
}

bool Session::save(const Canvas& c) {
    if (c.revision() == saved_revision_) return true;
    if (!write_file_atomic(folder_ / "canvas.btab", c.serialize())) return false;
    saved_revision_ = c.revision();
    return true;
}

fs::path Session::free_name(const char* sub, const char* ext) const {
    const std::time_t now = std::time(nullptr);
    std::tm           tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d-%H%M%S", &tm);
    fs::path        p = folder_ / sub / (std::string(stamp) + ext);
    std::error_code ec;
    for (int i = 2; fs::exists(p, ec); ++i) p = folder_ / sub / (std::string(stamp) + "-" + std::to_string(i) + ext);
    return p;
}

fs::path Session::export_png(Canvas& c) {
    const Rect     all{0, 0, c.width(), c.height()};
    const fs::path p = free_name("exports", ".png");
    return write_file_atomic(p, encode_png(c.flatten(all, false), all.w, all.h)) ? p : fs::path{};
}

std::string Session::make_model(Canvas& c) {
    if (job_->busy) return "A model is already being made";
    const Rect ink = c.ink_bounds();
    if (ink.empty()) return "Draw something first";

    // The generator removes the background itself, and drops transparency to do it. On a
    // transparent picture dark ink would vanish into black, so it gets white paper with a margin.
    const int      margin = std::max(ink.w, ink.h) / 10 + 16;
    const Rect     box    = ink.inset(-margin);
    const fs::path png    = free_name("models", ".png");
    fs::path       glb    = png;
    glb.replace_extension(".glb");
    if (!write_file_atomic(png, encode_png(c.flatten(box, true), box.w, box.h))) return "Could not write " + png.string();

    job_->busy = true;
    std::thread([job = job_, png, glb] {
        const HttpReply r = generate_asset(png, glb);
        std::string     text;
        if (r.status == 200) text = "Model ready: " + glb.string();
        else if (r.status == 0) text = "BriansAssetGenerator: " + r.body;
        else text = "BriansAssetGenerator answered with error " + std::to_string(r.status);
        const std::lock_guard lock(job->mutex);
        job->result = std::move(text);
        job->busy   = false;
    }).detach();
    return "Making a 3D model...";
}

std::string Session::take_result() {
    const std::lock_guard lock(job_->mutex);
    return std::exchange(job_->result, {});
}

} // namespace brians_tablet::shell
