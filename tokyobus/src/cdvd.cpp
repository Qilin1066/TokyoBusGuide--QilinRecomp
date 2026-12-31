// The disc image and cdvdfsv's RPC servers (cdvd.hpp, docs/iop.md for the layouts as libcdvd sends them).
#include "cdvd.hpp"

#include <algorithm>
#include <charconv>
#include <ctime>
#include <cstdio>
#include <cstring>
#include <limits>

#include "disc_wait.hpp"
#include "iop.hpp"
#include "qilin/disc_image_path.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus::iop {

namespace rt = qilin::rt;
namespace {
constexpr uint32_t kIllegalPosition = 0x20, kIllegalLength = 0x21, kParameterError = 0x22;
constexpr uint32_t kDiscReady = 2;
constexpr uint32_t kStopped = 0, kSpinning = 2, kPaused = 0x0A;

std::optional<uint32_t> parse_version(std::string_view text) {
    uint32_t version = 0;
    if (text.empty()) return std::nullopt;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), version);
    if (error != std::errc{} || end != text.data() + text.size() || !version) return std::nullopt;
    return version;
}

bool ee_destination(uint32_t address, uint32_t count) {
    return Iop::ee_physical(address) != 0 && Iop::ee_range(address, count);
}

// A seek to a sector the disc hasn't. (A read past the end stops the game: Cdvd::read_sectors.)
uint32_t seek_error(const Disc& disc, uint32_t sector) { return sector >= disc.sectors() ? kIllegalPosition : 0; }
}  // namespace

// ---- Disc ----

// ASCII case folding (ISO 9660's names are ASCII; the C locale's toupper leaves every other byte as it is too), without
// a library call per character: a lookup compares the name with every entry of each directory on its path.
static char ascii_upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }
static bool same_name(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (ascii_upper(a[i]) != ascii_upper(b[i])) return false;
    return true;
}

static DiscFile record_of(const uint8_t* r, iso9660::Extent extent) {
    DiscFile f;
    f.lsn = extent.sector;
    f.size = extent.size;
    std::memcpy(f.iso_date.data(), r + 18, 7);
    f.directory = (r[25] & 2) != 0;
    const uint8_t len = r[32];
    f.name.assign(reinterpret_cast<const char*>(r + 33), len);
    const size_t semi = f.name.find(';');
    if (semi != std::string::npos) {
        if (const auto version = parse_version(std::string_view(f.name).substr(semi + 1))) {
            f.version = *version;
            f.name.resize(semi);
        }
    }
    if (!f.name.empty() && f.name.back() == '.') f.name.pop_back();  // "NAME." for a file with no extension
    return f;
}

std::optional<Disc::Image> Disc::load(const std::filesystem::path& path) {
    const auto source = qilin::disc_sectors::image_file(path);
    if (!source) return std::nullopt;
    Image image;
    image.file.open(source->path, std::ios::binary);
    if (!image.file) return std::nullopt;
    image.file.seekg(0, std::ios::end);
    const std::streamoff bytes = image.file.tellg();
    const auto read = [&](uint64_t offset, std::span<uint8_t> out) {
        return qilin::disc_sectors::read_stream(image.file, offset, out);
    };
    const auto layout = bytes < 0 ? std::nullopt : qilin::disc_sectors::detect(static_cast<uint64_t>(bytes), read, source->track_offset);
    const uint64_t sectors = layout ? layout->logical_size(static_cast<uint64_t>(bytes)) / kSectorSize : 0;
    if (!layout || sectors > std::numeric_limits<uint32_t>::max() ||
        (source->declared_layout && !qilin::disc_sectors::same_layout(*source->declared_layout, *layout)))
        return std::nullopt;
    if (!iso9660::read_primary(image.file, *layout, sectors, image.volume)) return std::nullopt;
    const auto root = iso9660::record_extent(image.volume, 156);
    if (!root) return std::nullopt;
    image.root = record_of(image.volume.data() + 156, *root);
    if (!image.root.directory || image.root.size == 0 || uint64_t(image.root.lsn) + iso9660::sector_count(image.root.size) > sectors)
        return std::nullopt;
    image.root.name.clear();
    image.layout = *layout;
    image.sectors = static_cast<uint32_t>(sectors);
    return image;
}

