// The disc image and cdvdfsv's RPC servers (cdvd.hpp, docs/iop.md for the layouts as libcdvd sends them).
#include "cdvd.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <ctime>
#include <cstring>
#include <limits>

#include "iop.hpp"
#include "iso9660.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus::iop {

namespace rt = qilin::rt;
namespace {
constexpr uint32_t kNoDisc = 0x12, kUnsupportedMedia = 0x14, kIllegalPosition = 0x20, kIllegalLength = 0x21,
                   kParameterError = 0x22, kReadError = 0x30, kEndOfMedia = 0x32;
constexpr uint32_t kDiscReady = 2, kDiscNotReady = 6;
constexpr uint32_t kStopped = 0, kSpinning = 2, kPaused = 0x0A;

std::optional<uint32_t> parse_version(std::string_view text) {
    uint32_t version = 0;
    if (text.empty()) return std::nullopt;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), version);
    if (error != std::errc{} || end != text.data() + text.size() || !version) return std::nullopt;
    return version;
}

bool ee_destination(uint32_t address, uint32_t count) {
    return (address & 0x1FFFFFFF) != 0 && Iop::ee_range(address, count);
}

uint32_t read_error(const Disc& disc, uint32_t sector, uint32_t count) {
    if (!count) return 0;
    if (sector >= disc.sectors()) return kIllegalPosition;
    if (count > disc.sectors() - sector) return kEndOfMedia;
    return 0;
}
}  // namespace

// ---- Disc ----

static bool same_name(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::toupper(static_cast<unsigned char>(a[i])) != std::toupper(static_cast<unsigned char>(b[i]))) return false;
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

bool Disc::open(const std::filesystem::path& path) {
    if (file_.is_open()) file_.close();
    sectors_ = 0;
    root_ = {};
    dirs_.clear();
    file_.open(path, std::ios::binary);
    if (!file_) return false;
    file_.seekg(0, std::ios::end);
    const std::streamoff sectors = std::streamoff(file_.tellg()) / kSectorSize;
    if (sectors < 17 || sectors > std::numeric_limits<uint32_t>::max()) {
        file_.close();
        return false;
    }
    iso9660::Sector pvd;
    if (!iso9660::read_primary(file_, static_cast<uint64_t>(sectors), pvd)) {
        file_.close();
        return false;
    }
    const auto root_extent = iso9660::record_extent(pvd, 156);
    if (!root_extent) {
        file_.close();
        return false;
    }
    DiscFile root = record_of(pvd.data() + 156, *root_extent);
    if (!root.directory || root.size == 0 || uint64_t(root.lsn) + iso9660::sector_count(root.size) > uint64_t(sectors)) {
        file_.close();
        return false;
    }
    root.name.clear();
    root_ = std::move(root);
    sectors_ = static_cast<uint32_t>(sectors);
    return true;
}

void Disc::read(uint32_t lsn, uint32_t count, uint8_t* out) {
    if (!try_read(lsn, count, out))
        rt::fatal("IOP: cannot read %u disc sectors at %u", count, lsn);
}

bool Disc::try_read(uint32_t lsn, uint32_t count, uint8_t* out) {
    if (!file_.is_open() || uint64_t{lsn} + count > sectors_) return false;
    if (!count) return true;
    if (!out) return false;
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(uint64_t{lsn} * kSectorSize));
    file_.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(uint64_t{count} * kSectorSize));
    return static_cast<bool>(file_);
}

std::vector<DiscFile> Disc::list(const DiscFile& directory) {
    if (!directory.directory || !directory.size) return {};
    const auto key = std::make_pair(directory.lsn, directory.size);
    if (const auto it = dirs_.find(key); it != dirs_.end()) return it->second;
    const uint32_t count = iso9660::sector_count(directory.size);
    if (uint64_t(directory.lsn) + count > sectors_) return {};
    std::vector<uint8_t> data(size_t{count} * kSectorSize);
    if (!try_read(directory.lsn, count, data.data())) return {};
    const auto entries = std::span(data).first(directory.size);
    std::vector<DiscFile> out;
    for (size_t off = 0; off < entries.size();) {
        const uint8_t len = data[off];
        if (len == 0) {  // the rest of this sector is padding
            off = (off / kSectorSize + 1) * kSectorSize;
            continue;
        }
        const auto extent = iso9660::record_extent(entries, off);
        if (!extent) return {};
        const uint8_t* r = data.data() + off;
        if (!(r[32] == 1 && (r[33] == 0 || r[33] == 1))) {
            if (extent->size && uint64_t(extent->sector) + iso9660::sector_count(extent->size) > sectors_) return {};
            out.push_back(record_of(r, *extent));
        }
        off += len;
    }
    dirs_[key] = out;
    return out;
}

