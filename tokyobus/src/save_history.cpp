// The saves' history and the restart (save_history.hpp).
#include "save_history.hpp"
#include "file_time.hpp"
#include "run_end.hpp"

#include <stdexcept>
#include <utility>
#include <cstdint>
#include <charconv>
#include <algorithm>
#include <limits>
#include <map>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <mutex>
#include <string_view>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "qilin/host/file_store.hpp"
#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#endif
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus {
namespace fs = std::filesystem;

namespace {

constexpr const char* kHistory = "save-backups";
constexpr const char* kCard = "card0";
constexpr const char* kRequest = "restore-save.txt";
constexpr const char* kApplying = "restore-save.applying.txt";
std::mutex history_mutex;
constexpr uintmax_t kCardBytes = uintmax_t{8} << 20;  // a copy larger than the card is no copy of it

bool fail(std::string& error, const std::string& text, const std::error_code& ec = {}) {
    error = text + (ec ? ": " + ec.message() : "");
    return false;
}

// "<20 digits>-<6 digits>": a copy's name (microseconds since 1970, then a sequence for two in one microsecond).
bool copy_name(std::string_view name) {
    if (name.size() != 27 || name[20] != '-') return false;
    for (size_t i = 0; i < name.size(); ++i)
        if (i != 20 && (name[i] < '0' || name[i] > '9')) return false;
    return true;
}

// A rename over a path; on Windows a file may still be open in a process that is closing (a restart's old one), so
// it's tried again for a while.
void rename_retrying(const fs::path& from, const fs::path& to, std::error_code& ec) {
    fs::rename(from, to, ec);
#if defined(_WIN32)
    for (int attempt = 0; ec && attempt < 25; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        fs::rename(from, to, ec);
    }
#endif
}

// A descriptor's data on the disk itself: on macOS and iOS fsync leaves it in the drive's own cache, which a power cut
// loses; F_FULLFSYNC flushes that too (fsync where the file system doesn't offer it).
#if !defined(_WIN32)
bool sync_descriptor(int fd) {
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    if (fcntl(fd, F_FULLFSYNC) == 0) return true;
#endif
    return fsync(fd) == 0;
}
#endif

// A folder's entries on the disk (a copy renamed into the history, a card swapped by a restore): a rename is only in
// the system's cache until then, so a power cut could take a copy back out of the history. Windows has nothing to do.
void sync_folder(const fs::path& folder) {
#if !defined(_WIN32)
    const int fd = open(folder.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd < 0) return;
    (void)sync_descriptor(fd);
    close(fd);
#else
    (void)folder;
#endif
}

// One file copied and flushed to the disk, its modification time kept (the card's dates are its files').
bool copy_file_flushed(const fs::path& from, const fs::path& to, uintmax_t& remaining, std::string& error) {
    std::FILE* in = nullptr;  // (waited for while another program holds it: the change it comes before was refused)
    if (!qilin::host::retry_while_held(from, [&] { return (in = qilin::open_file(from, "rb")) != nullptr; })) return fail(error, "cannot read " + qilin::utf8_path(from));
    std::FILE* out = qilin::open_file(to, "wbx");
    if (!out) {
        std::fclose(in);
        return fail(error, "cannot write " + qilin::utf8_path(to));
    }
    char buffer[1 << 15];
    bool ok = true, oversized = false;
    for (size_t n; ok && (n = std::fread(buffer, 1, sizeof buffer, in)) > 0;) {
        if (n > remaining) {
            oversized = true;
            ok = false;
            break;
        }
        remaining -= n;
        ok = std::fwrite(buffer, 1, n, out) == n;
    }
    ok = ok && !std::ferror(in) && std::fflush(out) == 0;
#if defined(_WIN32)
    ok = ok && _commit(_fileno(out)) == 0;
#else
    ok = ok && sync_descriptor(fileno(out));
#endif
    std::fclose(in);
    ok = std::fclose(out) == 0 && ok;
    if (oversized) return fail(error, "the copy exceeds memory card capacity");
    if (!ok) return fail(error, "cannot copy " + qilin::utf8_path(from) + " and flush it");
    std::error_code ec;
    fs::last_write_time(to, fs::last_write_time(from, ec), ec);
    return true;
}

// A folder tree copied (folders and plain files only: a link is refused), into `to`, which mustn't exist.
bool copy_tree(const fs::path& from, const fs::path& to, uintmax_t& remaining, std::string& error) {
    std::error_code ec;
    if (!fs::create_directory(to, ec)) return fail(error, "cannot make a new directory " + qilin::utf8_path(to), ec);
    for (fs::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) return fail(error, "cannot inspect " + qilin::utf8_path(it->path()), ec);
        const fs::path target = to / it->path().filename();
        if (fs::is_directory(status)) {
            if (!copy_tree(it->path(), target, remaining, error)) return false;
        } else if (fs::is_regular_file(status)) {
            if (!copy_file_flushed(it->path(), target, remaining, error)) return false;
        } else {
            return fail(error, qilin::utf8_path(it->path()) + " is neither a folder nor a plain file");
        }
    }
    if (ec) return fail(error, "cannot list " + qilin::utf8_path(from), ec);
    fs::last_write_time(to, fs::last_write_time(from, ec), ec);
    return true;
}

// The bytes of a tree's files, false if it holds anything but folders and plain files.
bool tree_bytes(const fs::path& dir, uintmax_t& bytes) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) return false;
        if (fs::is_regular_file(status)) {
            const auto size = it->file_size(ec);
            if (ec || size > kCardBytes - bytes) return false;
            bytes += size;
        } else if (!fs::is_directory(status)) return false;
        if (ec) return false;
    }
    return !ec;
}

