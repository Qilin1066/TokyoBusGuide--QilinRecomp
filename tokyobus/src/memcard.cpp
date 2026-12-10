// The memory cards (memcard.hpp; docs/iop.md for libmc's request layouts as read from tbg1).
#include "memcard.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <system_error>

#include "iop.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus::iop {

namespace rt = qilin::rt;
namespace fs = std::filesystem;

// sceMcOpen's flags.
inline constexpr uint32_t kMcRead = 1, kMcWrite = 2, kMcMkdir = 0x40, kMcCreate = 0x200;
// sceMcTblGetDir.AttrFile for a directory and a file, as the console writes them.
inline constexpr uint16_t kAttrDir = 0x8427, kAttrFile = 0x8497;

static fs::path from_utf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
static std::string utf8_of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

MemoryCards::MemoryCards(Iop& iop) : iop_(iop) {}

bool MemoryCards::changing() {
    if (changed_) return true;
    if (before_change_ && !before_change_()) return false;
    return changed_ = true;
}

void MemoryCards::reset() {
    handles_.clear();
    next_fd_ = 1;
    cwd_ = {"/", "/"};
    reported_ = {};
    dir_rest_.clear();
}

fs::path MemoryCards::card_folder(unsigned port) const {
    return iop_.config().memory_cards / (port == 0 ? "card0" : "card1");
}

static uint32_t clusters_of(const fs::path& dir) {
    std::error_code ec;
    uint32_t used = 0, entries = 2;  // "." and ".."
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        ++entries;
        if (e.is_directory(ec)) used += clusters_of(e.path());
        else used += static_cast<uint32_t>((e.file_size(ec) + 1023) / 1024);
    }
    return used + (entries + 1) / 2;
}

uint32_t MemoryCards::free_clusters(unsigned port) const {
    std::error_code ec;
    const fs::path root = card_folder(port);
    if (!fs::exists(root, ec)) return kTotalClusters;
    const uint32_t used = clusters_of(root) - 1;  // the root's own cluster is part of the format
    return used >= kTotalClusters ? 0 : kTotalClusters - used;
}