std::optional<DiscFile> Disc::find(std::string_view path) {
    if (!file_.is_open()) rt::fatal("IOP: disc lookup of \"%.*s\" with no disc image", static_cast<int>(path.size()),
                                    path.data());
    if (const size_t colon = path.find(':'); colon != std::string_view::npos) path.remove_prefix(colon + 1);
    const bool trailing_separator = !path.empty() && (path.back() == '/' || path.back() == '\\');
    DiscFile cur = root_;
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
        if (!cur.directory) return std::nullopt;
        bool found = false;
        for (const DiscFile& f : list(cur)) {
            if (same_name(f.name, part) && (!version || *version == f.version)) {
                cur = f;
                found = true;
                break;
            }
        }
        if (!found) return std::nullopt;
    }
    if (trailing_separator && !cur.directory) return std::nullopt;
    return cur;
}

// ---- Cdvd ----

Cdvd::Cdvd(Iop& iop) : iop_(iop) {}

Disc& Cdvd::disc() {
    if (!opened_) {
        opened_ = true;
        if (iop_.config().disc.empty()) rt::fatal("IOP: the game reads the disc, and no disc image was given");
        if (!disc_.open(iop_.config().disc))
            rt::fatal("IOP: %s is not an ISO 9660 disc image", qilin::utf8_path(iop_.config().disc).c_str());
    }
    return disc_;
}

bool Cdvd::dvd() { return disc().sectors() > 360000; }  // a CD holds at most ~360,000 sectors (700 MiB)

uint64_t Cdvd::read_cycles(uint64_t bytes) {
    if (iop_.config().instant_cd) return 0;
    // DVD 4x (5.54 MB/s), CD 24x (3.6 MB/s), plus a little command latency.
    const uint64_t rate = dvd() ? 5'540'000 : 3'600'000;
    return bytes * kEeHz / rate + kEeHz / 2000;
}

static uint8_t bcd(int v) { return static_cast<uint8_t>((v / 10) << 4 | (v % 10)); }

void Cdvd::scmd(RpcCall& c) {
    switch (c.fn) {
    case 0x01: {  // sceCdReadClock: result, then sceCdCLOCK {stat, second, minute, hour, pad, day, month, year} BCD
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
#if defined(_WIN32)
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        c.ret(0, 1);
        const uint8_t clock[8] = {0, bcd(tm.tm_sec), bcd(tm.tm_min), bcd(tm.tm_hour), 0, bcd(tm.tm_mday),
                                  bcd(tm.tm_mon + 1), bcd(tm.tm_year % 100)};
        if (c.recv.size() < 12) rt::fatal("IOP: sceCdReadClock's receive buffer is %zu bytes", c.recv.size());
        std::memcpy(c.recv.data() + 4, clock, 8);
        return;
    }
    case 0x03:
        c.ret(0, iop_.config().disc.empty() ? 0 : (dvd() ? 0x14 : 0x12));  // sceCdGetDiskType
        return;
    case 0x04: c.ret(0, error_); return;               // sceCdGetError
    case 0x05: c.ret(0, 1); if (c.recv.size() >= 8) c.ret(4, 0); return;  // sceCdTrayReq: done, tray not moved
    case 0x0C: c.ret(0, drive_status_); return;         // sceCdStatus
    case 0x16: c.ret(0, 1); return;                    // sceCdBreak
    case 0x22: c.ret(0, 1); return;                    // sceCdMmode
    case 0x23: c.ret(0, 1); return;                    // sceCdChangeThreadPriority
    default: rt::fatal("IOP: cdvd S-command 0x%x is not implemented", c.fn);
    }
}

