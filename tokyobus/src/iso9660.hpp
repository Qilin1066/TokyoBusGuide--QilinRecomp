#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <istream>
#include <optional>
#include <span>

#include "qilin/disc_sectors.hpp"

namespace tokyobus::iso9660 {

inline constexpr uint32_t sector_size = 2048;
using Sector = std::array<uint8_t, sector_size>;

constexpr uint32_t sector_count(uint32_t bytes) {
    return bytes / sector_size + (bytes % sector_size != 0);
}

// Directory records stay within the declared extent and within one sector.
inline bool valid_record(std::span<const uint8_t> extent, size_t offset) {
    if (offset >= extent.size()) return false;
    const size_t available = std::min(extent.size() - offset, sector_size - offset % sector_size);
    if (available < 34) return false;
    const uint8_t* record = extent.data() + offset;
    return record[0] >= 34 && record[0] <= available && record[32] <= record[0] - 33;
}

struct Extent {
    uint32_t sector, size;
};

inline std::optional<Extent> record_extent(std::span<const uint8_t> directory, size_t offset) {
    if (!valid_record(directory, offset)) return std::nullopt;
    const auto le32 = [](const uint8_t* bytes) {
        return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) | (uint32_t{bytes[3]} << 24);
    };
    const auto* record = directory.data() + offset;
    const uint32_t start = le32(record + 2), size = le32(record + 10);
    if (start != std::byteswap(le32(record + 6)) || size != std::byteswap(le32(record + 14))) return std::nullopt;
    const uint64_t sector = uint64_t{start} + record[1];  // extended attribute blocks precede the data
    if (sector > UINT32_MAX) return std::nullopt;
    return Extent{static_cast<uint32_t>(sector), size};
}

inline bool read_primary(std::istream& image, qilin::disc_sectors::Layout layout, uint64_t sectors, Sector& out) {
    constexpr uint32_t first_descriptor = 16;
    const auto read = [&](uint64_t offset, std::span<uint8_t> bytes) {
        return qilin::disc_sectors::read_stream(image, offset, bytes);
    };
    for (uint64_t at = first_descriptor; at < sectors; ++at) {
        if (!qilin::disc_sectors::read_payload(layout, at * sector_size, out, read) ||
            std::memcmp(out.data() + 1, "CD001", 5) != 0)
            return false;
        if (out[0] == 255) break;
        if (out[0] == 1)
            return out[6] == 1 && out[128] == 0 && out[129] == 8 && out[130] == 8 && out[131] == 0;
    }
    return false;
}

}  // namespace tokyobus::iso9660
