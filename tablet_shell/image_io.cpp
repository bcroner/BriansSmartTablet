#include "image_io.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace brians_tablet::shell {
namespace {

constexpr std::array<uint32_t, 256> kCrcTable = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        t[i] = c;
    }
    return t;
}();

struct BitWriter {
    std::vector<uint8_t>& out;
    uint64_t              acc = 0;
    int                   n   = 0;

    void bits(uint32_t v, int count) {
        acc |= uint64_t(v) << n;
        n += count;
        while (n >= 8) {
            out.push_back(uint8_t(acc));
            acc >>= 8;
            n -= 8;
        }
    }
    void code(uint32_t v, int count) { // Huffman codes go most significant bit first
        uint32_t r = 0;
        for (int i = 0; i < count; ++i) r |= ((v >> i) & 1u) << (count - 1 - i);
        bits(r, count);
    }
    void literal_or_length(int s) {
        if (s < 144) code(uint32_t(0x30 + s), 8);
        else if (s < 256) code(uint32_t(0x190 + s - 144), 9);
        else if (s < 280) code(uint32_t(s - 256), 7);
        else code(uint32_t(0xC0 + s - 280), 8);
    }
    void flush() {
        if (n > 0) out.push_back(uint8_t(acc));
        acc = 0;
        n   = 0;
    }
};

// DEFLATE with the fixed Huffman table and a one-entry hash chain. Drawings are mostly flat
// color, so this gets nearly all of the gain of a full compressor.
void deflate(std::span<const uint8_t> in, std::vector<uint8_t>& out) {
    static constexpr int len_base[]  = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr int len_extra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr int dist_base[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr int dist_extra[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

    BitWriter bw{out};
    bw.bits(1, 1); // last block
    bw.bits(1, 2); // fixed Huffman
    std::vector<int64_t> head(1 << 15, -1);
    const size_t n = in.size();
    for (size_t i = 0; i < n;) {
        size_t best = 0, dist = 0;
        if (i + 4 <= n) {
            uint32_t v;
            std::memcpy(&v, &in[i], 4);
            int64_t& slot = head[(v * 2654435761u) >> 17];
            const int64_t at = slot;
            slot = int64_t(i);
            if (at >= 0 && i - size_t(at) <= 32768) {
                const size_t limit = std::min<size_t>(258, n - i);
                while (best < limit && in[size_t(at) + best] == in[i + best]) ++best;
                dist = i - size_t(at);
            }
        }
        if (best >= 4) {
            int l = 28;
            while (int(best) < len_base[l]) --l;
            bw.literal_or_length(257 + l);
            bw.bits(uint32_t(int(best) - len_base[l]), len_extra[l]);
            int d = 29;
            while (int(dist) < dist_base[d]) --d;
            bw.code(uint32_t(d), 5);
            bw.bits(uint32_t(int(dist) - dist_base[d]), dist_extra[d]);
            i += best;
        } else {
            bw.literal_or_length(in[i++]);
        }
    }
    bw.literal_or_length(256);
    bw.flush();
}

void put_be32(std::vector<uint8_t>& v, uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(uint8_t(x >> s));
}

void chunk(std::vector<uint8_t>& png, const char* type, std::span<const uint8_t> data) {
    put_be32(png, uint32_t(data.size()));
    const size_t start = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    put_be32(png, crc32({png.data() + start, png.size() - start}));
}

} // namespace

uint32_t crc32(std::span<const uint8_t> data, uint32_t seed) noexcept {
    uint32_t c = ~seed;
    for (const uint8_t b : data) c = kCrcTable[(c ^ b) & 0xFF] ^ (c >> 8);
    return ~c;
}

std::vector<uint8_t> encode_png(std::span<const uint8_t> rgba, int width, int height) {
    if (width <= 0 || height <= 0 || rgba.size() < size_t(width) * size_t(height) * 4) return {};
    const size_t stride = size_t(width) * 4;

    // The "up" filter turns repeated rows into zeros.
    std::vector<uint8_t> raw;
    raw.reserve((stride + 1) * size_t(height));
    for (size_t y = 0; y < size_t(height); ++y) {
        const uint8_t* row = &rgba[y * stride];
        raw.push_back(y == 0 ? 0 : 2);
        for (size_t x = 0; x < stride; ++x) raw.push_back(y == 0 ? row[x] : uint8_t(row[x] - row[x - stride]));
    }

    std::vector<uint8_t> z{0x78, 0x01};
    deflate(raw, z);
    uint32_t a = 1, b = 0;
    for (const uint8_t v : raw) {
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    put_be32(z, (b << 16) | a);

    std::vector<uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> ihdr;
    put_be32(ihdr, uint32_t(width));
    put_be32(ihdr, uint32_t(height));
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0}); // 8 bits per channel, RGBA
    chunk(png, "IHDR", ihdr);
    chunk(png, "IDAT", z);
    chunk(png, "IEND", {});
    return png;
}

bool write_file_atomic(const std::filesystem::path& path, std::span<const uint8_t> data) {
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path tmp = path;
    tmp += ".part";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
        f.close();
        if (!f) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (!ec) return true;
    std::error_code ignored;
    std::filesystem::remove(tmp, ignored);
    return false;
}

bool read_file(const std::filesystem::path& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff size = f.tellg();
    if (size < 0) return false;
    out.resize(size_t(size));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(out.data()), size);
    return bool(f);
}

} // namespace brians_tablet::shell
