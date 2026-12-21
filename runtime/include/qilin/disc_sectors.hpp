
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <istream>
#include <optional>
#include <span>

namespace qilin::disc_sectors {

inline constexpr uint32_t payload_size = 2048;
inline constexpr uint32_t raw_size = 2352;

struct Layout {
    uint32_t stride = payload_size;
    uint8_t mode = 0;
    uint64_t start = 0;

    uint64_t logical_size(uint64_t file_size) const { return (file_size - start) / stride * payload_size; }
};

inline bool raw_header(std::span<const uint8_t> header, uint8_t mode) {
    if (header[0] || header[11] || header[15] != mode ||
        !std::all_of(header.begin() + 1, header.begin() + 11, [](uint8_t byte) { return byte == 0xff; }))
        return false;
    return mode == 1 || (!(header[18] & 0x20) && std::equal(header.begin() + 16, header.begin() + 20, header.begin() + 20));
}

inline uint32_t payload_offset(uint8_t mode) { return mode == 1 ? 16 : 24; }

// Inspect the first ISO volume descriptor to distinguish cooked images from raw CD data.
template<typename Read>
std::optional<Layout> detect(uint64_t file_size, const Read& read, uint64_t start = 0) {
    if (start > file_size) return std::nullopt;
    file_size -= start;
    std::array<uint8_t, 32> header{};
    if (file_size >= 17 * payload_size && file_size % payload_size == 0 &&
        read(start + 16 * payload_size, std::span(header).first(7)) && std::memcmp(header.data() + 1, "CD001", 5) == 0)
        return Layout{payload_size, 0, start};
    if (file_size < 17 * raw_size || file_size % raw_size != 0 || !read(start + 16 * raw_size, header))
        return std::nullopt;
    const uint8_t mode = header[15];
    if ((mode != 1 && mode != 2) || !raw_header(header, mode) ||
        std::memcmp(header.data() + payload_offset(mode) + 1, "CD001", 5) != 0)
        return std::nullopt;
    return Layout{raw_size, mode, start};
}

template<typename Read>
bool read_payload(Layout layout, uint64_t offset, std::span<uint8_t> out, const Read& read) {
    if (out.empty()) return true;
    if (layout.mode == 0) return read(layout.start + offset, out);
    constexpr size_t sectors_per_read = 16;
    std::array<uint8_t, raw_size * sectors_per_read> block;
    while (!out.empty()) {
        size_t within = static_cast<size_t>(offset % payload_size);
        const size_t available = std::min(out.size(), sectors_per_read * payload_size - within);
        const size_t sectors = (within + available + payload_size - 1) / payload_size;
        const uint64_t physical = layout.start + (offset / payload_size) * raw_size;
        const auto raw = std::span(block).first(sectors * raw_size);
        if (!read(physical, raw)) return false;
        for (size_t index = 0; index < sectors; ++index) {
            const auto sector = raw.subspan(index * raw_size, raw_size);
            if (!raw_header(sector, layout.mode)) return false;
            const size_t count = std::min(out.size(), payload_size - within);
            std::memcpy(out.data(), sector.data() + payload_offset(layout.mode) + within, count);
            out = out.subspan(count);
            within = 0;
        }
        offset += available;
    }
    return true;
}

inline bool read_stream(std::istream& file, uint64_t offset, std::span<uint8_t> bytes) {
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset));
    return static_cast<bool>(file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
}

}  // namespace qilin::disc_sectors