bool Disc::open(const std::filesystem::path& path) {
    const std::lock_guard lock(io_);
    open_.store(false, std::memory_order_release);
    if (file_.is_open()) file_.close();
    sectors_ = 0;
    root_ = {};
    dirs_.clear();
    auto image = load(path);
    if (!image) return false;
    path_ = path;
    file_ = std::move(image->file);
    volume_ = image->volume;
    root_ = std::move(image->root);
    layout_ = image->layout;
    sectors_ = image->sectors;
    open_.store(true, std::memory_order_release);
    return true;
}

bool Disc::reopen() {
    auto image = load(path_);
    if (!image || image->sectors != sectors_ || image->volume != volume_ || !qilin::disc_sectors::same_layout(image->layout, layout_)) return false;
    file_ = std::move(image->file);
    return true;
}

void Disc::read(uint32_t lsn, uint32_t count, uint8_t* out) {
    if (!try_read(lsn, count, out))
        rt::fatal("IOP: cannot read %u disc sectors at %u", count, lsn);
}

bool Disc::read_piece(uint32_t lsn, uint32_t count, uint8_t* out) {
    return qilin::disc_sectors::read_payload(layout_, uint64_t{lsn} * kSectorSize, {out, size_t{count} * kSectorSize},
                                             [&](uint64_t offset, std::span<uint8_t> bytes) {
                                                 return qilin::disc_sectors::read_stream(file_, offset, bytes);
                                             });
}

bool Disc::try_read(uint32_t lsn, uint32_t count, uint8_t* out) {
    // In pieces of kReadPiece sectors, the lock let go between them: a long read on one thread (the IOP's host thread's
    // LIBSTM scatter reads and sceCdRead took up to 610 ms on a cold image) held it whole, and the guest's thread looking
    // a file up meanwhile (a directory not read yet) waited for all of it. Now it waits for one piece at most.
    constexpr uint32_t kReadPiece = 64;  // (128 KiB)
    for (uint32_t done = 0;;) {
        const uint32_t at = lsn + done, n = std::min(count - done, kReadPiece);
        uint8_t* const to = out ? out + size_t{done} * kSectorSize : nullptr;
        {
            const DiscWait::Reading now(disc_wait());
            const std::lock_guard lock(io_);
            if (!is_open() || uint64_t{lsn} + count > sectors_) return false;
            if (done == count) return true;
            if (!out) return false;
            if (read_piece(at, n, to)) {
                done += n;
                continue;
            }
        }
        rt::log("the disc image can't be read at sector %u: tried again", at);
        if (!disc_wait().read([&] {
                const std::lock_guard lock(io_);
                return reopen() && read_piece(at, n, to);
            }))
            return false;
        rt::log("the disc image can be read again");
        done += n;
    }
}

const std::vector<DiscFile>& Disc::list(const DiscFile& directory) {
    static const std::vector<DiscFile> kNone;
    if (!directory.directory || !directory.size) return kNone;
    const auto key = std::make_pair(directory.lsn, directory.size);
    if (const auto it = dirs_.find(key); it != dirs_.end()) return it->second;
    const uint32_t count = iso9660::sector_count(directory.size);
    if (uint64_t(directory.lsn) + count > sectors_) return kNone;
    std::vector<DiscFile> out;
    iso9660::Sector data;
    for (uint32_t index = 0; index < count; ++index) {
        if (!try_read(directory.lsn + index, 1, data.data())) return kNone;
        const auto entries = std::span(data).first(std::min(kSectorSize, directory.size - index * kSectorSize));
        for (size_t off = 0; off < entries.size() && entries[off] != 0; off += entries[off]) {
            const auto extent = iso9660::record_extent(entries, off);
            if (!extent) return kNone;
            const uint8_t* r = data.data() + off;
            if (!(r[32] == 1 && (r[33] == 0 || r[33] == 1))) {
                if (extent->size && uint64_t(extent->sector) + iso9660::sector_count(extent->size) > sectors_) return kNone;
                out.push_back(record_of(r, *extent));
            }
        }
    }
    return dirs_.emplace(key, std::move(out)).first->second;
}