// A copy in the history: save-backups/card0/<time>-<sequence>, a folder of folders and files no larger than a card,
// reached through no link.
bool backup_ok(const fs::path& data, const fs::path& backup, std::string& error, bool require_card = true) {
    const fs::path history = data / kHistory;
    const fs::path relative = backup.lexically_normal().lexically_relative(history.lexically_normal());
    const std::vector<fs::path> parts(relative.begin(), relative.end());
    if (parts.size() != 2 || parts[0] != kCard || !copy_name(qilin::utf8_path(parts[1])))
        return fail(error, "not a copy in the saves' history");
    if (!require_card) return true;
    std::error_code ec;
    for (const fs::path& p : {history, history / kCard, backup}) {
        const auto status = fs::symlink_status(p, ec);
        if (ec) return fail(error, "cannot inspect a path in the saves' history", ec);
        if (fs::is_symlink(status)) return fail(error, "a link in the saves' history");
    }
    if (!fs::is_directory(backup, ec)) return fail(error, "the copy is missing", ec);
    uintmax_t bytes = 0;
    if (!tree_bytes(backup, bytes)) return fail(error, "the copy holds something that is not a save");
    if (bytes > kCardBytes) return fail(error, "the copy is larger than a memory card");
    return true;
}

// A restore may have stopped with the previous card beside the destination.
bool settle_swap(const fs::path& card, std::string& error) {
    fs::path aside = card;
    aside += ".old";
    std::error_code ec;
    const auto previous = fs::symlink_status(aside, ec);
    if (previous.type() == fs::file_type::not_found) return true;
    if (ec || !fs::is_directory(previous)) return fail(error, "the previous memory card is not a directory", ec);
    const auto current = fs::symlink_status(card, ec);
    if (current.type() == fs::file_type::not_found) {
        rename_retrying(aside, card, ec);
        if (ec) return fail(error, "cannot put the previous memory card back", ec);
        qilin::rt::log("saves: a restore cut short was undone (the previous card was put back)");
        return true;
    }
    if (ec || !fs::is_directory(current))
        return fail(error, "cannot verify the live memory card; the previous copy was kept", ec);
    uintmax_t live_bytes = 0;
    if (!tree_bytes(card, live_bytes)) return fail(error, "the live memory card is invalid; the previous copy was kept");
    fs::remove_all(aside, ec);
    return !ec || fail(error, "cannot remove the old memory card", ec);
}

constexpr std::string_view kStagePrefix = ".qilin-card-stage-";

bool card_stage_name(std::string_view name) {
    if (!name.starts_with(kStagePrefix)) return false;
    const auto suffix = name.substr(kStagePrefix.size());
    const auto dash = suffix.find('-');
    return dash != 0 && dash != suffix.npos && dash + 1 != suffix.size() &&
           suffix.find_first_not_of("0123456789-") == suffix.npos && suffix.find('-', dash + 1) == suffix.npos;
}


