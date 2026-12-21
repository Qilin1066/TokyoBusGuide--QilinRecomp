#include "iso.hpp"

#include <algorithm>
#include <cstring>

#include "qilin/disc_image_path.hpp"
#include "qilin/path.hpp"

namespace qilin::disc {

namespace fs = std::filesystem;

namespace {

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

[[noreturn]] void fail(const std::string& what) { throw DiscError(what); }

std::string number(uint64_t v) { return std::to_string(v); }

std::string trim(std::string_view s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.remove_suffix(1);
    return std::string(s);
}

int seek(std::FILE* f, uint64_t offset) {
#if defined(_WIN32)
    return _fseeki64(f, static_cast<long long>(offset), SEEK_SET);
#else
    return fseeko(f, static_cast<off_t>(offset), SEEK_SET);
#endif
}

constexpr int kMaxDepth = 32;
constexpr uint32_t kMaxDirectorySize = 16u << 20;

}  // namespace

std::string Disc::normalize(std::string_view path) {
    if (path.size() >= 6) {
        std::string head(path.substr(0, 6));
        for (char& c : head) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
        if (head == "CDROM0" || head == "CDROM:") {
            const size_t colon = path.find(':');
            if (colon != std::string_view::npos) path.remove_prefix(colon + 1);
        }
    }
    if (const size_t semi = path.rfind(';'); semi != std::string_view::npos) path = path.substr(0, semi);
    std::string out = "/";
    for (char c : path) {
        if (c == '\\') c = '/';
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
        if (c == '/' && out.back() == '/') continue;
        out.push_back(c);
    }
    if (out.size() > 1 && out.back() == '/') out.pop_back();
    if (out.size() > 1 && out.back() == '.') out.pop_back();  // "NAME." (no extension) as ISO9660 writes it
    return out;
}

Disc::~Disc() {
    if (file_) std::fclose(file_);
}

std::unique_ptr<Disc> Disc::open(const fs::path& path) {
    std::unique_ptr<Disc> d(new Disc());
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        d->folder_ = path;
        std::vector<std::pair<std::string, fs::path>> found;
        for (fs::recursive_directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            const std::string rel = utf8_path(fs::relative(it->path(), path, ec));
            found.emplace_back(normalize(rel), it->path());
        }
        if (ec) fail("can't list the folder " + utf8_path(path) + ": " + ec.message());
        std::sort(found.begin(), found.end());
        for (size_t i = 0; i < found.size(); ++i) {
            const auto& [name, host] = found[i];
            // Names that differ only in case (a case-sensitive file system) are one file on the disc: which is meant?
            if (i && found[i - 1].first == name)
                fail("the folder " + utf8_path(path) + " holds both " + utf8_path(found[i - 1].second) + " and " + utf8_path(host) +
                     ", one file on the disc");
            const uintmax_t size = fs::file_size(host, ec);
            if (ec) fail("can't size " + utf8_path(host) + ": " + ec.message());
            d->files_.push_back({name, 0, static_cast<uint64_t>(size)});
            d->host_.push_back(host);
        }
        if (d->files_.empty()) fail("the folder " + utf8_path(path) + " holds no files");
        return d;
    }
    const auto image = disc_sectors::image_file(path);
    if (!image) fail(utf8_path(path) + ": " + image.error());
    d->file_ = open_file(image->path, "rb");
    if (!d->file_) fail("can't open " + utf8_path(image->path));
    d->image_size_ = static_cast<uint64_t>(fs::file_size(image->path, ec));
    if (ec) fail("can't size " + utf8_path(image->path) + ": " + ec.message());
    d->image_ = true;
    try {
        d->parse_image(image->track_offset, image->declared_layout);
    } catch (const DiscError& e) {
        throw DiscError(utf8_path(path) + ": " + e.what());
    }
    return d;
}

std::unique_ptr<Disc> Disc::from_memory(std::vector<uint8_t> image) {
    std::unique_ptr<Disc> d(new Disc());
    d->image_ = true;
    d->image_size_ = image.size();
    d->memory_ = std::move(image);
    d->parse_image();
    return d;
}

void Disc::read_raw(uint64_t offset, std::span<uint8_t> out) const {
    if (offset > image_size_ || out.size() > image_size_ - offset)
        fail("read past the end of the image (" + number(out.size()) + " bytes at " + number(offset) + ", image " + number(image_size_) + ")");
    if (!disc_sectors::read_payload(layout_, offset, out, [this](uint64_t at, std::span<uint8_t> bytes) {
            return read_physical(at, bytes);
        }))
        fail("can't read " + number(out.size()) + " bytes at " + number(offset));
}

