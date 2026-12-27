// PNG files of RGBA8 pictures : the texture packs' files. Written by png_write.cpp;
// read by png_read.cpp, and by SDL's reader what that leaves (palettes, 16 bits, interlaced).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace qilin::host {

// `rgba`: width * height pixels, rows top to bottom, each pixel's bytes red,
// green, blue, alpha (a little-endian uint32_t 0xAABBGGRR). False, with the
// reason in `error`, if it can't be read or written.
bool save_png(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint32_t* rgba, std::string& error);
// A texture dump never replaces an existing entry.
enum class NewPng { written, kept, failed };
NewPng save_new_png(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint32_t* rgba, std::string& error);
bool load_png(const std::filesystem::path& file, uint32_t& width, uint32_t& height, std::vector<uint32_t>& rgba,
              std::string& error, uint32_t max_dimension = 16384);

}  // namespace qilin::host
