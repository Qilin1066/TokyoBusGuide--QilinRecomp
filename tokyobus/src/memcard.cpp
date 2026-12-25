// The memory cards (memcard.hpp; docs/iop.md for libmc's request layouts as read from tbg1).
#include "memcard.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstring>
#include <memory>
#include <ctime>
#include <optional>
#include <cstdio>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "iop.hpp"
#include "qilin/host/file_store.hpp"
#include "qilin/path.hpp"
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

// Whether the host can't say if anything is at `path` now (a file another program holds, or has marked deleted): it
// must not be taken for missing.
static bool cannot_tell(const fs::path& path) {
    std::error_code ec;
    const auto type = fs::symlink_status(path, ec).type();
    return type == fs::file_type::none || type == fs::file_type::unknown;
}

// An error on a file that was there: only one that has gone since is "no such entry".
static int32_t lost_or_denied(const std::error_code& ec) {
    return ec == std::errc::no_such_file_or_directory ? kMcNoEntry : kMcDenied;
}

// The pending copies of files being written (memcard.hpp), beside the cards in the save folder.
inline constexpr std::string_view kPendingPrefix = ".qilin-mc-pending-";

// A file's bytes on the disk (not only in the system's cache) before it replaces a save. On macOS and iOS fsync leaves
// them in the drive's own cache, which a power cut loses: F_FULLFSYNC flushes that too (fsync where it isn't offered).
static bool flush_to_disk(const fs::path& path) {
    std::FILE* f = qilin::open_file(path, "r+b");
    if (!f) return false;
#if defined(_WIN32)
    const bool ok = std::fflush(f) == 0 && _commit(_fileno(f)) == 0;
#else
    bool ok = std::fflush(f) == 0;
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    const bool full = ok && fcntl(fileno(f), F_FULLFSYNC) == 0;
#else
    const bool full = false;
#endif
    ok = ok && (full || fsync(fileno(f)) == 0);
#endif
    return std::fclose(f) == 0 && ok;
}

// Names the host's own tools leave in a folder a player opened (Finder's .DS_Store and ._ files, Explorer's
// Thumbs.db and desktop.ini): not the game's. The console's card never holds them, so the game neither lists them,
// counts their space, nor is refused deleting a save folder they are in (they go with it).
static bool host_clutter(std::string_view name) {
    const auto same = [&](std::string_view other) {
        return name.size() == other.size() && std::equal(name.begin(), name.end(), other.begin(), [](char a, char b) {
                   return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
               });
    };
    return name == ".DS_Store" || name.starts_with("._") || same("Thumbs.db") || same("desktop.ini");
}

static bool card_name(std::string_view name);
// A folder's entry as the game sees it: a name the card can hold, not the host's clutter.
static bool card_entry(const fs::path& path) {
    const std::string name = utf8_of(path.filename());
    return card_name(name) && !host_clutter(name);
}

MemoryCards::MemoryCards(Iop& iop) : iop_(iop) {}

MemoryCards::~MemoryCards() {
    for (auto& [fd, h] : handles_) discard(h);
}

