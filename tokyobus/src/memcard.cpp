// The memory cards (memcard.hpp; docs/iop.md for libmc's request layouts as read from tbg1).
#include "memcard.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <optional>
#include <string_view>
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
inline constexpr unsigned kHandleLimit = 3;  // PS2 mcman file descriptor table

static fs::path from_utf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
static std::string utf8_of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// The host's file system refused a change the card allows: the game only hears "denied" (it says its save failed), so
// the log says which file and why (a read-only data folder, a full disk, another program holding the file).
static void host_refused(const char* what, const fs::path& path, const std::error_code& ec = {}) {
    rt::log("IOP: memory card: can't %s %s on this computer%s%s: the game is told the card refused it", what,
            utf8_of(path).c_str(), ec ? ": " : "", ec ? ec.message().c_str() : "");
}

MemoryCards::MemoryCards(Iop& iop) : iop_(iop) {}

bool MemoryCards::changing() {
    if (changed_) return true;
    if (before_change_ && !before_change_()) return false;
    return changed_ = true;
}

void MemoryCards::reset() {
    handles_.clear();
    cwd_ = {"/", "/"};
    reported_ = {};
    dir_rest_.clear();
    dir_search_ = false;
}

fs::path MemoryCards::card_folder(unsigned port) const {
    return iop_.config().memory_cards / (port == 0 ? "card0" : "card1");
}

static uint64_t file_clusters(uint64_t size) {
    return size / 1024u + (size % 1024u != 0);
}

static uint32_t clusters_of(const fs::path& dir) {
    std::error_code ec;
    uint64_t used = 0, entries = 2;  // "." and ".."
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) break;
        if (fs::is_directory(status)) {
            ++entries;
            used += clusters_of(it->path());
        } else if (fs::is_regular_file(status)) {
            const auto size = it->file_size(ec);
            if (ec) break;
            ++entries;
            used += file_clusters(size);
        }
        if (used + (entries + 1) / 2 > MemoryCards::kTotalClusters) return MemoryCards::kTotalClusters + 1;
    }
    return ec ? MemoryCards::kTotalClusters + 1 : static_cast<uint32_t>(used + (entries + 1) / 2);
}

// A directory can add one entry without growing when its last cluster has a free slot.
static std::optional<unsigned> spare_directory_entries(const fs::path& directory) {
    unsigned odd = 0;  // "." and ".." already occupy two slots.
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) break;
        if (fs::is_regular_file(status) || fs::is_directory(status)) odd ^= 1;
    }
    if (ec) return std::nullopt;
    return odd;
}

struct FormatStage {
    fs::path path;
    ~FormatStage() {
        std::error_code ignored;
        if (!path.empty()) fs::remove_all(path, ignored);
    }
};

static bool format_card(const fs::path& root) {
    std::error_code ec;
    const auto parent = root.has_parent_path() ? root.parent_path() : fs::path(".");
    fs::create_directories(parent, ec);
    if (ec) return false;
    FormatStage stage;
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 32; ++attempt) {
        const auto candidate = parent / (".qilin-mc-format-" + std::to_string(tick) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate, ec)) {
            stage.path = candidate;
            break;
        }
        if (ec && ec != std::errc::file_exists) return false;
    }
    if (stage.path.empty()) return false;
    const auto empty = stage.path / "empty";
    if (!fs::create_directory(empty, ec)) return false;
    const auto previous = stage.path / "previous";
    const bool had_card = fs::exists(root, ec);
    if (ec) return false;
    if (had_card) {
        fs::rename(root, previous, ec);
        if (ec) return false;
    }
    fs::rename(empty, root, ec);
    if (!ec) return true;
    if (had_card) {
        fs::rename(previous, root, ec);
        if (ec) {
            rt::log("IOP: memory card format rollback failed, original kept at %s", utf8_of(previous).c_str());
            stage.path.clear();  // leave the last complete copy available
        }
    }
    return false;
}

uint32_t MemoryCards::free_clusters(unsigned port) const {
    std::error_code ec;
    const fs::path root = card_folder(port);
    const auto status = fs::symlink_status(root, ec);
    if (status.type() == fs::file_type::not_found) return kTotalClusters;
    if (ec || !fs::is_directory(status)) return 0;
    const uint32_t used = clusters_of(root) - 1;  // the root's own cluster is part of the format
    return used >= kTotalClusters ? 0 : kTotalClusters - used;
}

