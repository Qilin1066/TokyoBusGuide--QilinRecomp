// The disc image and cdvdfsv's RPC servers (cdvd.hpp, docs/iop.md for the layouts as libcdvd sends them).
#include "cdvd.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <cstring>

#include "iop.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus::iop {

namespace rt = qilin::rt;

// ---- Disc ----

static uint32_t le32(const uint8_t* p) { return rd32(p); }

static bool same_name(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::toupper(static_cast<unsigned char>(a[i])) != std::toupper(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

static DiscFile record_of(const uint8_t* r) {
    DiscFile f;
    f.lsn = le32(r + 2);
    f.size = le32(r + 10);
    std::memcpy(f.iso_date.data(), r + 18, 7);
    f.directory = (r[25] & 2) != 0;
    const uint8_t len = r[32];
    f.name.assign(reinterpret_cast<const char*>(r + 33), len);
    const size_t semi = f.name.find(';');
    if (semi != std::string::npos) f.name.resize(semi);
    if (!f.name.empty() && f.name.back() == '.') f.name.pop_back();  // "NAME." for a file with no extension
    return f;
}

bool Disc::open(const std::filesystem::path& path) {
    file_.close();
    dirs_.clear();
    file_.open(path, std::ios::binary);
    if (!file_) return false;
    file_.seekg(0, std::ios::end);
    const auto bytes = static_cast<uint64_t>(file_.tellg());
    sectors_ = static_cast<uint32_t>(bytes / kSectorSize);
    if (sectors_ < 17) {
        file_.close();
        return false;
    }
    uint8_t pvd[kSectorSize];
    read(16, 1, pvd);
    if (pvd[0] != 1 || std::memcmp(pvd + 1, "CD001", 5) != 0) {
        file_.close();
        return false;
    }
    root_ = record_of(pvd + 156);
    root_.name = "";
    return true;
}

void Disc::read(uint32_t lsn, uint32_t count, uint8_t* out) {
    if (!file_.is_open()) rt::fatal("IOP: disc read with no disc image");
    if (uint64_t{lsn} + count > sectors_)
        rt::fatal("IOP: disc read of %u sectors at %u, past the image's %u sectors", count, lsn, sectors_);
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(uint64_t{lsn} * kSectorSize));
    file_.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(uint64_t{count} * kSectorSize));
    if (!file_) rt::fatal("IOP: the disc image can't be read at sector %u", lsn);
}

std::vector<DiscFile> Disc::list(const DiscFile& directory) {
    if (const auto it = dirs_.find(directory.lsn); it != dirs_.end()) return it->second;
    const uint32_t count = (directory.size + kSectorSize - 1) / kSectorSize;
    std::vector<uint8_t> data(uint64_t{count} * kSectorSize);
    read(directory.lsn, count, data.data());
    std::vector<DiscFile> out;
    for (uint32_t off = 0; off < directory.size;) {
        const uint8_t len = data[off];
        if (len == 0) {  // the rest of this sector is padding
            off = (off / kSectorSize + 1) * kSectorSize;
            continue;
        }
        if (off + len > data.size() || len < 34) break;
        const uint8_t* r = data.data() + off;
        if (!(r[32] == 1 && (r[33] == 0 || r[33] == 1))) out.push_back(record_of(r));  // skip "." and ".."
        off += len;
    }
    dirs_[directory.lsn] = out;
    return out;
}

std::optional<DiscFile> Disc::find(std::string_view path) {
    if (!file_.is_open()) rt::fatal("IOP: disc lookup of \"%.*s\" with no disc image", static_cast<int>(path.size()),
                                    path.data());
    if (const size_t colon = path.find(':'); colon != std::string_view::npos) path.remove_prefix(colon + 1);
    if (const size_t semi = path.find(';'); semi != std::string_view::npos) path = path.substr(0, semi);
    DiscFile cur = root_;
    while (!path.empty()) {
        while (!path.empty() && (path.front() == '\\' || path.front() == '/')) path.remove_prefix(1);
        if (path.empty()) break;
        const size_t sep = path.find_first_of("\\/");
        const std::string_view part = path.substr(0, sep);
        path = sep == std::string_view::npos ? std::string_view{} : path.substr(sep);
        if (!cur.directory) return std::nullopt;
        bool found = false;
        for (const DiscFile& f : list(cur)) {
            if (same_name(f.name, part)) {
                cur = f;
                found = true;
                break;
            }
        }
        if (!found) return std::nullopt;
    }
    return cur;
}

// ---- Cdvd ----

Cdvd::Cdvd(Iop& iop) : iop_(iop) {}