struct CardStage {
    fs::path root;
    ~CardStage() {
        if (root.empty()) return;
        std::error_code ec;
        if (fs::is_directory(fs::symlink_status(root, ec))) fs::remove_all(root, ec);
    }
};

fs::path reserve_card_stage(const fs::path& parent, std::string& error) {
    static std::atomic<unsigned> serial{0};
#if defined(_WIN32)
    const auto pid = _getpid();
#else
    const auto pid = getpid();
#endif
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        const auto path = parent / (std::string(kStagePrefix) + std::to_string(pid) + "-" + std::to_string(serial.fetch_add(1)));
        std::error_code ec;
        if (fs::create_directory(path, ec)) return path;
        if (ec && ec != std::errc::file_exists) {
            fail(error, "cannot reserve a memory card staging directory", ec);
            return {};
        }
    }
    fail(error, "cannot reserve a memory card staging directory");
    return {};
}

void prune_card_stages(const fs::path& parent, std::string_view active = {}) {
    std::error_code ec;
    for (fs::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code inspect;
        const std::string name = qilin::utf8_path(it->path().filename());
        if (!card_stage_name(name) || name == active || !fs::is_directory(it->symlink_status(inspect))) continue;
        const auto age = fs::last_write_time(it->path(), inspect);
        if (!inspect && fs::file_time_type::clock::now() - age > std::chrono::minutes(10))
            fs::remove_all(it->path(), inspect);
    }
}

}  // namespace

namespace {
// The data folder, once its own name is long, in Windows' form without the limit of 260 characters (\\?\ before it). A
// copy's name in the history is longer than the card's own files', so in such a folder a save fitted and its copy
// didn't: each change to the card was refused.
fs::path storage_folder(const fs::path& data) {
#if defined(_WIN32)
    const auto unlimited = [](const fs::path& p) { return p.native().starts_with(L"\\\\?\\") || p.native().starts_with(L"\\\\.\\"); };
    if (unlimited(data)) return data;
    std::error_code ec;
    fs::path whole = fs::absolute(data, ec);
    if (ec) return data;
    if (unlimited(whole)) return whole;
    whole = whole.lexically_normal().make_preferred();
    const std::wstring& name = whole.native();
    if (name.size() < 120) return data;
    return fs::path(name.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + name.substr(2) : L"\\\\?\\" + name);
#else
    return data;
#endif
}
}  // namespace

fs::path card_folder_of(const fs::path& data) { return storage_folder(data) / "memcards" / kCard; }

namespace {

bool snapshot_card(const fs::path& data, fs::path& snapshot, std::string& error) {
    const fs::path card = card_folder_of(data);
    std::error_code ec;
    const auto status = fs::symlink_status(card, ec);
    if (ec == std::errc::no_such_file_or_directory || (!ec && status.type() == fs::file_type::not_found)) return error.clear(), true;
    if (ec) return fail(error, "cannot inspect the memory card", ec);
    if (!fs::is_directory(status)) return fail(error, qilin::utf8_path(card) + " isn't a folder");
    const bool empty = fs::is_empty(card, ec);
    if (ec) return fail(error, "cannot read the memory card directory", ec);
    if (empty) return error.clear(), true;
    uintmax_t bytes = 0;
    if (!tree_bytes(card, bytes)) return fail(error, "the live card contains invalid files or exceeds card capacity");
    const fs::path history = data / kHistory, dir = history / kCard;
    for (const fs::path& p : {history, dir}) {
        const auto entry = fs::symlink_status(p, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) return fail(error, "cannot inspect the saves' history", ec);
        if (!ec && fs::is_symlink(entry)) return fail(error, "a link in the saves' history");
    }
    fs::create_directories(dir, ec);
    if (ec) return fail(error, "cannot make the saves' history", ec);
    prune_card_stages(dir);
    // Copies cut short by older builds use timestamped temporary names.
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".tmp" && copy_name(qilin::utf8_path(it->path().stem()))) {
            std::error_code ignored;
            fs::remove_all(it->path(), ignored);
        }
    if (ec) return fail(error, "cannot list the saves' history", ec);
    auto ticks = std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    // The names give the order: after a clock set back, a new copy named by it came before the ones kept, was
    // listed as an older one, and was the first to go. It is named after the newest instead.
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = qilin::utf8_path(it->path().filename());
        int64_t kept = 0;
        if (!copy_name(name) || std::from_chars(name.data(), name.data() + 20, kept).ec != std::errc{}) continue;
        ticks = std::max(ticks, kept < std::numeric_limits<int64_t>::max() ? kept + 1 : kept);
    }
    if (ec) return fail(error, "cannot list the saves' history", ec);
    fs::path destination;
    for (unsigned sequence = 0;; ++sequence) {
        char name[40];
        std::snprintf(name, sizeof name, "%020lld-%06u", static_cast<long long>(ticks), sequence);
        destination = dir / name;
        const bool exists = fs::exists(destination, ec);
        if (ec) return fail(error, "cannot inspect a copy's name", ec);
        if (!exists) break;
    }
    const CardStage stage{reserve_card_stage(dir, error)};
    if (stage.root.empty()) return false;
    const auto temporary = stage.root / kCard;
    uintmax_t remaining = kCardBytes;
    if (!copy_tree(card, temporary, remaining, error)) return false;
    fs::rename(temporary, destination, ec);
    if (ec) return fail(error, "cannot keep the card's copy", ec);
    sync_folder(dir);
    snapshot = std::move(destination);
    error.clear();
    return true;
}

