// The game disc: an ISO9660 image (cooked 2048-byte or raw 2352-byte data sectors), or a folder holding the disc's files.
//
// Reusable by the runtime (part G's CD/DVD service): this file and iso.cpp depend on the C++ standard library and
// qilin/path.hpp only, use no std::format, and report every problem by throwing qilin::disc::DiscError (catch it
// and call rt::fatal in runtime code). Add recomp/src/iso.cpp to the runtime target and recomp/src to its include
// path to use it.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "qilin/disc_sectors.hpp"

namespace qilin::disc {

inline constexpr uint32_t kSectorSize = 2048;

struct DiscError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Entry {
    std::string path;  // "/MODULES/LIBSD.IRX": '/'-separated, as on the disc, ";1" removed
    uint32_t lba = 0;  // first sector (0 for a folder's files)
    uint64_t size = 0;
};

class Disc {
public:
    // An .iso file or a folder of extracted files (throws DiscError).
    static std::unique_ptr<Disc> open(const std::filesystem::path& path);
    // An image held in memory (tests).
    static std::unique_ptr<Disc> from_memory(std::vector<uint8_t> image);
    ~Disc();
    Disc(const Disc&) = delete;
    Disc& operator=(const Disc&) = delete;

    bool is_image() const { return image_; }
    const std::string& volume_id() const { return volume_id_; }  // empty for a folder
    uint32_t volume_sectors() const { return volume_sectors_; }
    // The image holds fewer sectors than its volume (a trimmed dump); files past its end can't be read.
    bool truncated() const;
    bool readable(const Entry& file) const;
    uint64_t image_bytes() const { return image_size_; }  // the image's payload size (0 for a folder)
    const std::vector<Entry>& files() const { return files_; }  // every file, in disc order (LBA) for an image

    // Case-insensitive; accepts "cdrom0:\\SYSTEM.CNF;1", "\\MODULES\\X.IRX", "modules/x.irx". Null if absent.
    const Entry* find(std::string_view path) const;
    const Entry& get(std::string_view path) const;  // throws if absent
    // The file whose sectors hold `lba` (image only), or null.
    const Entry* file_at(uint32_t lba) const;

    // A folder's file as the host names it (empty for an image's, or for an Entry that isn't this disc's).
    std::filesystem::path host_path(const Entry& file) const;

    void read(const Entry& file, uint64_t offset, std::span<uint8_t> out) const;
    std::vector<uint8_t> read_file(std::string_view path) const;
    // Raw sectors by LBA (image only): what the drive returns.
    void read_sectors(uint32_t lba, uint32_t count, std::span<uint8_t> out) const;

    // Normalises a disc path for comparison: upper case, '/' separators, leading "cdrom0:" and ";1" removed.
    static std::string normalize(std::string_view path);

private:
    Disc() = default;
    bool read_physical(uint64_t offset, std::span<uint8_t> out) const;
    void read_raw(uint64_t offset, std::span<uint8_t> out) const;
    void parse_image(uint64_t track_offset = 0, std::optional<disc_sectors::Layout> declared = {});
    void walk(uint32_t lba, uint32_t size, const std::string& prefix, int depth, std::vector<uint32_t>& seen);

    bool image_ = false;
    std::FILE* file_ = nullptr;          // .iso
    std::vector<uint8_t> memory_;        // from_memory
    disc_sectors::Layout layout_;
    uint64_t image_size_ = 0;  // bytes of 2048-byte sector payloads
    std::filesystem::path folder_;       // a folder
    std::string volume_id_;
    uint32_t volume_sectors_ = 0;
    std::vector<Entry> files_;
    std::vector<std::filesystem::path> host_;  // a folder's host paths, parallel to files_
};

}  // namespace qilin::disc