std::optional<DiscFile> Disc::find(std::string_view path) {
    if (!is_open()) rt::fatal("IOP: disc lookup of \"%.*s\" with no disc image", static_cast<int>(path.size()),
                                    path.data());
    if (const size_t colon = path.find(':'); colon != std::string_view::npos) path.remove_prefix(colon + 1);
    const bool trailing_separator = !path.empty() && (path.back() == '/' || path.back() == '\\');
    const DiscFile* cur = &root_;  // root_ or an entry of dirs_ (std::map's elements stay where they are)
    while (!path.empty()) {
        while (!path.empty() && (path.front() == '\\' || path.front() == '/')) path.remove_prefix(1);
        if (path.empty()) break;
        const size_t sep = path.find_first_of("\\/");
        std::string_view part = path.substr(0, sep);
        path = sep == std::string_view::npos ? std::string_view{} : path.substr(sep);
        const size_t semi = part.find(';');
        std::optional<uint32_t> version;
        if (semi != std::string_view::npos) {
            version = parse_version(part.substr(semi + 1));
            if (!version) return std::nullopt;
            part = part.substr(0, semi);
        }
        if (!part.empty() && part.back() == '.') part.remove_suffix(1);
        if (!cur->directory) return std::nullopt;
        const DiscFile* next = nullptr;
        for (const DiscFile& f : list(*cur)) {
            // A record written without a version (some image tools leave ";1" off) is version 1, as sceCdSearchFile
            // reports it: "SYSTEM.CNF;1" finds it.
            if (same_name(f.name, part) && (!version || *version == (f.version ? f.version : 1))) {
                next = &f;
                break;
            }
        }
        if (!next) return std::nullopt;
        cur = next;
    }
    if (trailing_separator && !cur->directory) return std::nullopt;
    return *cur;
}

// ---- Cdvd ----

Cdvd::Cdvd(Iop& iop) : iop_(iop) {}

Disc& Cdvd::disc() {
    if (disc_.is_open()) return disc_;
    // The game's disc was checked at start (main.cpp reads its SYSTEM.CNF and boot ELF): one that isn't there now is
    // not a drive state the game should see, it's an image gone or broken under a running game (disc_wait.hpp).
    if (iop_.config().disc.empty()) rt::fatal("IOP: the game reads the disc, and no disc image was given");
    if (!disc_wait().read([&] { return disc_.open(iop_.config().disc); }))
        rt::fatal("IOP: %s can't be opened as an ISO 9660 disc image", qilin::utf8_path(iop_.config().disc).c_str());
    drive_status_ = kPaused;
    return disc_;
}

// A read the game's own disc can't answer: past the end of the image (cut short) or the host's file failing.
void Cdvd::read_sectors(uint32_t lsn, uint32_t count, uint8_t* out) {
    Disc& image = disc();
    if (uint64_t{lsn} + count > image.sectors())
        rt::fatal("IOP: a disc read of %u sectors at %u, past the image's %u sectors (is %s complete?)", count, lsn,
                  image.sectors(), qilin::utf8_path(iop_.config().disc).c_str());
    if (!image.try_read(lsn, count, out)) rt::fatal("IOP: the disc image can't be read at sector %u", lsn);
}