static bool card_name(std::string_view name) {
    return !name.empty() && name != "." && name != ".." && name.size() <= 32 &&
           name.find_first_of("/\\:") == std::string_view::npos;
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
            if (!card_name(part)) return false;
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
    const auto card_file = [](const fs::path& path, bool leaf) {
        std::error_code ec;
        const auto status = fs::symlink_status(path, ec);
        if (status.type() == fs::file_type::not_found) return true;
        return !ec && (fs::is_directory(status) || (leaf && fs::is_regular_file(status)));
    };
    fs::path p = card_folder(port);
    if (!card_file(p, false)) return {};
    for (size_t i = 1; i < card_path.size();) {
        const size_t j = std::min(card_path.find('/', i), card_path.size());
        p /= from_utf8(card_path.substr(i, j - i));
        if (!card_file(p, j == card_path.size())) return {};
        i = j + 1;
    }
    return p;
}

int32_t MemoryCards::open(unsigned port, unsigned slot, const std::string& name, uint32_t flags) {
    if (!inserted(port, slot)) return kMcNoCard;
    std::string path;
    if (name.empty() || !resolve(port, name, path)) return kMcNoEntry;
    const fs::path host = host_of(port, path);
    if (host.empty()) return kMcNoEntry;
    std::error_code ec;
    fs::create_directories(card_folder(port), ec);
    if (ec || !fs::is_directory(host.parent_path(), ec)) return kMcNoEntry;
    if (flags & kMcMkdir) {
        if (fs::exists(host, ec)) return kMcNoEntry;
        const auto spare = spare_directory_entries(host.parent_path());
        if (!spare) return kMcDenied;
        if (free_clusters(port) < 2u - *spare) return kMcFull;
        if (!changing()) return kMcDenied;
        if (fs::create_directory(host, ec)) return kMcOk;
        host_refused("make the folder", host, ec);
        return kMcDenied;
    }
    if (handles_.size() >= kHandleLimit) return kMcUpLimitHandle;
    const bool directory = fs::is_directory(host, ec);
    const bool exists = directory || fs::exists(host, ec);
    if (directory) {
        flags &= ~(kMcRead | kMcWrite);  // mcman opens directories, but their handles reject file I/O
    } else {
        const bool create = (flags & kMcCreate) != 0;
        if (create) flags |= kMcWrite;
        if (flags & kMcWrite) {
            for (const auto& [fd, handle] : handles_) {
                if (!(handle.flags & kMcWrite) || handle.port != port) continue;
                if (handle.host == host || (exists && fs::equivalent(handle.host, host, ec))) return kMcDenied;
            }
        }
        if (!exists && !create) return kMcNoEntry;
        if (create) {
            if (!exists) {
                const auto spare = spare_directory_entries(host.parent_path());
                if (!spare) return kMcDenied;
                if (!*spare && free_clusters(port) == 0) return kMcFull;
            }
            if (!changing()) return kMcDenied;
            std::ofstream stream(host, std::ios::binary | std::ios::trunc);
            if (!stream) {
                host_refused("create", host);
                return kMcDenied;
            }
        }
    }
    int32_t fd = 0;
    while (handles_.contains(fd)) ++fd;
    handles_.emplace(fd, Handle{port, host, flags, 0, directory});
    return fd;
}

std::vector<uint8_t> MemoryCards::table_entry(const Entry& e) const {
    std::vector<uint8_t> t(64);
    // file_clock to system_clock, portably (the standard leaves file_clock's conversions to the library).
    const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        e.time - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    const std::time_t tt = std::chrono::system_clock::to_time_t(sys);
    // As the console's clock reads (Config::time_zone, as sceCdReadClock): the card's dates are the console's.
    std::tm tm{};
    if (!console_time(tt, iop_.config().time_zone, tm)) tm = {};
    // sceMcStDateTime: {reserved, second, minute, hour, day, month, year (16 bits)}, created then modified.
    const uint8_t when[8] = {0, static_cast<uint8_t>(tm.tm_sec), static_cast<uint8_t>(tm.tm_min),
                             static_cast<uint8_t>(tm.tm_hour), static_cast<uint8_t>(tm.tm_mday),
                             static_cast<uint8_t>(tm.tm_mon + 1), 0, 0};
    std::memcpy(t.data(), when, 8);
    wr16(t.data() + 6, static_cast<uint16_t>(tm.tm_year + 1900));
    std::memcpy(t.data() + 8, t.data(), 8);
    wr32(t.data() + 0x10, e.size);
    wr16(t.data() + 0x14, e.directory ? kAttrDir : kAttrFile);
    std::memcpy(t.data() + 0x20, e.name.data(), std::min<size_t>(e.name.size(), 32));
    return t;
}