bool MemoryCards::resolve(unsigned port, const std::string& name, std::string& out) const {
    std::vector<std::string> parts;
    const std::string full = !name.empty() && name[0] == '/' ? name : cwd_[port] + "/" + name;
    size_t i = 0;
    while (i <= full.size()) {
        const size_t j = std::min(full.find('/', i), full.size());
        const std::string part = full.substr(i, j - i);
        if (part == "..") {
            if (parts.empty()) return false;
            parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        i = j + 1;
    }
    out.clear();
    for (const auto& p : parts) out += "/" + p;
    if (out.empty()) out = "/";
    return true;
}

fs::path MemoryCards::host_of(unsigned port, const std::string& card_path) const {
    fs::path p = card_folder(port);
    for (size_t i = 1; i < card_path.size();) {
        const size_t j = std::min(card_path.find('/', i), card_path.size());
        p /= from_utf8(card_path.substr(i, j - i));
        i = j + 1;
    }
    return p;
}

int32_t MemoryCards::open(unsigned port, const std::string& name, uint32_t flags) {
    if (!inserted(port)) return kMcNoCard;
    std::string path;
    if (!resolve(port, name, path) || path == "/") return kMcNoEntry;
    const fs::path host = host_of(port, path);
    std::error_code ec;
    fs::create_directories(card_folder(port), ec);
    if (!fs::is_directory(host.parent_path(), ec)) return kMcNoEntry;
    if (flags & kMcMkdir) {
        if (fs::exists(host, ec)) return kMcNoEntry;
        if (free_clusters(port) < 1) return kMcFull;
        if (!changing()) return kMcDenied;
        return fs::create_directory(host, ec) ? kMcOk : kMcDenied;
    }
    if (fs::is_directory(host, ec)) return kMcDenied;
    if (!fs::exists(host, ec)) {
        if (!(flags & kMcCreate)) return kMcNoEntry;
        if (free_clusters(port) < 1) return kMcFull;
        if (!changing()) return kMcDenied;
        std::ofstream create(host, std::ios::binary);
        if (!create) return kMcDenied;
    }
    if (handles_.size() >= 16) return kMcUpLimitHandle;
    handles_[next_fd_] = Handle{port, host, flags, 0};
    return next_fd_++;
}

std::vector<uint8_t> MemoryCards::table_entry(const Entry& e) const {
    std::vector<uint8_t> t(64);
    // file_clock to system_clock, portably (the standard leaves file_clock's conversions to the library).
    const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        e.time - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    const std::time_t tt = std::chrono::system_clock::to_time_t(sys);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    // sceMcStDateTime: {reserved, second, minute, hour, day, month, year (16 bits)}, created then modified.
    const uint8_t when[8] = {0, static_cast<uint8_t>(tm.tm_sec), static_cast<uint8_t>(tm.tm_min),
                             static_cast<uint8_t>(tm.tm_hour), static_cast<uint8_t>(tm.tm_mday),
                             static_cast<uint8_t>(tm.tm_mon + 1), 0, 0};
    std::memcpy(t.data(), when, 8);
    wr16(t.data() + 6, static_cast<uint16_t>(tm.tm_year + 1900));
    std::memcpy(t.data() + 8, t.data(), 8);
    wr32(t.data() + 0x10, e.size);
    wr16(t.data() + 0x14, e.directory ? kAttrDir : kAttrFile);
    std::memcpy(t.data() + 0x20, e.name.data(), std::min<size_t>(e.name.size(), 31));
    return t;
}

static bool matches(const char* pattern, const char* name) {
    for (; *pattern; ++pattern, ++name) {
        if (*pattern == '*') {
            for (const char* n = name;; ++n) {
                if (matches(pattern + 1, n)) return true;
                if (!*n) return false;
            }
        }
        if (!*name || (*pattern != '?' && *pattern != *name)) return false;
    }
    return !*name;
}

int32_t MemoryCards::get_dir(RpcCall& c) {
    const unsigned port = c.arg(0);
    const uint32_t mode = c.arg(8), maxent = c.arg(0xC), table = c.arg(0x10);
    if (!inserted(port)) return kMcNoCard;
    if (mode == 0) {
        dir_rest_.clear();
        const std::string name = c.str(0x14, 1024);
        const size_t slash = name.rfind('/');
        const std::string dir_name = slash == std::string::npos ? "" : name.substr(0, slash + 1);
        const std::string pattern = slash == std::string::npos ? name : name.substr(slash + 1);
        std::string dir;
        if (!resolve(port, dir_name.empty() ? "." : dir_name, dir)) return kMcNoEntry;
        std::error_code ec;
        const fs::path host = host_of(port, dir);
        fs::create_directories(card_folder(port), ec);
        if (!fs::is_directory(host, ec)) return kMcNoEntry;
        std::vector<Entry> all;
        const auto dir_time = fs::last_write_time(host, ec);
        if (dir != "/") {
            uint32_t n = 2;
            for ([[maybe_unused]] const auto& e : fs::directory_iterator(host, ec)) ++n;
            all.push_back({".", true, n, dir_time});
            all.push_back({"..", true, 0, dir_time});
        }
        std::vector<Entry> sorted;
        for (const auto& e : fs::directory_iterator(host, ec)) {
            Entry en{utf8_of(e.path().filename()), e.is_directory(ec), 0, e.last_write_time(ec)};
            if (en.directory) {
                uint32_t n = 2;
                for ([[maybe_unused]] const auto& sub : fs::directory_iterator(e.path(), ec)) ++n;
                en.size = n;
            } else {
                en.size = static_cast<uint32_t>(e.file_size(ec));
            }
            sorted.push_back(std::move(en));
        }
        std::ranges::sort(sorted, {}, &Entry::name);
        all.insert(all.end(), sorted.begin(), sorted.end());
        for (const Entry& e : all)
            if (matches(pattern.c_str(), e.name.c_str())) dir_rest_.push_back(e);
    }
    const uint32_t n = std::min<uint32_t>(maxent, static_cast<uint32_t>(dir_rest_.size()));
    for (uint32_t i = 0; i < n; ++i) c.ee_write(table + i * 64, table_entry(dir_rest_[i]));
    dir_rest_.erase(dir_rest_.begin(), dir_rest_.begin() + n);
    return static_cast<int32_t>(n);
}

void MemoryCards::mcserv(RpcCall& c) {
    auto result = [&](int32_t r) { c.ret(0, static_cast<uint32_t>(r)); };
    auto handle = [&](uint32_t fd) -> Handle* {
        const auto it = handles_.find(static_cast<int32_t>(fd));
        return it == handles_.end() ? nullptr : &it->second;
    };
    std::error_code ec;
    switch (c.fn) {
    case 0xFE: {  // init: result, mcserv's version, mcman's version (libmc refuses ones too old)
        const bool tbg1 = iop_.config().game == Game::kTbg1;
        result(0);
        c.ret(4, tbg1 ? 0x20B : 0x210);
        c.ret(8, tbg1 ? 0x212 : 0x230);
        return;
    }
    case 0x01: {  // sceMcGetInfo: desc {-, port, slot, format?, free?, type?, -, EE result record}
        const unsigned port = c.arg(4);
        const uint32_t record = c.arg(0x1C);
        uint8_t type_free[8] = {};
        uint8_t format[4] = {};
        int32_t r = kMcNoCard;
        if (inserted(port)) {
            wr32(type_free, 2);  // a PS2 card
            wr32(type_free + 4, free_clusters(port));
            wr32(format, 1);
            r = reported_[port] ? kMcOk : kMcChangedCard;
            reported_[port] = true;
        }
        c.ee_write(record, type_free);       // the record's first words: type, free
        c.ee_write(record + 0x90, format);   // and its format word
        result(r);
        return;
    }
    case 0x02:  // sceMcOpen (and sceMcMkdir, flag 0x40): name param {port, slot, flags, -, -, name[1024]}
        result(open(c.arg(0), c.str(0x14, 1024), c.arg(8)));
        return;
    case 0x03:  // sceMcClose: desc {fd}
        result(handles_.erase(static_cast<int32_t>(c.arg(0))) ? kMcOk : kMcNoEntry);
        return;
    case 0x04: {  // sceMcSeek: desc {fd, -, -, -, offset, origin}
        Handle* h = handle(c.arg(0));
        if (!h) { result(kMcNoEntry); return; }
        const int64_t size = static_cast<int64_t>(fs::file_size(h->host, ec));
        const int64_t off = static_cast<int32_t>(c.arg(0x10));
        int64_t pos = c.arg(0x14) == 0 ? off : c.arg(0x14) == 1 ? int64_t{h->pos} + off : size + off;
        pos = std::clamp<int64_t>(pos, 0, 0x7FFFFFFF);
        h->pos = static_cast<uint32_t>(pos);
        result(static_cast<int32_t>(h->pos));
        return;
    }
    case 0x05: {  // sceMcRead: desc {fd, -, -, size, -, -, EE buffer, EE fix-up record}
        Handle* h = handle(c.arg(0));
        if (!h || !(h->flags & kMcRead)) { result(h ? kMcDenied : kMcNoEntry); return; }
        std::ifstream in(h->host, std::ios::binary);
        in.seekg(h->pos);
        std::vector<uint8_t> data(c.arg(0xC));
        in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
        data.resize(static_cast<size_t>(std::max<std::streamsize>(in.gcount(), 0)));
        if (!data.empty()) c.ee_write(c.arg(0x18), data);
        const uint8_t zero[8] = {};  // the fix-up record: nothing to copy, the buffer was written exactly
        c.ee_write(c.arg(0x1C), zero);
        h->pos += static_cast<uint32_t>(data.size());
        result(static_cast<int32_t>(data.size()));
        return;
    }
    case 0x06: {  // sceMcWrite: desc {fd, -, -, size of the rest, -, head bytes, EE rest, -, head[16]}
        Handle* h = handle(c.arg(0));
        if (!h || !(h->flags & kMcWrite)) { result(h ? kMcDenied : kMcNoEntry); return; }
        const uint32_t head = std::min<uint32_t>(c.arg(0x14), 16), rest = c.arg(0xC);
        std::vector<uint8_t> data(c.send.begin() + 0x20, c.send.begin() + 0x20 + head);
        if (rest) {
            const uint8_t* p = iop_.ee_ptr(c.arg(0x18), rest);
            data.insert(data.end(), p, p + rest);
        }
        const uint64_t old = fs::file_size(h->host, ec);
        const uint64_t grow = h->pos + data.size() > old ? h->pos + data.size() - old : 0;
        if ((grow + 1023) / 1024 > free_clusters(h->port)) { result(kMcFull); return; }
        if (!changing()) { result(kMcDenied); return; }
        std::fstream out(h->host, std::ios::binary | std::ios::in | std::ios::out);
        out.seekp(h->pos);
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (!out) { result(kMcDenied); return; }
        h->pos += static_cast<uint32_t>(data.size());
        result(static_cast<int32_t>(data.size()));
        return;
    }
    case 0x0A: result(handle(c.arg(0)) ? kMcOk : kMcNoEntry); return;  // sceMcFlush
    case 0x0C: {  // sceMcChdir: name param {port, slot, -, -, EE buffer for the old directory, name}
        const unsigned port = c.arg(0);
        if (!inserted(port)) { result(kMcNoCard); return; }
        const std::string old = cwd_[port];
        std::vector<uint8_t> old_bytes(old.begin(), old.end());
        old_bytes.push_back(0);
        if (const uint32_t buf = c.arg(0x10)) c.ee_write(buf, old_bytes);
        std::string path;
        if (!resolve(port, c.str(0x14, 1024), path) || !fs::is_directory(host_of(port, path), ec)) {
            result(kMcNoEntry);
            return;
        }
        cwd_[port] = path;
        result(kMcOk);
        return;
    }
    case 0x0D: result(get_dir(c)); return;  // sceMcGetDir: {port, slot, mode, maxent, EE table, name}
    case 0x0E: {  // sceMcSetFileInfo: {port, slot, valid flags, -, EE sceMcTblGetDir, name}
        const unsigned port = c.arg(0);
        std::string path;
        if (!inserted(port)) { result(kMcNoCard); return; }
        if (!resolve(port, c.str(0x14, 1024), path) || !fs::exists(host_of(port, path), ec)) {
            result(kMcNoEntry);
            return;
        }
        if (c.arg(8) & 0x10) {  // rename to the entry's name
            const uint8_t* t = iop_.ee_ptr(c.arg(0x10), 64);
            std::string name;
            for (unsigned k = 0; k < 32 && t[0x20 + k]; ++k) name.push_back(static_cast<char>(t[0x20 + k]));
            const fs::path to = host_of(port, path).parent_path() / from_utf8(name);
            if (fs::exists(to, ec)) { result(kMcNoEntry); return; }
            if (!changing()) { result(kMcDenied); return; }
            fs::rename(host_of(port, path), to, ec);
            if (ec) { result(kMcDenied); return; }
        }
        result(kMcOk);  // times and attributes: the host file's own
        return;
    }
    case 0x0F: {  // sceMcDelete: name param
        const unsigned port = c.arg(0);
        std::string path;
        if (!inserted(port)) { result(kMcNoCard); return; }
        if (!resolve(port, c.str(0x14, 1024), path) || path == "/") { result(kMcNoEntry); return; }
        const fs::path host = host_of(port, path);
        if (!fs::exists(host, ec)) { result(kMcNoEntry); return; }
        if (fs::is_directory(host, ec) && !fs::is_empty(host, ec)) { result(kMcNotEmpty); return; }
        for (const auto& [fd, h] : handles_)
            if (h.host == host) { result(kMcDenied); return; }
        if (!changing()) { result(kMcDenied); return; }
        result(fs::remove(host, ec) ? kMcOk : kMcDenied);
        return;
    }
    case 0x10: case 0x11: {  // sceMcFormat, sceMcUnformat: desc {-, port, slot}: the card is emptied
        const unsigned port = c.arg(4);
        if (!inserted(port)) { result(kMcNoCard); return; }
        if (!changing()) { result(kMcDenied); return; }
        rt::log("IOP: memory card %u %s", port + 1, c.fn == 0x10 ? "formatted" : "unformatted (emptied)");
        fs::remove_all(card_folder(port), ec);
        fs::create_directories(card_folder(port), ec);
        cwd_[port] = "/";
        result(kMcOk);
        return;
    }
    case 0x12: {  // sceMcGetEntSpace: the free entries in the directory's clusters (two entries a cluster)
        const unsigned port = c.arg(0);
        std::string path;
        if (!inserted(port)) { result(kMcNoCard); return; }
        if (!resolve(port, c.str(0x14, 1024), path) || !fs::is_directory(host_of(port, path), ec)) {
            result(kMcNoEntry);
            return;
        }
        uint32_t n = 2;
        for ([[maybe_unused]] const auto& e : fs::directory_iterator(host_of(port, path), ec)) ++n;
        result(static_cast<int32_t>((n + 1) / 2 * 2 - n));
        return;
    }
    case 0x14: result(0); return;  // sceMcChangeThreadPriority
    case 0x15: result(1); return;  // one slot per port (no multitap): a blocking call with the port at +4
    default: rt::fatal("IOP: mcserv function 0x%x is not implemented", c.fn);
    }
}

void MemoryCards::install_mcserv() {
    reset();
    iop_.add_server({0x80000400, 0x420, [this](RpcCall& c) { mcserv(c); }, "mcserv"});
}

void MemoryCards::install_mcxserv() {
    iop_.add_server({0x80000420, 0x40, [](RpcCall& c) {
                         if (c.fn == 0xFE) {  // init: result, mcxserv's and mcxman's versions
                             c.ret(0, 0);
                             c.ret(4, 0x201);
                             c.ret(8, 0x201);
                             return;
                         }
                         // No PocketStation is connected: every request fails as for an empty slot.
                         c.ret(0, static_cast<uint32_t>(kMcNoCard));
                     }, "mcxserv"});
}

}  // namespace tokyobus::iop