void Cdvd::read_for(RpcCall& c, bool to_iop, uint32_t address, uint32_t lsn, uint32_t count, uint32_t skip, uint32_t n) {
    Disc& image = disc();
    if (uint64_t{lsn} + count > image.sectors())
        rt::fatal("IOP: a disc read of %u sectors at %u, past the image's %u sectors (is %s complete?)", count, lsn,
                  image.sectors(), qilin::utf8_path(iop_.config().disc).c_str());
    if (uint64_t{skip} + n > uint64_t{count} * kSectorSize) rt::fatal("IOP: a disc read's bytes lie outside its sectors");
    auto read = [&image, lsn, count, skip](std::span<uint8_t> out) {
        if (skip == 0 && out.size() == size_t{count} * kSectorSize) return image.try_read(lsn, count, out.data());
        std::vector<uint8_t> sectors(size_t{count} * kSectorSize);
        if (!image.try_read(lsn, count, sectors.data())) return false;
        if (!out.empty()) std::memcpy(out.data(), sectors.data() + skip, out.size());
        return true;
    };
    char failure[96];
    std::snprintf(failure, sizeof failure, "IOP: the disc image can't be read at sector %u", lsn);
    if (to_iop) c.iop_write_host(address, n, std::move(read), failure);
    else c.ee_write_host(address, n, std::move(read), failure);
}

static bool is_dvd(const Disc& disc) { return disc.sectors() > 360000; }

uint64_t Cdvd::read_cycles(uint64_t bytes) {
    if (iop_.config().instant_cd) return 0;
    // DVD 4x (5.54 MB/s), CD 24x (3.6 MB/s), plus a little command latency.
    const uint64_t rate = is_dvd(disc_) ? 5'540'000 : 3'600'000;
    return bytes * kEeHz / rate + kEeHz / 2000;
}

static uint8_t bcd(int v) { return static_cast<uint8_t>((v / 10) << 4 | (v % 10)); }

void Cdvd::scmd(RpcCall& c) {
    switch (c.fn) {
    case 0x01: {  // sceCdReadClock: result, then sceCdCLOCK {stat, second, minute, hour, pad, day, month, year} BCD
        if (c.recv.size() < 4) return;
        c.ret(0, 0);
        if (c.recv.size() < 12) return;
        // The console's clock (Config::time_zone, the settings' [console] time_zone), not the host's time zone.
        const std::time_t t = std::time(nullptr);
        if (t == std::time_t{-1}) return;
        std::tm tm{};
        if (!console_time(t, iop_.config().time_zone, tm)) return;
        const uint8_t clock[8] = {0, bcd(tm.tm_sec), bcd(tm.tm_min), bcd(tm.tm_hour), 0, bcd(tm.tm_mday),
                                  bcd(tm.tm_mon + 1), bcd(tm.tm_year % 100)};
        std::memcpy(c.recv.data() + 4, clock, 8);
        c.ret(0, 1);
        return;
    }
    case 0x03: c.ret(0, is_dvd(disc()) ? 0x14 : 0x12); return;  // sceCdGetDiskType: SCECdPS2DVD / SCECdPS2CD
    case 0x04: c.ret(0, error_); return;               // sceCdGetError
    case 0x05: c.ret(0, 1); if (c.recv.size() >= 8) c.ret(4, 0); return;  // sceCdTrayReq: done, tray not moved
    case 0x0C: disc(); c.ret(0, drive_status_); return;  // sceCdStatus
    case 0x16: c.ret(0, 1); return;                    // sceCdBreak
    case 0x22: c.ret(0, 1); return;                    // sceCdMmode
    case 0x23: c.ret(0, 1); return;                    // sceCdChangeThreadPriority
    default: rt::fatal("IOP: cdvd S-command 0x%x is not implemented", c.fn);
    }
}

