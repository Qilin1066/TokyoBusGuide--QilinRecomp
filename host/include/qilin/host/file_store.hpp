#pragma once
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <filesystem>
#include <functional>
#include <string_view>
#include <string>

namespace qilin::host {
// read_file and atomic_copy wait for a file another program holds (kHeldWait).
// Unique sibling temporary, checked write/flush/close, then atomic replacement.
// Failure before replacement preserves the destination, including on Windows.
bool read_file(const std::filesystem::path& path, std::string& bytes, bool* missing = nullptr, size_t limit = std::numeric_limits<size_t>::max());
// How long a file another program holds is waited for before it is given up on.
inline constexpr std::chrono::milliseconds kHeldWait{2000};
// `open`, which opens `path` for reading, tried again while another program holds that file without sharing it (a virus
// scanner, a cloud folder's upload, a backup: on Windows, usually for a moment). False: `open` failed; `held` says
// whether the file was still held after `wait`: it is there, and must not be taken for missing or damaged.
bool retry_while_held(const std::filesystem::path& path, const std::function<bool()>& open, std::chrono::milliseconds wait = kHeldWait,
                      bool* held = nullptr);
// Publish an already flushed regular file by renaming it over its destination.
bool atomic_replace_staged(const std::filesystem::path& staged, const std::filesystem::path& destination);
// Stream a regular file through the same checked replacement path.
bool atomic_copy(const std::filesystem::path& source, const std::filesystem::path& destination);
// Checked in-place updates for the VMU's small packets; a new file gets the
// complete image without replacing a file created concurrently. Existing files
// must already have the expected size.
bool write_range(const std::filesystem::path& destination, const uint8_t* image, size_t size, size_t offset, size_t count);
// Publish a new file without replacing an existing entry. Add a numbered suffix on collision.
// Return the chosen path, or an empty path on failure.
std::filesystem::path atomic_write_unique(const std::filesystem::path& path, const std::function<bool(std::FILE*)>& write);
// Publish a complete new file only if the destination does not exist.
bool atomic_create(const std::filesystem::path& destination, const std::function<bool(std::FILE*)>& write);
bool atomic_write(const std::filesystem::path& destination, std::string_view text);
// The writer borrows the file. Publish only if writing, flushing, and closing all succeed.
bool atomic_write(const std::filesystem::path& destination, const std::function<bool(std::FILE*)>& write);
}