struct RestorePreparation {
    std::string stage;
    bool had_card = false;
};

bool read_restore_selection(const fs::path& data, const fs::path& request, fs::path& backup,
                            std::string& relative, bool& missing, std::string& error,
                            RestorePreparation* preparation = nullptr) {
    std::error_code ec;
    const auto status = fs::symlink_status(request, ec);
    missing = status.type() == fs::file_type::not_found;
    if (missing) return true;
    if (ec || !fs::is_regular_file(status)) return fail(error, "the restore request is not a regular file", ec);
    const bool applying = request.filename() == kApplying;
    if (!qilin::host::read_file(request, relative, nullptr, applying ? 1120 : 1024))
        return fail(error, "cannot read the restore request");
    if (relative.starts_with("\xEF\xBB\xBF")) relative.erase(0, 3);
    if (relative.ends_with('\n')) relative.pop_back();
    if (relative.ends_with('\r')) relative.pop_back();
    if (const auto separator = relative.find('\n'); separator != std::string::npos) {
        constexpr std::string_view prefix = "prepared ";
        const auto record = std::string_view(relative).substr(separator + 1);
        if (!applying || !record.starts_with(prefix) || record.size() < prefix.size() + 3 ||
            record[record.size() - 2] != ' ' || (record.back() != '0' && record.back() != '1'))
            return fail(error, "invalid prepared restore request");
        const auto stage = record.substr(prefix.size(), record.size() - prefix.size() - 2);
        if (!card_stage_name(stage)) return fail(error, "invalid memory card restore stage");
        if (preparation) *preparation = {std::string(stage), record.back() == '1'};
        relative.resize(separator);
    }
    if (relative.empty() || relative.size() > 1024 || relative.find('\r') != std::string::npos ||
        relative.find('\0') != std::string::npos)
        return fail(error, "invalid restore request");
    try {
        // (The request has "/", which separates nothing in a folder given as \\?\C:\...)
        backup = (data / kHistory / qilin::native_path(relative)).make_preferred();
    } catch (const std::system_error& e) {
        return fail(error, "cannot decode the restore request path", e.code());
    } catch (const std::runtime_error&) {  // (libc++, which the downloads have, throws this)
        return fail(error, "cannot decode the restore request path");
    }
    return true;
}

bool same_card_files(const fs::path& a, const fs::path& b) {
    std::ifstream left(a, std::ios::binary), right(b, std::ios::binary);
    if (!left || !right) return false;
    std::array<char, 8192> x, y;
    for (;;) {
        left.read(x.data(), x.size());
        right.read(y.data(), y.size());
        const auto count = left.gcount();
        if (left.bad() || right.bad() || count != right.gcount() ||
            !std::equal(x.begin(), x.begin() + count, y.begin())) return false;
        if (left.eof() || right.eof()) return left.eof() && right.eof();
        if (!left || !right) return false;
    }
}

bool same_card_entries(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    size_t left_count = 0, right_count = 0;
    for (fs::directory_iterator it(a, ec), end; !ec && it != end; it.increment(ec)) {
        ++left_count;
        const auto source = it->symlink_status(ec);
        if (ec) return false;
        const auto other = b / it->path().filename();
        const auto dest = fs::symlink_status(other, ec);
        if (ec || source.type() != dest.type()) return false;
        if (fs::is_directory(source)) {
            if (!same_card_entries(it->path(), other)) return false;
        } else if (!fs::is_regular_file(source) || !same_card_files(it->path(), other)) {
            return false;
        }
    }
    if (ec) return false;
    for (fs::directory_iterator it(b, ec), end; !ec && it != end; it.increment(ec)) ++right_count;
    return !ec && left_count == right_count;
}