bool Disc::read_physical(uint64_t offset, std::span<uint8_t> out) const {
    if (!file_) {
        std::memcpy(out.data(), memory_.data() + offset, out.size());
        return true;
    }
    return seek(file_, offset) == 0 && std::fread(out.data(), 1, out.size(), file_) == out.size();
}

void Disc::parse_image(uint64_t track_offset, std::optional<disc_sectors::Layout> declared) {
    const auto layout = disc_sectors::detect(image_size_, [this](uint64_t at, std::span<uint8_t> bytes) {
        return read_physical(at, bytes);
    }, track_offset);
    if (declared && (!layout || !disc_sectors::same_layout(*layout, *declared)))
        fail("the image has no matching ISO9660 data at the CUE track's INDEX 01");
    if (layout) {
        layout_ = *layout;
        image_size_ = layout_.logical_size(image_size_);
    }
    // The volume descriptors start at sector 16 (32 KiB): anything shorter is no disc image (an empty or cut-off file).
    if (image_size_ < 18 * kSectorSize)
        fail("the file holds only " + number(image_size_) + " bytes, too few for a disc image (its first volume descriptor is at byte 32768)");
    if (image_size_ % kSectorSize) fail("the image's size (" + number(image_size_) + ") is not a whole number of 2048-byte sectors");
    // Volume descriptors from sector 16 until the terminator (type 255); the primary one is type 1.
    std::vector<uint8_t> pvd;
    for (uint32_t s = 16;; ++s) {
        std::vector<uint8_t> v(kSectorSize);
        read_raw(uint64_t(s) * kSectorSize, v);
        if (std::memcmp(v.data() + 1, "CD001", 5) != 0) fail("sector " + number(s) + " is not an ISO9660 volume descriptor");
        if (v[0] == 1 && pvd.empty()) pvd = v;
        if (v[0] == 255) break;
        if (s > 16 + 64) fail("no volume descriptor terminator");
    }
    if (pvd.empty()) fail("no primary volume descriptor");
    if (pvd[6] != 1) fail("primary volume descriptor version " + number(pvd[6]));
    if (le16(pvd.data() + 128) != kSectorSize) fail("logical block size " + number(le16(pvd.data() + 128)) + ", not 2048");
    volume_id_ = trim(std::string_view(reinterpret_cast<const char*>(pvd.data() + 40), 32));
    volume_sectors_ = le32(pvd.data() + 80);
    // A trimmed dump (the padding files at the end of the disc cut off) holds fewer sectors than the volume: accepted,
    // but reading a file past the image's end fails (readable() says which files are whole).
    if (volume_sectors_ < 18) fail("the volume has only " + number(volume_sectors_) + " sectors");
    const uint8_t* root = pvd.data() + 156;
    if (root[0] < 34) fail("bad root directory record");
    std::vector<uint32_t> seen;
    walk(le32(root + 2), le32(root + 10), "", 0, seen);
    // A path twice (sorted by path once, not a search of every file before it: tbg1's disc has 3,736 files).
    std::sort(files_.begin(), files_.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
    for (size_t i = 1; i < files_.size(); ++i)
        if (files_[i].path == files_[i - 1].path) fail(files_[i].path + " appears twice");
    std::sort(files_.begin(), files_.end(), [](const Entry& a, const Entry& b) { return a.lba != b.lba ? a.lba < b.lba : a.path < b.path; });
}

void Disc::walk(uint32_t lba, uint32_t size, const std::string& prefix, int depth, std::vector<uint32_t>& seen) {
    const std::string where = prefix.empty() ? "/" : prefix;
    if (depth > kMaxDepth) fail("directories nested deeper than " + number(kMaxDepth) + " at " + where);
    if (std::find(seen.begin(), seen.end(), lba) != seen.end()) fail("directory loop at " + where);
    seen.push_back(lba);
    if (size == 0 || size > kMaxDirectorySize) fail("directory " + where + " has size " + number(size));
    if (uint64_t(lba) * kSectorSize + size > uint64_t(volume_sectors_) * kSectorSize) fail("directory " + where + " lies outside the volume");
    std::vector<uint8_t> dir((size + kSectorSize - 1) / kSectorSize * kSectorSize);
    read_raw(uint64_t(lba) * kSectorSize, dir);
    size_t at = 0;
    while (at < size) {
        const uint8_t length = dir[at];
        if (length == 0) {  // the rest of this sector is padding
            at = (at / kSectorSize + 1) * kSectorSize;
            continue;
        }
        const uint8_t* r = dir.data() + at;
        if (length < 34 || at % kSectorSize + length > kSectorSize) fail("bad directory record in " + where + " at byte " + number(at));
        const uint8_t name_length = r[32];
        if (33u + name_length > length) fail("directory record name overruns its record in " + where);
        if (name_length == 0) fail("a directory record without a name in " + where + " at byte " + number(at));
        at += length;
        if (name_length == 1 && (r[33] == 0 || r[33] == 1)) continue;  // "." and ".."
        const std::string name(reinterpret_cast<const char*>(r + 33), name_length);
        for (char c : name)
            if (static_cast<unsigned char>(c) < 0x20 || c == '/' || c == '\\') fail("bad character in a name in " + where);
        const std::string path = normalize(prefix + "/" + name);
        const uint8_t flags = r[25];
        if (flags & 0x80) fail(path + " spans several extents (not supported)");
        if (r[1] != 0) fail(path + " has an extended attribute record (not supported)");
        // Interleaved (file unit size, gap size): its sectors aren't the run from its extent that read() takes.
        if (r[26] != 0 || r[27] != 0) fail(path + " is recorded interleaved (not supported)");
        const uint32_t extent = le32(r + 2), bytes = le32(r + 10);
        if (flags & 0x02) {
            walk(extent, bytes, path, depth + 1, seen);
        } else {
            if (uint64_t(extent) * kSectorSize + bytes > uint64_t(volume_sectors_) * kSectorSize)
                fail(path + " (LBA " + number(extent) + ", " + number(bytes) + " bytes) lies outside the volume");
            files_.push_back({path, extent, bytes});
        }
    }
}

bool Disc::truncated() const { return image_ && uint64_t(volume_sectors_) * kSectorSize > image_size_; }

bool Disc::readable(const Entry& file) const { return !image_ || uint64_t(file.lba) * kSectorSize + file.size <= image_size_; }

const Entry* Disc::find(std::string_view path) const {
    const std::string key = normalize(path);
    for (const Entry& e : files_)
        if (e.path == key) return &e;
    return nullptr;
}

const Entry& Disc::get(std::string_view path) const {
    const Entry* e = find(path);
    if (!e) fail("no file " + std::string(path) + " on the disc");
    return *e;
}

const Entry* Disc::file_at(uint32_t lba) const {
    if (!image_) return nullptr;
    for (const Entry& e : files_)
        if (lba >= e.lba && uint64_t(lba) < e.lba + (e.size + kSectorSize - 1) / kSectorSize) return &e;
    return nullptr;
}

fs::path Disc::host_path(const Entry& file) const {
    if (image_ || files_.empty() || &file < files_.data() || &file >= files_.data() + files_.size()) return {};
    return host_[static_cast<size_t>(&file - files_.data())];
}

void Disc::read(const Entry& file, uint64_t offset, std::span<uint8_t> out) const {
    if (offset > file.size || out.size() > file.size - offset) fail("read past the end of " + file.path);
    if (image_) return read_raw(uint64_t(file.lba) * kSectorSize + offset, out);
    const size_t index = static_cast<size_t>(&file - files_.data());
    if (index >= files_.size()) fail("not one of this disc's files: " + file.path);
    std::FILE* f = open_file(host_[index], "rb");
    if (!f) fail("can't open " + utf8_path(host_[index]));
    const bool ok = seek(f, offset) == 0 && std::fread(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    if (!ok) fail("can't read " + utf8_path(host_[index]));
}

std::vector<uint8_t> Disc::read_file(std::string_view path) const {
    const Entry& e = get(path);
    if (e.size > (uint64_t(1) << 31)) fail(e.path + " is too large to read whole");
    std::vector<uint8_t> out(static_cast<size_t>(e.size));
    read(e, 0, out);
    return out;
}

void Disc::read_sectors(uint32_t lba, uint32_t count, std::span<uint8_t> out) const {
    if (!image_) fail("reading sectors needs a disc image, not a folder");
    if (out.size() != uint64_t(count) * kSectorSize) fail("read_sectors: buffer size doesn't match the sector count");
    read_raw(uint64_t(lba) * kSectorSize, out);
}

}  // namespace qilin::disc