void Cdvd::ncmd(RpcCall& c) {
    switch (c.fn) {
    case 0x01: {  // sceCdRead: {lsn, sectors, EE buffer, sceCdRMode(4), EE align buffer, EE progress word}
        if (c.send.size() < 0x14) { error_ = kParameterError; return; }
        const uint32_t lsn = c.arg(0), count = c.arg(4), buf = c.arg(8), align = c.arg(0x10);
        const uint32_t progress = c.send.size() >= 0x18 ? c.arg(0x14) : 0;
        if (c.send[0xE] != 0)
            rt::fatal("IOP: sceCdRead with data pattern %u (raw sectors): not implemented", c.send[0xE]);
        if (count > UINT32_MAX / kSectorSize) { error_ = kIllegalLength; return; }
        const uint32_t bytes = count * kSectorSize;
        const uint32_t align_size = align ? 8 : 0, progress_size = progress ? 4 : 0;
        if ((bytes && !ee_destination(buf, bytes)) || (align && !ee_destination(align, align_size)) ||
            (progress && !ee_destination(progress, progress_size)) || Iop::ee_overlap(buf, bytes, align, align_size) ||
            Iop::ee_overlap(buf, bytes, progress, progress_size) || Iop::ee_overlap(align, align_size, progress, progress_size)) {
            error_ = kParameterError;
            return;
        }
        if (bytes) read_for(c, false, buf, lsn, count, 0, bytes);  // (on the host thread, the answer waiting for it)
        // No head/tail fix-up is needed because the complete buffer is written at delivery.
        const uint8_t zero[8] = {};
        if (align) c.ee_write(align, zero);
        if (progress) c.ee_write32(progress, bytes);
        error_ = 0;
        if (bytes) drive_status_ = kPaused;
        c.delay = read_cycles(bytes);
        return;
    }
    case 0x05: {  // sceCdSeek
        Disc& image = disc();
        error_ = c.send.size() < 4 ? kParameterError : seek_error(image, c.arg(0));
        if (!error_) drive_status_ = kPaused;
        return;
    }
    case 0x06: case 0x07: case 0x08:  // sceCdStandby, sceCdStop, sceCdPause
        disc();
        error_ = 0;
        drive_status_ = c.fn == 0x06 ? kSpinning : c.fn == 0x07 ? kStopped : kPaused;
        return;
    case 0x0E: disc(); c.ret(0, kDiscReady); return;  // sceCdDiskReady (non-blocking)
    case 0x0F: {
        // sceCdReadChain: up to 64 links, ended by LSN -1, then the read mode and the EE progress word.
        // Bit 0 of a destination selects IOP RAM.
        const uint8_t pattern = c.send.size() > 0x30E ? c.send[0x30E] : 0;
        if (pattern != 0) rt::fatal("IOP: sceCdReadChain with data pattern %u (raw sectors): not implemented", pattern);
        const uint32_t progress = c.send.size() >= 0x314 ? c.arg(0x310) : 0;
        if (progress && !ee_destination(progress, 4)) { error_ = kParameterError; return; }
        error_ = 0;
        uint32_t bytes = 0;
        for (uint32_t i = 0; i < 64; ++i) {
            if (c.send.size() < i * 12 + 4) { error_ = kParameterError; break; }
            const uint32_t lsn = c.arg(i * 12);
            if (lsn == 0xFFFFFFFF) break;
            if (c.send.size() < (i + 1) * 12) { error_ = kParameterError; break; }
            const uint32_t count = c.arg(i * 12 + 4), buf = c.arg(i * 12 + 8);
            if (count > (UINT32_MAX - bytes) / kSectorSize) { error_ = kIllegalLength; break; }
            const uint32_t size = count * kSectorSize;
            if (!size) continue;
            const bool to_iop = (buf & 1) != 0;
            if (to_iop ? !Iop::iop_range(buf & ~1u, size)
                       : !ee_destination(buf, size) || Iop::ee_overlap(buf, size, progress, progress ? 4 : 0)) {
                error_ = kParameterError;
                break;
            }
            read_for(c, to_iop, to_iop ? buf & ~1u : buf, lsn, count, 0, size);
            bytes += size;
        }
        if (progress) c.ee_write32(progress, bytes);
        if (bytes) drive_status_ = kPaused;
        c.delay = read_cycles(bytes);
        return;
    }
    default: rt::fatal("IOP: cdvd N-command 0x%x is not implemented", c.fn);
    }
}