bool same_card(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(a, ec)) || !fs::is_directory(fs::symlink_status(b, ec))) return false;
    uintmax_t left_bytes = 0, right_bytes = 0;
    return tree_bytes(a, left_bytes) && tree_bytes(b, right_bytes) && left_bytes == right_bytes && same_card_entries(a, b);
}

bool retain_backups(const fs::path& data, const fs::path& dir, std::string& error) {
    std::error_code ec;
    std::vector<fs::path> copies;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string why;
        if (backup_ok(data, it->path(), why)) copies.push_back(it->path());
    }
    if (ec) return fail(error, "cannot list the copies", ec);
    std::sort(copies.begin(), copies.end());
    // A final save during shutdown can rotate the history after the player
    // has selected a restore point. Keep that selection until it is consumed.
    fs::path selected, applying;
    std::string relative, ignored;
    bool missing = false;
    if (!read_restore_selection(data, data / kRequest, selected, relative, missing, ignored)) selected.clear();
    if (!read_restore_selection(data, data / kApplying, applying, relative, missing, ignored)) applying.clear();
    if (copies.size() <= kSaveBackupsKept) return error.clear(), true;
    const CardStage retired{reserve_card_stage(dir, error)};
    if (retired.root.empty()) return false;
    std::error_code first_error;
    // (Five copies alone can be one evening: a card gone wrong the day before was past getting back.)
    const auto day_of = [](const fs::path& copy) {
        int64_t at = 0;
        const std::string stamp = qilin::utf8_path(copy.filename());
        std::from_chars(stamp.data(), stamp.data() + std::min<size_t>(stamp.size(), 20), at);
        return at / 86'400'000'000;
    };
    std::vector<bool> last_of_day(copies.size());
    size_t days = 0;
    for (size_t i = copies.size() - kSaveBackupsKept; i > 0 && days < kSaveBackupDays; --i)
        if (day_of(copies[i - 1]) != day_of(copies[i])) last_of_day[i - 1] = true, ++days;
    for (size_t i = 0; i + kSaveBackupsKept < copies.size(); ++i) {
        if (last_of_day[i]) continue;
        const auto copy = copies[i].lexically_normal();
        if (copy == selected.lexically_normal() || copy == applying.lexically_normal()) continue;
        fs::rename(copies[i], retired.root / copies[i].filename(), ec);
        if (ec && !first_error) first_error = ec;
    }
    if (first_error) return fail(error, "cannot remove an old copy", first_error);
    error.clear();
    return true;
}

}  // namespace

bool backup_card(const fs::path& given, std::string& error) {
    const fs::path data = storage_folder(given);
    const std::lock_guard lock(history_mutex);
    fs::path snapshot;
    if (!snapshot_card(data, snapshot, error)) return false;
    if (!snapshot.empty() && !retain_backups(data, snapshot.parent_path(), error)) {
        qilin::rt::log("saves: %s", error.c_str());
        error.clear();
    }
    return true;
}

