#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace brians_tablet::shell {

struct HttpReply {
    int         status = 0; // 0 = no answer; body then says why
    std::string body;
};

// Plain HTTP to a service on this same computer (127.0.0.1). It cannot reach any other host.
[[nodiscard]] HttpReply local_post_json(uint16_t port, std::string_view path, std::string_view json, int timeout_s);
[[nodiscard]] bool      local_port_open(uint16_t port);

[[nodiscard]] std::string json_escape(std::string_view s);

// BriansAssetGenerator, POST /generate on port 8420.
inline constexpr uint16_t kAssetGeneratorPort  = 8420;
inline constexpr uint16_t kBriansFlixPort      = 8400;
inline constexpr uint16_t kGenerativeGamingPort = 8081;

[[nodiscard]] std::string asset_request_json(const std::filesystem::path& image, const std::filesystem::path& glb);
[[nodiscard]] HttpReply   generate_asset(const std::filesystem::path& image, const std::filesystem::path& glb,
                                         uint16_t port = kAssetGeneratorPort);

} // namespace brians_tablet::shell