static bool matches(std::string_view pattern, std::string_view name) {
    size_t p = 0, n = 0, star = std::string_view::npos, retry = 0;
    while (n < name.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            retry = n;
        } else if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == name[n])) {
            ++p;
            ++n;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            n = ++retry;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

int32_t MemoryCards::get_dir(RpcCall& c) {
    const unsigned port = c.arg(0);
    const uint32_t mode = c.arg(8) & 0xFFFFu, maxent = c.arg(0xC), table = c.arg(0x10);
    if (!inserted(port, c.arg(4))) return kMcNoCard;
    if (mode == 0) {
        dir_rest_.clear();
        dir_search_ = false;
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
            all.push_back({".", true, 0, dir_time});
            all.push_back({"..", true, 0, dir_time});
        }
        std::vector<Entry> sorted;
        for (const auto& e : fs::directory_iterator(host, ec)) {
            const auto status = e.symlink_status(ec);
            if (ec || !(fs::is_directory(status) || fs::is_regular_file(status))) continue;
            Entry en{utf8_of(e.path().filename()), fs::is_directory(status), 0, e.last_write_time(ec)};
            if (ec || !card_name(en.name)) continue;
            if (!en.directory) en.size = static_cast<uint32_t>(e.file_size(ec));
            if (ec) continue;
            sorted.push_back(std::move(en));
        }
        std::ranges::sort(sorted, {}, &Entry::name);
        all.insert(all.end(), sorted.begin(), sorted.end());
        for (const Entry& e : all)
            if (matches(pattern, e.name)) dir_rest_.push_back(e);
        dir_search_ = true;
    }
    if (!dir_search_) return kMcNoEntry;
    const uint32_t n = std::min<uint32_t>(maxent, static_cast<uint32_t>(dir_rest_.size()));
    if (n && (!table || n > UINT32_MAX / 64 || !Iop::ee_range(table, n * 64))) return kMcDenied;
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
    const auto backing = [&](const Handle& h) {
        const auto relative = h.host.lexically_relative(card_folder(h.port)).generic_u8string();
        if (relative.empty() || relative == u8".." || relative.starts_with(u8"../")) return fs::path{};
        const std::string path = relative == u8"." ? "/" : "/" + std::string(relative.begin(), relative.end());
        return host_of(h.port, path);
    };
    const auto fail_io = [&](int32_t error) {
        handles_.erase(static_cast<int32_t>(c.arg(0)));
        result(error);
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
        if (record && !Iop::ee_range(record, 0x94)) { result(kMcDenied); return; }
        uint8_t type_free[8] = {};
        uint8_t format[4] = {};
        int32_t r = kMcNoCard;
        if (inserted(port, c.arg(8))) {
            wr32(type_free, 2);  // a PS2 card
            wr32(type_free + 4, free_clusters(port));
            wr32(format, 1);
            r = reported_[port] ? kMcOk : kMcChangedCard;
            reported_[port] = true;
        }
        if (record) {
            c.ee_write(record, type_free);       // the record's first words: type, free
            c.ee_write(record + 0x90, format);    // and its format word
        }
        result(r);
        return;
    }
    case 0x02:  // sceMcOpen (and sceMcMkdir, flag 0x40): name param {port, slot, flags, -, -, name[1024]}
        result(open(c.arg(0), c.arg(4), c.str(0x14, 1024), c.arg(8)));
        return;
    case 0x03:  // sceMcClose: desc {fd}
        result(handles_.erase(static_cast<int32_t>(c.arg(0))) ? kMcOk : kMcDenied);
        return;
    case 0x04: {  // sceMcSeek: desc {fd, -, -, -, offset, origin}
        Handle* h = handle(c.arg(0));
        if (!h) { result(kMcDenied); return; }
        const int64_t off = static_cast<int32_t>(c.arg(0x10));
        int64_t pos = off;
        switch (c.arg(0x14)) {
        case 0: break;
        case 2: {
            const auto host = backing(*h);
            if (host.empty()) { result(kMcNoEntry); return; }
            if (h->directory) {
                pos += 2;  // "." and ".." are directory entries as well.
                fs::directory_iterator it(host, ec), end;
                for (; !ec && it != end; it.increment(ec)) ++pos;
            } else {
                const auto size = fs::file_size(host, ec);
                if (!ec) pos = size > UINT32_MAX ? 0 : pos + static_cast<int64_t>(size);
            }
            if (ec) { result(kMcNoEntry); return; }
            break;
        }
        default: pos += h->pos; break;  // mcman falls back to SEEK_CUR
        }
        if (pos < 0 || pos > 0x7FFFFFFF) pos = 0;
        h->pos = static_cast<uint32_t>(pos);
        result(static_cast<int32_t>(h->pos));
        return;
    }
    case 0x05: {  // sceMcRead: desc {fd, -, -, size, -, -, EE buffer, EE fix-up record}
        Handle* h = handle(c.arg(0));
        if (!h || !(h->flags & kMcRead)) { result(kMcDenied); return; }
        const auto host = backing(*h);
        if (host.empty()) { fail_io(kMcNoEntry); return; }
        const uint64_t size = fs::file_size(host, ec);
        if (ec) { fail_io(kMcNoEntry); return; }
        const uint64_t available = size > h->pos ? size - h->pos : 0;
        const uint32_t wanted = static_cast<uint32_t>(std::min<uint64_t>(available, c.arg(0xC)));
        const auto output = c.arg(0x18), fixup = c.arg(0x1C);
        if ((wanted && (!output || !Iop::ee_range(output, wanted))) || (fixup && !Iop::ee_range(fixup, 8))) {
            result(kMcDenied);
            return;
        }
        std::vector<uint8_t> data(wanted);
        if (wanted) {
            std::ifstream in(host, std::ios::binary);
            if (!in.seekg(h->pos)) { fail_io(kMcDenied); return; }
            in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
            if (!in && !in.eof()) { fail_io(kMcDenied); return; }
            data.resize(static_cast<size_t>(in.gcount()));
        }
        if (!data.empty()) c.ee_write(output, data);
        if (fixup) {
            const uint8_t zero[8] = {};  // no fix-up required
            c.ee_write(fixup, zero);
        }
        h->pos += static_cast<uint32_t>(data.size());
        result(static_cast<int32_t>(data.size()));
        return;
    }
    case 0x06: {  // sceMcWrite: desc {fd, -, -, size of the rest, -, head bytes, EE rest, -, head[16]}
        Handle* h = handle(c.arg(0));
        if (!h || !(h->flags & kMcWrite)) { result(kMcDenied); return; }
        const uint32_t head = c.arg(0x14), rest = c.arg(0xC), input = c.arg(0x18);
        if (!head && !rest) { result(0); return; }
        if (head > 16 || c.send.size() < 0x20u + head || (rest && (!input || !Iop::ee_range(input, rest)))) {
            result(kMcDenied);
            return;
        }
        if (uint64_t(head) + rest > kTotalClusters * 1024u) { fail_io(kMcFull); return; }
        const auto host = backing(*h);
        if (host.empty()) { fail_io(kMcNoEntry); return; }
        std::vector<uint8_t> data(c.send.begin() + 0x20, c.send.begin() + 0x20 + head);
        if (rest) {
            const uint8_t* p = iop_.ee_ptr(input, rest);
            data.insert(data.end(), p, p + rest);
        }
        const uint64_t old = fs::file_size(host, ec);
        if (ec) { fail_io(kMcNoEntry); return; }
        const uint64_t final_size = std::max(old, h->pos + uint64_t(data.size()));
        if (file_clusters(final_size) - file_clusters(old) > free_clusters(h->port)) { fail_io(kMcFull); return; }
        if (!changing()) { result(kMcDenied); return; }
        std::fstream out(host, std::ios::binary | std::ios::in | std::ios::out);
        out.seekp(h->pos);
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        out.close();
        if (!out) {
            host_refused("write", host);
            fail_io(kMcDenied);
            return;
        }
        h->pos += static_cast<uint32_t>(data.size());
        result(static_cast<int32_t>(data.size()));
        return;
    }
    case 0x0A: result(handle(c.arg(0)) ? kMcOk : kMcDenied); return;  // sceMcFlush
    case 0x0C: {  // sceMcChdir: name param {port, slot, -, -, EE buffer for the new directory, name}
        const unsigned port = c.arg(0);
        if (!inserted(port, c.arg(4))) { result(kMcNoCard); return; }
        std::string path;
        if (!resolve(port, c.str(0x14, 1024), path) || !fs::is_directory(host_of(port, path), ec)) {
            result(kMcNoEntry);
            return;
        }
        if (const uint32_t buf = c.arg(0x10)) {
            if (!Iop::ee_range(buf, static_cast<uint32_t>(path.size() + 1))) { result(kMcDenied); return; }
            std::vector<uint8_t> bytes(path.begin(), path.end());
            bytes.push_back(0);
            c.ee_write(buf, bytes);
        }
        cwd_[port] = path;
        result(kMcOk);
        return;
    }
    case 0x0D: result(get_dir(c)); return;  // sceMcGetDir: {port, slot, mode, maxent, EE table, name}
    case 0x0E: {  // sceMcSetFileInfo: {port, slot, valid flags, -, EE sceMcTblGetDir, name}
        const unsigned port = c.arg(0);
        std::string path;
        if (!inserted(port, c.arg(4))) { result(kMcNoCard); return; }
        if (!resolve(port, c.str(0x14, 1024), path) || !fs::exists(host_of(port, path), ec)) {
            result(kMcNoEntry);
            return;
        }
        if (c.arg(8) & 0x10) {  // rename to the entry's name
            if (path == "/") { result(kMcDenied); return; }
            const auto table = c.arg(0x10);
            if (!table || !Iop::ee_range(table, 64)) { result(kMcDenied); return; }
            const uint8_t* t = iop_.ee_ptr(table, 64);
            std::string name;
            for (unsigned k = 0; k < 32 && t[0x20 + k]; ++k) name.push_back(static_cast<char>(t[0x20 + k]));
            if (!card_name(name)) { result(kMcDenied); return; }
            const fs::path from = host_of(port, path), to = from.parent_path() / from_utf8(name);
            if (fs::exists(to, ec)) { result(kMcNoEntry); return; }
            if (!changing()) { result(kMcDenied); return; }
            fs::rename(from, to, ec);
            if (ec) {
                host_refused("rename", from, ec);
                result(kMcDenied);
                return;
            }
            for (auto& [fd, h] : handles_) {
                if (h.port != port) continue;
                const auto rel = h.host.lexically_relative(from);
                if (rel.empty() || *rel.begin() == "..") continue;
                h.host = rel == "." ? to : to / rel;
            }
            auto& current = cwd_[port];
            if (current == path || current.starts_with(path + "/"))
                current = path.substr(0, path.rfind('/') + 1) + name + current.substr(path.size());
        }
        result(kMcOk);  // times and attributes: the host file's own
        return;
    }
    case 0x0F: {  // sceMcDelete: name param
        const unsigned port = c.arg(0);
        std::string path;
        if (!inserted(port, c.arg(4))) { result(kMcNoCard); return; }
        if (!resolve(port, c.str(0x14, 1024), path) || path == "/") { result(kMcNoEntry); return; }
        const fs::path host = host_of(port, path);
        if (!fs::exists(host, ec)) { result(kMcNoEntry); return; }
        if (fs::is_directory(host, ec) && !fs::is_empty(host, ec)) { result(kMcNotEmpty); return; }
        for (const auto& [fd, h] : handles_)
            if (h.host == host) { result(kMcDenied); return; }
        if (!changing()) { result(kMcDenied); return; }
        if (fs::remove(host, ec)) {
            result(kMcOk);
            return;
        }
        host_refused("delete", host, ec);
        result(kMcDenied);
        return;
    }
    case 0x10: case 0x11: {  // sceMcFormat, sceMcUnformat: desc {-, port, slot}: the card is emptied
        const unsigned port = c.arg(4);
        if (!inserted(port, c.arg(8))) { result(kMcNoCard); return; }
        const fs::path root = host_of(port, "/");
        if (root.empty() || !changing()) { result(kMcDenied); return; }
        if (!format_card(root)) {
            host_refused("format (empty)", root);
            result(kMcDenied);
            return;
        }
        rt::log("IOP: memory card %u %s", port + 1, c.fn == 0x10 ? "formatted" : "unformatted (emptied)");
        std::erase_if(handles_, [port](const auto& entry) { return entry.second.port == port; });
        cwd_[port] = "/";
        dir_rest_.clear();
        dir_search_ = false;
        result(kMcOk);
        return;
    }
    case 0x12: {  // sceMcGetEntSpace: the free entries in the directory's clusters (two entries a cluster)
        const unsigned port = c.arg(0);
        std::string path;
        if (!inserted(port, c.arg(4))) { result(kMcNoCard); return; }
        if (!resolve(port, c.str(0x14, 1024), path) || !fs::is_directory(host_of(port, path), ec)) {
            result(kMcNoEntry);
            return;
        }
        const auto spare = spare_directory_entries(host_of(port, path));
        result(spare ? static_cast<int32_t>(*spare) : kMcDenied);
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
