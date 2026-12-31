#pragma once
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace brians_tablet::shell {

[[nodiscard]] uint32_t crc32(std::span<const uint8_t> data, uint32_t seed = 0) noexcept;

// rgba: width * height * 4 bytes, straight (not premultiplied) alpha.
[[nodiscard]] std::vector<uint8_t> encode_png(std::span<const uint8_t> rgba, int width, int height);

// Writes next to the target, then renames, so a crash or a full disk never leaves half a file.
[[nodiscard]] bool write_file_atomic(const std::filesystem::path& path, std::span<const uint8_t> data);
[[nodiscard]] bool read_file(const std::filesystem::path& path, std::vector<uint8_t>& out);

} // namespace brians_tablet::shell