std::vector<SaveBackup> save_backups(const fs::path& given) {
    const fs::path data = storage_folder(given);
    const std::lock_guard lock(history_mutex);
    std::vector<SaveBackup> out;
    std::error_code ec;
    const fs::path dir = data / kHistory / kCard;
    if (!fs::is_directory(dir, ec)) return out;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string why;
        if (!backup_ok(data, it->path(), why)) continue;
        const std::string stamp = qilin::utf8_path(it->path().filename()).substr(0, 20);
        int64_t ticks = 0;
        const char* stamp_end = stamp.data() + stamp.size();
        const auto parsed = std::from_chars(stamp.data(), stamp_end, ticks);
        ticks = qilin::kept_at(it->path(), ticks);
        const char* when = "Unknown date";
        char formatted[40]{};
        if (parsed.ec == std::errc{} && parsed.ptr == stamp_end && ticks >= 0 && std::in_range<std::time_t>(ticks / 1000000)) {
            const auto seconds = static_cast<std::time_t>(ticks / 1000000);
            std::tm calendar{};
#if defined(_WIN32)
            const bool converted = localtime_s(&calendar, &seconds) == 0;
#else
            const bool converted = localtime_r(&seconds, &calendar) != nullptr;
#endif
            if (converted && std::strftime(formatted, sizeof formatted, "%Y-%m-%d %H:%M:%S", &calendar) != 0)
                when = formatted;
        }
        out.push_back({it->path(), std::string("Memory card / ") + when});
    }
    std::sort(out.begin(), out.end(), [](const SaveBackup& a, const SaveBackup& b) { return a.dir.filename() > b.dir.filename(); });
    // Separate choices that have the same local time, including unknown dates.
    struct Position {
        size_t total = 0;
        size_t newest_first = 0;
    };
    std::map<std::string, Position> labels;
    for (const auto& backup : out) ++labels[backup.label].total;
    for (auto& backup : out) {
        auto& position = labels.at(backup.label);
        if (position.total > 1) {
            backup.label += " (" + std::to_string(++position.newest_first) + " of " +
                            std::to_string(position.total) + ")";
        }
    }
    return out;
}

bool request_save_restore(const fs::path& given, const fs::path& backup, std::string& error) {
    const fs::path data = storage_folder(given);
    const std::lock_guard lock(history_mutex);
    if (!backup_ok(data, backup, error)) return false;
    const fs::path request = data / kRequest;
    const std::string selection = std::string(kCard) + "/" + qilin::utf8_path(backup.filename()) + "\n";
    if (!qilin::host::atomic_write(request, selection)) return fail(error, "cannot write " + qilin::utf8_path(request));
    error.clear();
    return true;
}

bool save_restore_pending(const fs::path& given) {
    const fs::path data = storage_folder(given);
    std::error_code ec;
    return fs::is_regular_file(fs::symlink_status(data / kApplying, ec)) ||
           fs::is_regular_file(fs::symlink_status(data / kRequest, ec));
}

bool cancel_save_restore(const fs::path& given, std::string& error) {
    const fs::path data = storage_folder(given);
    const std::lock_guard lock(history_mutex);
    std::error_code ec;
    for (const char* name : {kApplying, kRequest}) {
        const auto request = data / name;
        const auto status = fs::symlink_status(request, ec);
        if (status.type() == fs::file_type::not_found) continue;
        if (ec || !fs::is_regular_file(status))
            return fail(error, "The restore request is not a regular file.", ec);
        RestorePreparation preparation;
        const auto card = card_folder_of(data);
        if (request.filename() == kApplying) {
            fs::path source;
            std::string relative;
            bool missing = false;
            if (!read_restore_selection(data, request, source, relative, missing, error, &preparation)) return false;
            if (!settle_swap(card, error)) return false;
        }
        fs::remove(request, ec);
        if (ec) return fail(error, "Cannot cancel the restore request", ec);
        if (!preparation.stage.empty()) {
            const CardStage cleanup{card.parent_path() / preparation.stage};
        }
        // (On to the queued request too: stopping at the one being applied left the other pending, and the player had
        // to cancel a second time.)
    }
    error.clear();
    return true;
}