void Cdvd::ncmd(RpcCall& c) {
    switch (c.fn) {
    case 0x01: {  // sceCdRead: {lsn, sectors, EE buffer, sceCdRMode(4), EE align buffer, EE progress word}
        if (iop_.config().disc.empty()) { error_ = kNoDisc; return; }
        if (c.send.size() < 0x14) { error_ = kParameterError; return; }
        const uint32_t lsn = c.arg(0), count = c.arg(4), buf = c.arg(8), align = c.arg(0x10);
        const uint32_t progress = c.send.size() >= 0x18 ? c.arg(0x14) : 0;
        if (c.send[0xE] != 0) { error_ = kUnsupportedMedia; return; }
        Disc& image = disc();
        error_ = read_error(image, lsn, count);
        if (error_) return;
        if (count > UINT32_MAX / kSectorSize) { error_ = kIllegalLength; return; }
        const uint32_t bytes = count * kSectorSize;
        if ((bytes && !ee_destination(buf, bytes)) || (align && !ee_destination(align, 8)) ||
            (progress && !ee_destination(progress, 4))) { error_ = kParameterError; return; }
        if (bytes) {
            std::vector<uint8_t> data(bytes);
            if (!image.try_read(lsn, count, data.data())) { error_ = kReadError; return; }
            c.ee_write(buf, data);
        }
        // No head/tail fix-up is needed because the complete buffer is written at delivery.
        const uint8_t zero[8] = {};
        if (align) c.ee_write(align, zero);
        if (progress) c.ee_write32(progress, bytes);
        if (bytes) drive_status_ = kPaused;
        c.delay = read_cycles(bytes);
        return;
    }
    case 0x05:  // sceCdSeek
        error_ = iop_.config().disc.empty() ? kNoDisc : c.send.size() < 4 ? kParameterError : read_error(disc(), c.arg(0), 1);
        if (!error_) drive_status_ = kPaused;
        return;
    case 0x06: case 0x07: case 0x08:  // sceCdStandby, sceCdStop, sceCdPause
        if (iop_.config().disc.empty() && c.fn != 0x07) { error_ = kNoDisc; return; }
        error_ = 0;
        drive_status_ = c.fn == 0x06 ? kSpinning : c.fn == 0x07 ? kStopped : kPaused;
        return;
    case 0x0E: c.ret(0, iop_.config().disc.empty() ? kDiscNotReady : kDiscReady); return;
    case 0x0F: {
        // sceCdReadChain: up to 64 links, ended by LSN -1, then the read mode and the EE progress word.
        // Bit 0 of a destination selects IOP RAM.
        if (iop_.config().disc.empty()) { error_ = kNoDisc; return; }
        const uint8_t pattern = c.send.size() > 0x30E ? c.send[0x30E] : 0;
        if (pattern != 0) { error_ = kUnsupportedMedia; return; }
        const uint32_t progress = c.send.size() >= 0x314 ? c.arg(0x310) : 0;
        if (progress && !ee_destination(progress, 4)) { error_ = kParameterError; return; }
        std::vector<std::pair<uint32_t, std::vector<uint8_t>>> iop_writes;
        Disc& image = disc();
        error_ = 0;
        uint32_t bytes = 0;
        for (uint32_t i = 0; i < 64; ++i) {
            if (c.send.size() < i * 12 + 4) { error_ = kParameterError; break; }
            const uint32_t lsn = c.arg(i * 12);
            if (lsn == 0xFFFFFFFF) break;
            if (c.send.size() < (i + 1) * 12) { error_ = kParameterError; break; }
            const uint32_t count = c.arg(i * 12 + 4), buf = c.arg(i * 12 + 8);
            error_ = read_error(image, lsn, count);
            if (error_) break;
            if (count > (UINT32_MAX - bytes) / kSectorSize) { error_ = kIllegalLength; break; }
            const uint32_t size = count * kSectorSize;
            if (!size) continue;
            if ((buf & 1) ? !Iop::iop_range(buf & ~1u, size) : !ee_destination(buf, size)) {
                error_ = kParameterError;
                break;
            }
            std::vector<uint8_t> data(size);
            if (!image.try_read(lsn, count, data.data())) { error_ = kReadError; break; }
            if (buf & 1) iop_writes.emplace_back(buf & ~1u, std::move(data));
            else c.ee_write(buf, data);
            bytes += size;
        }
        if (progress) c.ee_write32(progress, bytes);
        if (bytes) drive_status_ = kPaused;
        c.delay = read_cycles(bytes);
        if (!iop_writes.empty()) iop_.after(c.delay, [iop = &iop_, writes = std::move(iop_writes)] {
            for (const auto& [address, data] : writes) iop->iop_write_async(address, data);
        });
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
    const auto f = iop_.config().disc.empty() ? std::nullopt : disc().find(name);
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
    drive_status_ = iop_.config().disc.empty() ? kStopped : kPaused;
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
    iop_.add_server({0x8000059A, 0x10, [](RpcCall& c) {  // sceCdDiskReady(0): blocking
                         if (c.fn != 0) rt::fatal("IOP: cdvd disk-ready function 0x%x", c.fn);
                         c.ret(0, c.iop.config().disc.empty() ? kDiscNotReady : kDiscReady);
                     }, "cdvdfsv"});
    // tbg2's libcdvd 3.0 sceCdDiskReady(mode) (0x1167d0, at boot from 0x129b00): function 0 {mode} -> [0] the state
    // (2 SCECdComplete, 6 SCECdNotReady); it falls back to 0x8000059A when this server isn't there.
    iop_.add_server({0x8000059C, 0x10, [](RpcCall& c) {
                         if (c.fn != 0) rt::fatal("IOP: cdvd server 0x8000059C function 0x%x is not known", c.fn);
                         c.ret(0, c.iop.config().disc.empty() ? kDiscNotReady : kDiscReady);
                     }, "cdvdfsv"});
}

}  // namespace tokyobus::iop