Disc& Cdvd::disc() {
    if (!opened_) {
        opened_ = true;
        if (iop_.config().disc.empty()) rt::fatal("IOP: the game reads the disc, and no disc image was given");
        if (!disc_.open(iop_.config().disc))
            rt::fatal("IOP: %s is not an ISO 9660 disc image", iop_.config().disc.string().c_str());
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
    case 0x03: c.ret(0, dvd() ? 0x14 : 0x12); return;  // sceCdGetDiskType: SCECdPS2DVD / SCECdPS2CD
    case 0x04: c.ret(0, error_); return;               // sceCdGetError
    case 0x05: c.ret(0, 1); if (c.recv.size() >= 8) c.ret(4, 0); return;  // sceCdTrayReq: done, tray not moved
    case 0x0C: c.ret(0, 0x0A); return;                 // sceCdStatus: paused (spinning, idle)
    case 0x16: c.ret(0, 1); return;                    // sceCdBreak
    case 0x22: c.ret(0, 1); return;                    // sceCdMmode
    case 0x23: c.ret(0, 1); return;                    // sceCdChangeThreadPriority
    default: rt::fatal("IOP: cdvd S-command 0x%x is not implemented", c.fn);
    }
}

void Cdvd::ncmd(RpcCall& c) {
    switch (c.fn) {
    case 0x01: {  // sceCdRead: {lsn, sectors, EE buffer, sceCdRMode(4), EE align buffer, EE progress word}
        const uint32_t lsn = c.arg(0), count = c.arg(4), buf = c.arg(8), align = c.arg(0x10);
        const uint8_t pattern = c.send.size() > 0xE ? c.send[0xE] : 0;
        if (pattern != 0) rt::fatal("IOP: sceCdRead with data pattern %u (raw sectors): not implemented", pattern);
        std::vector<uint8_t> data(uint64_t{count} * kSectorSize);
        disc().read(lsn, count, data.data());
        c.ee_write(buf, data);
        // The head/tail fix-up (unaligned buffers): nothing to copy, the whole buffer was written exactly.
        const uint8_t zero[8] = {};
        if (align) c.ee_write(align, zero);
        c.delay = read_cycles(data.size());
        error_ = 0;
        return;
    }
    case 0x05: case 0x06: case 0x07: case 0x08:  // sceCdSeek, sceCdStandby, sceCdStop, sceCdPause
        error_ = 0;
        return;
    case 0x0E: c.ret(0, 2); return;  // sceCdDiskReady (non-blocking): SCECdComplete
    case 0x0F: {
        // sceCdReadChain (tbg1 0x148308, called by the game at 0x1985e0): {lsn, sectors, buffer} x up to 64, ended
        // by lsn -1, then sceCdRMode @0x30C and an EE status word @0x310 (zeroed by the EE, not read back by it). A
        // buffer with bit 0 set is IOP memory (the rest EE memory). Answered after the whole chain's read time.
        const uint8_t pattern = c.send.size() > 0x30E ? c.send[0x30E] : 0;
        if (pattern != 0) rt::fatal("IOP: sceCdReadChain with data pattern %u (raw sectors): not implemented", pattern);
        uint64_t bytes = 0;
        for (uint32_t i = 0; i < 64; ++i) {
            const uint32_t lsn = c.arg(i * 12);
            if (lsn == 0xFFFFFFFF) break;
            const uint32_t count = c.arg(i * 12 + 4), buf = c.arg(i * 12 + 8);
            std::vector<uint8_t> data(uint64_t{count} * kSectorSize);
            disc().read(lsn, count, data.data());
            if (buf & 1) std::memcpy(iop_.iop_ptr(buf & ~1u, static_cast<uint32_t>(data.size())), data.data(), data.size());
            else c.ee_write(buf, data);
            bytes += data.size();
        }
        c.delay = read_cycles(bytes);
        error_ = 0;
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
    const std::string name = c.str(file_size, 256);
    const uint32_t dest = c.arg(file_size + 0x100);
    const auto f = disc().find(name);
    if (!f || f->directory) {
        rt::log("IOP: sceCdSearchFile(\"%s\"): not on the disc", name.c_str());
        c.ret(0, 0);
        return;
    }
    std::vector<uint8_t> out(file_size);
    wr32(out.data(), f->lsn);
    wr32(out.data() + 4, f->size);
    std::string n = f->name + ";1";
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
                         c.ret(0, 2);
                     }, "cdvdfsv"});
    // tbg2's libcdvd 3.0 sceCdDiskReady(mode) (0x1167d0, at boot from 0x129b00): function 0 {mode} -> [0] the state
    // (2 SCECdComplete, 6 SCECdNotReady); it falls back to 0x8000059A when this server isn't there.
    iop_.add_server({0x8000059C, 0x10, [](RpcCall& c) {
                         if (c.fn != 0) rt::fatal("IOP: cdvd server 0x8000059C function 0x%x is not known", c.fn);
                         c.ret(0, 2);
                     }, "cdvdfsv"});
}

}  // namespace tokyobus::iop