bool apply_save_restore(const fs::path& given, std::string& error) {
    const fs::path data = storage_folder(given);
    const std::lock_guard lock(history_mutex);
    const fs::path card = card_folder_of(data);
    const auto aside = card.parent_path() / "card0.old";
    const auto request = data / kApplying;
    fs::path backup;
    std::string relative;
    bool missing = false;
    RestorePreparation preparation;
    if (!read_restore_selection(data, request, backup, relative, missing, error, &preparation)) return false;
    prune_card_stages(card.parent_path(), preparation.stage);

    if (preparation.stage.empty() && !settle_swap(card, error)) return false;  // Legacy swap or unprepared request.
    std::error_code ec;
    if (missing) {
        const auto queued = data / kRequest;
        if (!read_restore_selection(data, queued, backup, relative, missing, error)) return false;
        if (missing) {
            error.clear();
            return true;
        }
        if (!backup_ok(data, backup, error)) return false;
        rename_retrying(queued, request, ec);
        if (ec) return fail(error, "cannot claim the memory card restore request", ec);
    } else if (!backup_ok(data, backup, error, preparation.stage.empty())) {
        return false;
    }

    const auto finish = [&](const fs::path& stage) {
        // A confirmed replacement leaves the staged card absent. Keep that
        // proof until the request is gone, even if cleanup must wait a run.
        if (!settle_swap(card, error)) return false;
        // Clear the superseded request before discarding the in-progress proof.
        const auto queued = data / kRequest;
        const auto status = fs::symlink_status(queued, ec);
        if (status.type() != fs::file_type::not_found) {
            if (ec) return fail(error, "the card was restored, but the older request couldn't be inspected", ec);
            if (!fs::is_regular_file(status)) return fail(error, "the card was restored, but the older request isn't a regular file");
            fs::remove(queued, ec);
            if (ec) return fail(error, "the card was restored, but the older request couldn't be removed", ec);
        }
        fs::remove(request, ec);
        if (ec) return fail(error, "the card was restored, but the request couldn't be removed", ec);
        const CardStage cleanup{stage};
        qilin::rt::log("saves: the memory card restored from %s", relative.c_str());
        if (fs::is_directory(backup.parent_path(), ec) && !retain_backups(data, backup.parent_path(), error))
            qilin::rt::log("saves: %s", error.c_str());
        error.clear();
        return true;
    };

    if (preparation.stage.empty()) {
        const auto original = fs::symlink_status(card, ec);
        const bool absent = original.type() == fs::file_type::not_found;
        if (!absent && (ec || !fs::is_directory(original)))
            return fail(error, "the present memory card is not a directory", ec);
        if (!absent && same_card(backup, card)) return finish({});

        fs::create_directories(card.parent_path(), ec);
        if (ec) return fail(error, "cannot create the memory card directory", ec);
        CardStage fresh{reserve_card_stage(card.parent_path(), error)};
        if (fresh.root.empty()) return false;
        uintmax_t remaining = kCardBytes;
        if (!copy_tree(backup, fresh.root / kCard, remaining, error)) return false;
        if (!absent) {
            remaining = kCardBytes;
            if (!copy_tree(card, fresh.root / "before", remaining, error)) return false;
        }
        preparation.stage = qilin::utf8_path(fresh.root.filename());
        preparation.had_card = !absent;
        const std::string record = relative + "\nprepared " + preparation.stage + (absent ? " 0\n" : " 1\n");
        if (!qilin::host::atomic_write(request, record)) return fail(error, "cannot record the prepared memory card restore");
        fresh.root.clear();
    }

    const auto stage = card.parent_path() / preparation.stage;
    if (!fs::is_directory(fs::symlink_status(stage, ec)))
        return fail(error, "the prepared memory card staging directory is missing or invalid", ec);
    const auto staged = stage / kCard;
    const auto incoming = fs::symlink_status(staged, ec);
    if (incoming.type() == fs::file_type::not_found || ec == std::errc::no_such_file_or_directory) {
        const auto live = fs::symlink_status(card, ec);
        if (live.type() == fs::file_type::not_found && fs::is_directory(fs::symlink_status(aside, ec))) {
            if (!settle_swap(card, error)) return false;
            fs::remove(request, ec);
            if (ec) return fail(error, "the previous card was put back, but the restore request couldn't be removed", ec);
            const CardStage cleanup{stage};
            return fail(error, "the staged memory card was missing; the previous card was put back");
        }
        return finish(stage);
    }
    uintmax_t bytes = 0;
    if (ec || !fs::is_directory(incoming) || !tree_bytes(staged, bytes))
        return fail(error, "the staged copy is not a valid memory card", ec);

    const auto old = fs::symlink_status(aside, ec);
    const bool aside_exists = old.type() != fs::file_type::not_found;
    if (aside_exists && (ec || !fs::is_directory(old))) return fail(error, "invalid previous memory card directory", ec);
    const auto current = fs::symlink_status(card, ec);
    const bool live_exists = current.type() != fs::file_type::not_found;
    if (live_exists && (ec || !fs::is_directory(current))) return fail(error, "invalid live memory card directory", ec);

    if (preparation.had_card) {
        if ((aside_exists && live_exists) || !same_card(stage / "before", aside_exists ? aside : card))
            return fail(error, "the live memory card changed before the restore committed; cancel the restore to keep it");
    } else if (aside_exists || live_exists) {
        return fail(error, "a memory card appeared before the restore committed; cancel the restore to keep it");
    }

    fs::path snapshot;
    if (live_exists && !snapshot_card(data, snapshot, error)) return false;
    const auto discard_snapshot = [&] {
        if (!snapshot.empty()) {
            std::error_code ignored;
            fs::remove_all(snapshot, ignored);
        }
    };
    if (live_exists) {
        rename_retrying(card, aside, ec);
        if (ec) {
            discard_snapshot();
            return fail(error, "cannot move the present card aside", ec);
        }
    }
    rename_retrying(staged, card, ec);
    sync_folder(card.parent_path());
    if (ec) {
        const auto reason = ec;
        if (preparation.had_card) {
            rename_retrying(aside, card, ec);
            if (ec) return fail(error, "cannot restore or put back the previous card; it is still stored beside the live path", ec);
        }
        discard_snapshot();
        return fail(error, "cannot restore " + qilin::utf8_path(card), reason);
    }
    return finish(stage);
}

