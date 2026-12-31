#pragma once
#include "canvas.hpp"
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

namespace brians_tablet::shell {

// The user's folder: the drawing that comes back at the next start, exported pictures, models.
class Session {
public:
    explicit Session(std::filesystem::path folder);

    [[nodiscard]] static std::filesystem::path default_folder(); // ~/BriansSmartTablet

    // The saved drawing, or an empty one. A file that cannot be read is set aside, never overwritten.
    [[nodiscard]] std::unique_ptr<Canvas> load(int width, int height, std::string& note);
    // Saves if anything changed since the last save. False only on an error.
    bool save(const Canvas& c);

    // All visible layers with a transparent background. Empty path = could not write.
    [[nodiscard]] std::filesystem::path export_png(Canvas& c);

    // Sends the drawing to BriansAssetGenerator in the background. Returns what to tell the user.
    std::string make_model(Canvas& c);
    // The result, once; empty if there is nothing new.
    [[nodiscard]] std::string take_result();
    [[nodiscard]] bool        busy() const noexcept { return job_->busy; }

private:
    [[nodiscard]] std::filesystem::path free_name(const char* sub, const char* ext) const;

    std::filesystem::path folder_;
    uint64_t              saved_revision_ = 0;

    // Shared with the background thread, which may outlive the session: making a model can take
    // minutes, and closing the app must not wait. The generator writes its file regardless.
    struct Job {
        std::atomic<bool> busy{false};
        std::mutex        mutex;
        std::string       result;
    };
    std::shared_ptr<Job> job_ = std::make_shared<Job>();
};

} // namespace brians_tablet::shell