void Cdvd::search_file(RpcCall& c) {
    // tbg1 (0x124 bytes): sceCdlFILE (0x20), name[256], EE address of the result.
    // tbg2 (0x12C bytes): sceCdlFILE (0x24, a flag word added), name[256], EE address, layer.
    const bool v2 = c.send.size() >= 0x12C;
    const uint32_t file_size = v2 ? 0x24 : 0x20;
    if (c.recv.size() < 4) return;
    c.ret(0, 0);
    if (c.send.size() < file_size + 0x104) return;
    if (v2 && c.arg(file_size + 0x104) != 0) return;  // this cooked image represents one layer
    const std::string name = c.str(file_size, 256);
    const uint32_t dest = c.arg(file_size + 0x100);
    if (!ee_destination(dest, file_size)) return;
    const auto f = disc().find(name);
    if (!f || f->directory) {
        rt::log("IOP: sceCdSearchFile(\"%s\"): not on the disc", name.c_str());
        return;
    }
    std::vector<uint8_t> out(file_size);
    wr32(out.data(), f->lsn);
    wr32(out.data() + 4, f->size);
    const std::string n = f->name + ";" + std::to_string(f->version ? f->version : 1);
    std::memcpy(out.data() + 8, n.data(), std::min<size_t>(n.size(), 15));
    // date: {0, second, minute, hour, day, month, year (16 bits)}
    out[0x18] = 0;
    out[0x19] = f->iso_date[5];
    out[0x1A] = f->iso_date[4];
    out[0x1B] = f->iso_date[3];
    out[0x1C] = f->iso_date[2];
    out[0x1D] = f->iso_date[1];
    wr16(out.data() + 0x1E, static_cast<uint16_t>(1900 + f->iso_date[0]));
    c.ee_write(dest, out);
    c.ret(0, 1);
}

void Cdvd::install() {
    error_ = 0;
    drive_status_ = disc_.is_open() ? kPaused : kStopped;
    iop_.add_server({0x80000592, 0x10, [](RpcCall& c) {  // sceCdInit
                         if (c.fn != 0) rt::fatal("IOP: cdvd init function 0x%x", c.fn);
                         c.ret(0, 1);
                     }, "cdvdfsv"});
    iop_.add_server({0x80000593, 0x100, [this](RpcCall& c) { scmd(c); }, "cdvdfsv"});
    iop_.add_server({0x80000595, 0x400, [this](RpcCall& c) { ncmd(c); }, "cdvdfsv"});
    // tbg1's libcdvd (0x147c98, from sceCdInit) calls 0x80000596 function 1 without data, nowait, with the same end
    // function as its reads and an end argument holding 0xB: the start of its callback thread's cycle. Ended at once
    // (the end only signals libcdvd's sync semaphore, created with a maximum of 1, and wakes the callback thread if
    // the game set a callback: tbg1 never calls sceCdCallback).
    iop_.add_server({0x80000596, 0x100, [](RpcCall& c) {
                         if (c.fn != 1) rt::fatal("IOP: cdvd server 0x80000596 function 0x%x is not known", c.fn);
                     }, "cdvdfsv"});
    iop_.add_server({0x80000597, 0x200, [this](RpcCall& c) {
                         if (c.fn != 0) rt::fatal("IOP: cdvd search-file function 0x%x", c.fn);
                         search_file(c);
                     }, "cdvdfsv"});
    iop_.add_server({0x8000059A, 0x10, [this](RpcCall& c) {  // sceCdDiskReady(0): blocking
                         if (c.fn != 0) rt::fatal("IOP: cdvd disk-ready function 0x%x", c.fn);
                         disc();
                         c.ret(0, kDiscReady);
                     }, "cdvdfsv"});
    // tbg2's libcdvd 3.0 sceCdDiskReady(mode) (0x1167d0, at boot from 0x129b00): function 0 {mode} -> [0] the state
    // (2 SCECdComplete, 6 SCECdNotReady); it falls back to 0x8000059A when this server isn't there.
    iop_.add_server({0x8000059C, 0x10, [this](RpcCall& c) {
                         if (c.fn != 0) rt::fatal("IOP: cdvd server 0x8000059C function 0x%x is not known", c.fn);
                         disc();
                         c.ret(0, kDiscReady);
                     }, "cdvdfsv"});
}

}  // namespace tokyobus::iop