// ---- The restart

namespace {
std::vector<std::string> g_args;  // argv, argv[0] made absolute if it was a path
}

void set_command_line(int argc, char** argv) {
    g_args.assign(argv, argv + argc);
    // A relative path to the program would break if anything changed folder; a bare name is found on PATH again.
    if (!g_args.empty() && g_args[0].find_first_of("/\\") != std::string::npos)
        g_args[0] = qilin::utf8_path(fs::absolute(qilin::native_path(g_args[0])));
}

void restart_program([[maybe_unused]] const std::filesystem::path& data, std::string& error) {
    error.clear();
    std::fflush(nullptr);
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    const auto restart_failed = [&](const std::error_code& reason) {
        error = "The restore is queued. Close and reopen the game to apply it.";
        if (reason) error += " Automatic restart failed (" + reason.message() + ").";
    };
#endif
#if defined(QILIN_IOS)
    // An app can't start itself again: the restore is done when the player
    // opens it again (the request is written already).
    qilin::host::ios::tell("Tokyo Bus Guide", "The save is restored when the game starts again. It closes now: open it again from the Home Screen.");
    std::fflush(nullptr);
    log_program_end();
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
#elif defined(__ANDROID__)
    // Nor can an Android app start its process again: the program execvp found was the system's, the game vanished, and
    // the restore waited for a start by hand. The game's process ends, and the launcher, in its own process, sees this
    // file when it comes back in front and opens the game again. (The data folder is files/qilin/<game>.)
    if (std::FILE* f = qilin::open_file(data.parent_path().parent_path() / "restart-game", "w")) {
        std::fputs(qilin::utf8_path(data.filename()).c_str(), f);
        std::fclose(f);
    }
    std::fflush(nullptr);
    log_program_end();
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
#elif defined(_WIN32)
    // The command line exactly as this process got it: arguments with spaces
    // (disc folders often have them) stay quoted as the player quoted them.
    STARTUPINFOW si{};
    si.cb = sizeof si;
    // The same standard output and error (the launcher's run.log and run-errors.log): the game
    // started again wrote its messages nowhere.
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
    const bool pass_std = out && out != INVALID_HANDLE_VALUE && err && err != INVALID_HANDLE_VALUE;
    if (pass_std) {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = out, si.hStdError = err;
    }
    PROCESS_INFORMATION pi{};
    std::wstring executable(MAX_PATH, L'\0');
    for (;;) {
        const DWORD size = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (!size) {
            restart_failed({static_cast<int>(GetLastError()), std::system_category()});
            return;
        }
        if (size < executable.size()) {
            executable.resize(size);
            break;
        }
        executable.resize(executable.size() * 2);
    }
    std::wstring line = GetCommandLineW();
    if (!CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, pass_std ? TRUE : FALSE, 0, nullptr, nullptr, &si, &pi)) {
        restart_failed({static_cast<int>(GetLastError()), std::system_category()});
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    log_program_end();
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
#else
    if (g_args.empty()) {
        restart_failed({});
        return;
    }
    std::vector<char*> argv;
    for (std::string& a : g_args) argv.push_back(a.data());
    argv.push_back(nullptr);
    // Only the standard streams go on: the data folder's lock, the disc, the sound's and the
    // graphics' devices stayed open in the program started in this one's place.
    for (int fd = 3; fd < 1024; ++fd)
        if (const int flags = fcntl(fd, F_GETFD); flags >= 0) fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    execvp(argv[0], argv.data());  // returns only on failure
    restart_failed({errno, std::generic_category()});
#endif
}

}  // namespace tokyobus