void MemoryCards::drop_stale_pending() const {
    std::error_code ec;
    for (fs::directory_iterator it(iop_.config().memory_cards, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code status_error;
        const std::string name = utf8_of(it->path().filename());
        // A format cut short by the end of a run (format_card's ".qilin-mc-format-<tick>-<n>", the card it replaced
        // inside as "previous") was left there for good, up to 8 MiB, and with the card folder gone in between the two
        // renames the saves seemed lost. The game was never told it was done: the card is put back if it is gone (as
        // a format that didn't happen), and the leftover removed.
        if (name.starts_with(".qilin-mc-format-") && it->is_directory(status_error) && !status_error) {
            const fs::path card = card_folder(0), previous = it->path() / "previous";
            if (fs::symlink_status(card, status_error).type() == fs::file_type::not_found &&
                fs::is_directory(fs::symlink_status(previous, status_error))) {
                fs::rename(previous, card, status_error);
                if (status_error) {
                    rt::log("IOP: memory card: a format cut short left the card in %s, which can't be put back: %s",
                            utf8_of(previous).c_str(), status_error.message().c_str());
                    continue;
                }
                rt::log("IOP: memory card: a format cut short in an earlier run was undone (the card was put back)");
            }
            if (fs::exists(card, status_error) || !fs::exists(previous, status_error)) fs::remove_all(it->path(), status_error);
            continue;
        }
        if (!name.starts_with(kPendingPrefix) || !it->is_regular_file(status_error)) continue;
        rt::log("IOP: memory card: a save cut short in an earlier run was dropped (%s): the card kept the save before it",
                utf8_of(it->path().filename()).c_str());
        fs::remove(it->path(), status_error);
    }
}

bool MemoryCards::changing() {
    if (changed_) return true;
    if (before_change_ && !before_change_()) {
        tell_player("The game's save was refused: the memory card couldn't be copied into the saves' history first.\n"
                    "Another program may be using its files, or the disk is full. Save again.");
        return false;
    }
    return changed_ = true;
}

void MemoryCards::tell_player(const std::string& text) const {
    if (tell_player_) tell_player_(text);
}

void MemoryCards::read_failed(const fs::path& host) {
    host_refused("read", host);
    unread_.insert(host);
    tell_player("The save " + utf8_of(host.filename()) + " can't be read now: another program is using it (a virus scanner, a cloud folder).\n"
                "It is still there, and nothing will be saved over it. Wait a moment, then load again.");
}

bool MemoryCards::keep_unread(const fs::path& host) {
    for (auto it = unread_.begin(); it != unread_.end();) {
        std::error_code ec;
        if (fs::symlink_status(*it, ec).type() == fs::file_type::not_found) {
            it = unread_.erase(it);  // (taken away by the player)
            continue;
        }
        const auto within = it->lexically_relative(host);
        if (!within.empty() && *within.begin() != "..") {
            rt::log("IOP: memory card: a change to %s refused: the game couldn't read %s before", utf8_of(host).c_str(), utf8_of(*it).c_str());
            tell_player("Not saved: the save " + utf8_of(it->filename()) + " couldn't be read before, so it is kept as it is.\n"
                        "Load it first, or start the game again.");
            return true;
        }
        ++it;
    }
    return false;
}

void MemoryCards::reset() {
    // An IOP reboot: what the game wrote and was told was written stays written.
    for (auto& [fd, h] : handles_) commit(h);
    handles_.clear();
    cwd_ = {"/", "/"};
    reported_ = {};
    dir_rest_.clear();
    dir_search_ = false;
}

fs::path MemoryCards::card_folder(unsigned port) const {
    return iop_.config().memory_cards / (port == 0 ? "card0" : "card1");
}

fs::path MemoryCards::backing(const Handle& h) const {
    const auto relative = h.host.lexically_relative(card_folder(h.port)).generic_u8string();
    if (relative.empty() || relative == u8".." || relative.starts_with(u8"../")) return {};
    const std::string path = relative == u8"." ? "/" : "/" + std::string(relative.begin(), relative.end());
    return host_of(h.port, path);
}

fs::path MemoryCards::content(const Handle& h) const {
    for (const auto& [fd, other] : handles_)
        if (!other.pending.empty() && other.port == h.port && other.host == h.host) return other.pending;
    return backing(h);
}

bool MemoryCards::stage(Handle& h, bool empty) {
    if (!h.pending.empty()) return true;
    const fs::path host = backing(h);
    if (host.empty()) return false;
    std::error_code ec;
    fs::path copy;
    for (;;) {
        copy = iop_.config().memory_cards /
               (std::string(kPendingPrefix) + std::to_string(h.port) + "-" + std::to_string(pending_serial_++));
        const bool taken = fs::exists(copy, ec);
        if (ec) return false;
        if (!taken) break;
    }
    if (empty) {
        std::ofstream stream(copy, std::ios::binary | std::ios::trunc);
        if (!stream) {
            host_refused("start writing", host);
            return false;
        }
    } else if (!qilin::host::retry_while_held(host, [&] { return fs::copy_file(host, copy, ec); })) {
        host_refused("start writing", host, ec);
        fs::remove(copy, ec);
        return false;
    }
    h.pending = std::move(copy);
    return true;
}

bool MemoryCards::commit(Handle& h) {
    if (h.pending.empty()) return true;
    const fs::path copy = std::exchange(h.pending, {});
    const fs::path host = backing(h);
    // The replacement itself made durable too: written through on Windows (retried while a scanner or a backup tool
    // holds the file a moment), the folder's entry flushed elsewhere, so a power cut after the close keeps the save.
    if (!host.empty() && flush_to_disk(copy)) {
        for (int tries = 0; tries < 4; ++tries)  // (each waits half a second for a file held so)
            if (qilin::host::atomic_replace_staged(copy, host)) return true;
    }
    host_refused("save", host.empty() ? h.host : host);
    tell_player("The game's save " + utf8_of(h.host.filename()) + " couldn't be written: another program may be using it, or the disk is full.\n"
                "The save before it is unchanged. Save again.");
    std::error_code ec;
    fs::remove(copy, ec);
    return false;
}

void MemoryCards::discard(Handle& h) {
    if (h.pending.empty()) return;
    std::error_code ec;
    fs::remove(std::exchange(h.pending, {}), ec);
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
        if (!card_entry(it->path())) continue;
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
        if ((fs::is_regular_file(status) || fs::is_directory(status)) && card_entry(it->path())) odd ^= 1;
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

uint64_t MemoryCards::pending_clusters(unsigned port, const Handle* except) const {
    uint64_t total = 0;
    for (const auto& [fd, h] : handles_) {
        if (&h == except || h.pending.empty() || h.port != port) continue;
        std::error_code ec;
        const uint64_t now = file_clusters(fs::file_size(h.pending, ec));
        if (ec) continue;
        const fs::path host = backing(h);
        const uint64_t before = host.empty() ? 0 : file_clusters(fs::file_size(host, ec));
        if (!ec && now > before) total += now - before;
    }
    return total;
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

// A name the card can hold that every host stores as it is: no separators, no control characters or characters
// Windows refuses in a file name, and valid UTF-8 (on Windows a name that isn't can't become a path at all: the
// conversion throws and the program would stop without a word). The game is told there is no such entry.
static bool card_name(std::string_view name) {
    if (name.empty() || name == "." || name == ".." || name.size() > 32) return false;
    for (size_t i = 0; i < name.size();) {
        const auto c = static_cast<unsigned char>(name[i]);
        if (c < 0x80) {
            if (c < 0x20 || c == 0x7F || std::string_view("/\\:*?\"<>|").find(static_cast<char>(c)) != std::string_view::npos)
                return false;
            ++i;
            continue;
        }
        // The first continuation byte's range rules out overlong forms, surrogates and code points past U+10FFFF.
        unsigned length = 0, low = 0x80, high = 0xBF;
        if (c >= 0xC2 && c <= 0xDF) length = 2;
        else if (c >= 0xE0 && c <= 0xEF) length = 3, low = c == 0xE0 ? 0xA0 : 0x80, high = c == 0xED ? 0x9F : 0xBF;
        else if (c >= 0xF0 && c <= 0xF4) length = 4, low = c == 0xF0 ? 0x90 : 0x80, high = c == 0xF4 ? 0x8F : 0xBF;
        if (!length || i + length > name.size()) return false;
        for (unsigned k = 1; k < length; ++k) {
            const auto n = static_cast<unsigned char>(name[i + k]);
            if (n < (k == 1 ? low : 0x80u) || n > (k == 1 ? high : 0xBFu)) return false;
        }
        i += length;
    }
    return true;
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
        if (leaf && (status.type() == fs::file_type::none || status.type() == fs::file_type::unknown)) return true;  // (cannot_tell)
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
    if (cannot_tell(host)) {
        host_refused("open", host);
        return kMcDenied;
    }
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
        if (exists && (flags & kMcWrite) && keep_unread(host)) return kMcDenied;
        if (create) {
            if (!exists) {
                const auto spare = spare_directory_entries(host.parent_path());
                if (!spare) return kMcDenied;
                if (!*spare && free_clusters(port) == 0) return kMcFull;
            }
            if (!changing()) return kMcDenied;
            if (!exists) {  // (an existing file is emptied in its pending copy: the save stays until the close)
                std::ofstream stream(host, std::ios::binary | std::ios::trunc);
                if (!stream) {
                    host_refused("create", host);
                    return kMcDenied;
                }
            }
        }
    }
    int32_t fd = 0;
    while (handles_.contains(fd)) ++fd;
    Handle& handle = handles_.emplace(fd, Handle{port, host, flags, 0, directory, {}}).first->second;
    if (!directory && exists && (flags & kMcCreate) && !stage(handle, true)) {
        handles_.erase(fd);
        return kMcDenied;
    }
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
        // (Incremented with an error code: the range-for's increment throws when the folder changes under it.)
        for (fs::directory_iterator it(host, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code entry_error;
            const auto& e = *it;
            const auto status = e.symlink_status(entry_error);
            // (One that is there and can't be looked at fails the list: left out, its save would seem gone.)
            const auto unlisted = [&] {
                if (entry_error == std::errc::no_such_file_or_directory || !card_entry(e.path())) return false;
                host_refused("list", e.path(), entry_error);
                return true;
            };
            if (entry_error && unlisted()) return kMcDenied;
            if (entry_error || !(fs::is_directory(status) || fs::is_regular_file(status))) continue;
            Entry en{utf8_of(e.path().filename()), fs::is_directory(status), 0, e.last_write_time(entry_error)};
            if (entry_error && unlisted()) return kMcDenied;
            if (entry_error || !card_name(en.name) || host_clutter(en.name)) continue;
            if (!en.directory) {
                // A file being written reads as its pending copy (as sceMcRead and sceMcSeek see it), not as the
                // save still on the disk: the game checks what it wrote by listing it before the close.
                fs::path sized = e.path();
                for (const auto& [fd, h] : handles_)
                    if (!h.pending.empty() && h.port == port && h.host == e.path()) sized = h.pending;
                en.size = static_cast<uint32_t>(fs::file_size(sized, entry_error));
            }
            if (entry_error && unlisted()) return kMcDenied;
            if (entry_error) continue;
            sorted.push_back(std::move(en));
        }
        if (ec) return lost_or_denied(ec);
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

void MemoryCards::mcserv(RpcCall& c, std::span<const uint8_t> ee_input) {
    auto result = [&](int32_t r) { c.ret(0, static_cast<uint32_t>(r)); };
    auto handle = [&](uint32_t fd) -> Handle* {
        const auto it = handles_.find(static_cast<int32_t>(fd));
        return it == handles_.end() ? nullptr : &it->second;
    };
    // mcman closes a handle an I/O error hits: its unfinished writes are dropped, the file keeps its last save.
    const auto fail_io = [&](int32_t error) {
        if (Handle* h = handle(c.arg(0))) discard(*h);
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
            // Less what the open handles' pending copies have grown by: that space is taken once they close (and a
            // write is refused against it), so a game checking for room mid-save isn't told it has more.
            const uint32_t free = free_clusters(port);
            wr32(type_free + 4, static_cast<uint32_t>(free - std::min<uint64_t>(free, pending_clusters(port, nullptr))));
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
    case 0x03: {  // sceMcClose: desc {fd}: the handle's writes replace the file
        const auto it = handles_.find(static_cast<int32_t>(c.arg(0)));
        if (it == handles_.end()) { result(kMcDenied); return; }
        const bool saved = commit(it->second);
        handles_.erase(it);
        result(saved ? kMcOk : kMcDenied);
        return;
    }
    case 0x04: {  // sceMcSeek: desc {fd, -, -, -, offset, origin}
        Handle* h = handle(c.arg(0));
        if (!h) { result(kMcDenied); return; }
        const int64_t off = static_cast<int32_t>(c.arg(0x10));
        int64_t pos = off;
        switch (c.arg(0x14)) {
        case 0: break;
        case 2: {
            const auto host = h->directory ? backing(*h) : content(*h);
            if (host.empty()) { result(kMcNoEntry); return; }
            if (h->directory) {
                pos += 2;  // "." and ".." are directory entries as well.
                fs::directory_iterator it(host, ec), end;
                for (; !ec && it != end; it.increment(ec)) pos += card_entry(it->path()) ? 1 : 0;
            } else {
                const auto size = fs::file_size(host, ec);
                if (!ec) pos = size > UINT32_MAX ? 0 : pos + static_cast<int64_t>(size);
            }
            if (ec) { result(lost_or_denied(ec)); return; }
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
        const auto host = content(*h);
        if (host.empty()) { fail_io(kMcNoEntry); return; }
        const uint64_t size = fs::file_size(host, ec);
        if (ec) { fail_io(lost_or_denied(ec)); return; }
        const uint64_t available = size > h->pos ? size - h->pos : 0;
        const uint32_t wanted = static_cast<uint32_t>(std::min<uint64_t>(available, c.arg(0xC)));
        const auto output = c.arg(0x18), fixup = c.arg(0x1C);
        if ((wanted && (!output || !Iop::ee_range(output, wanted))) || (fixup && !Iop::ee_range(fixup, 8))) {
            result(kMcDenied);
            return;
        }
        std::vector<uint8_t> data(wanted);
        if (wanted) {
            std::ifstream in;
            const bool opened = qilin::host::retry_while_held(host, [&] {
                in.clear();
                in.open(host, std::ios::binary);
                return in.is_open();
            });
            if (opened && in.seekg(h->pos)) in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
            if (!opened || (!in && !in.eof())) {
                read_failed(host);
                fail_io(kMcDenied);
                return;
            }
            data.resize(static_cast<size_t>(in.gcount()));
            unread_.erase(host);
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
            if (ee_input.size() != rest) { result(kMcDenied); return; }
            data.insert(data.end(), ee_input.begin(), ee_input.end());
        }
        const uint64_t saved = fs::file_size(host, ec);  // the file as the card holds it now
        if (ec) { fail_io(lost_or_denied(ec)); return; }
        const uint64_t current = h->pending.empty() ? saved : fs::file_size(h->pending, ec);
        if (ec) { fail_io(kMcDenied); return; }
        const uint64_t final_size = std::max(current, h->pos + uint64_t(data.size()));
        const uint64_t growth = file_clusters(final_size) > file_clusters(saved) ? file_clusters(final_size) - file_clusters(saved) : 0;
        if (growth + pending_clusters(h->port, h) > free_clusters(h->port)) { fail_io(kMcFull); return; }
        if (keep_unread(host) || !changing()) { result(kMcDenied); return; }
        if (!stage(*h, false)) { fail_io(kMcDenied); return; }
        std::fstream out(h->pending, std::ios::binary | std::ios::in | std::ios::out);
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
    case 0x0A: {  // sceMcFlush: the writes so far replace the file (the handle stays open)
        Handle* h = handle(c.arg(0));
        if (!h) { result(kMcDenied); return; }
        if (!commit(*h)) { fail_io(kMcDenied); return; }
        result(kMcOk);
        return;
    }
    case 0x0C: {  // sceMcChdir: name param {port, slot, -, -, EE buffer for the current directory, name}
        const unsigned port = c.arg(0);
        if (!inserted(port, c.arg(4))) { result(kMcNoCard); return; }
        std::string path;
        if (!resolve(port, c.str(0x14, 1024), path) || !fs::is_directory(host_of(port, path), ec)) {
            result(kMcNoEntry);
            return;
        }
        // libmc's currentDir: the directory before the change (the game goes back to it with a second sceMcChdir).
        if (const uint32_t buf = c.arg(0x10)) {
            const std::string& before = cwd_[port];
            if (!Iop::ee_range(buf, static_cast<uint32_t>(before.size() + 1))) { result(kMcDenied); return; }
            std::vector<uint8_t> bytes(before.begin(), before.end());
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
            result(ec ? lost_or_denied(ec) : kMcNoEntry);
            return;
        }
        if (c.arg(8) & 0x10) {  // rename to the entry's name
            if (path == "/") { result(kMcDenied); return; }
            const auto table = c.arg(0x10);
            if (!table || !Iop::ee_range(table, 64)) { result(kMcDenied); return; }
            if (ee_input.size() != 64) { result(kMcDenied); return; }
            const uint8_t* t = ee_input.data();
            std::string name;
            for (unsigned k = 0; k < 32 && t[0x20 + k]; ++k) name.push_back(static_cast<char>(t[0x20 + k]));
            if (!card_name(name)) { result(kMcDenied); return; }
            const fs::path from = host_of(port, path), to = from.parent_path() / from_utf8(name);
            // A name differing only in case is the same file on a case-insensitive disk (Windows, macOS): exists() is
            // true of the file itself, which refused the rename. Only another file stops it.
            if (fs::exists(to, ec) && !fs::equivalent(from, to, ec)) { result(kMcNoEntry); return; }
            if (keep_unread(from) || !changing()) { result(kMcDenied); return; }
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
        if (!fs::exists(host, ec)) { result(ec ? lost_or_denied(ec) : kMcNoEntry); return; }
        // A folder holding only the host's clutter (memcard.cpp's host_clutter) is empty to the game: that goes with
        // it. Anything else in it, a save or a file the card can't name, keeps it (-6).
        const bool directory = fs::is_directory(host, ec);
        std::vector<fs::path> clutter;
        if (directory) {
            bool other = false;
            for (fs::directory_iterator it(host, ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code status_error;
                if (host_clutter(utf8_of(it->path().filename())) && !it->is_directory(status_error) && !status_error)
                    clutter.push_back(it->path());
                else
                    other = true;
            }
            if (ec || other) { result(ec ? kMcDenied : kMcNotEmpty); return; }
        }
        for (const auto& [fd, h] : handles_)
            if (h.host == host) { result(kMcDenied); return; }
        if (keep_unread(host) || !changing()) { result(kMcDenied); return; }
        for (const fs::path& junk : clutter) fs::remove(junk, ec);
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
        if (root.empty() || keep_unread(root) || !changing()) { result(kMcDenied); return; }
        if (!format_card(root)) {
            host_refused("format (empty)", root);
            result(kMcDenied);
            return;
        }
        rt::log("IOP: memory card %u %s", port + 1, c.fn == 0x10 ? "formatted" : "unformatted (emptied)");
        for (auto& [fd, h] : handles_)
            if (h.port == port) discard(h);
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
    drop_stale_pending();
    iop_.add_server({0x80000400, 0x420, [this](RpcCall& c) { serve(c); }, "mcserv"});
}

namespace {
struct McJob {
    uint32_t fn = 0;
    std::vector<uint8_t> send, recv, input;
};
}  // namespace

void MemoryCards::serve(RpcCall& c) {
    auto job = std::make_shared<McJob>();
    job->fn = c.fn;
    job->send.assign(c.send.begin(), c.send.end());
    const auto word = [&](uint32_t offset) { return offset + 4 <= c.send.size() ? c.arg(offset) : 0u; };
    // The EE memory the call reads, taken now, as the EE handed it over with the call. (Out of range: none, and the
    // call refuses it as before.)
    uint32_t from = 0, size = 0;
    if (c.fn == 0x06) from = word(0x18), size = word(0xC);         // sceMcWrite's data past the head
    else if (c.fn == 0x0E && (word(8) & 0x10)) from = word(0x10), size = 64;  // sceMcSetFileInfo's entry (a rename)
    if (from && size && Iop::ee_range(from, size)) {
        const uint8_t* p = iop_.ee_ptr(from, size);
        job->input.assign(p, p + size);
    }
    const size_t recv_size = c.recv.size();
    c.host_then(
        [this, job, recv_size](HostTask& t) {
            RpcCall d{iop_, 0x80000400, job->fn, job->send, std::vector<uint8_t>(recv_size), 0, true, {}, {}, {}};
            mcserv(d, job->input);
            job->recv = std::move(d.recv);
            t.late_writes = std::move(d.ee_writes);
            return true;
        },
        [job](std::span<uint8_t> recv, bool ok) {
            // (The work failed, an exception in it: the call fails as an I/O error does, not with a 0 the game would
            // take for success.)
            if (!ok) {
                if (recv.size() >= 4) wr32(recv.data(), static_cast<uint32_t>(kMcDenied));
                return;
            }
            if (!recv.empty()) std::memcpy(recv.data(), job->recv.data(), std::min(recv.size(), job->recv.size()));
        });
    c.host_task().what = "mcserv";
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
