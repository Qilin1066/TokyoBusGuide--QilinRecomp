// The saves' history and the restart (save_history.hpp).
#include "save_history.hpp"

#include <utility>
#include <cstdint>
#include <charconv>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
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
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "qilin/host/file_store.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus {
namespace fs = std::filesystem;

namespace {

constexpr const char* kHistory = "save-backups";
constexpr const char* kCard = "card0";
constexpr const char* kRequest = "restore-save.txt";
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

// One file copied and flushed to the disk, its modification time kept (the card's dates are its files').
bool copy_file_flushed(const fs::path& from, const fs::path& to, std::string& error) {
    std::FILE* in = qilin::open_file(from, "rb");
    if (!in) return fail(error, "cannot read " + qilin::utf8_path(from));
    std::FILE* out = qilin::open_file(to, "wb");
    if (!out) {
        std::fclose(in);
        return fail(error, "cannot write " + qilin::utf8_path(to));
    }
    char buffer[1 << 15];
    bool ok = true;
    for (size_t n; ok && (n = std::fread(buffer, 1, sizeof buffer, in)) > 0;) ok = std::fwrite(buffer, 1, n, out) == n;
    ok = ok && !std::ferror(in) && std::fflush(out) == 0;
#if defined(_WIN32)
    ok = ok && _commit(_fileno(out)) == 0;
#else
    ok = ok && fsync(fileno(out)) == 0;
#endif
    std::fclose(in);
    ok = std::fclose(out) == 0 && ok;
    if (!ok) return fail(error, "cannot copy " + qilin::utf8_path(from) + " and flush it");
    std::error_code ec;
    fs::last_write_time(to, fs::last_write_time(from, ec), ec);
    return true;
}

// A folder tree copied (folders and plain files only: a link is refused), into `to`, which mustn't exist.
bool copy_tree(const fs::path& from, const fs::path& to, std::string& error) {
    std::error_code ec;
    fs::create_directory(to, ec);
    if (ec) return fail(error, "cannot make " + qilin::utf8_path(to), ec);
    for (fs::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) return fail(error, "cannot inspect " + qilin::utf8_path(it->path()), ec);
        const fs::path target = to / it->path().filename();
        if (fs::is_directory(status)) {
            if (!copy_tree(it->path(), target, error)) return false;
        } else if (fs::is_regular_file(status)) {
            if (!copy_file_flushed(it->path(), target, error)) return false;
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
        if (fs::is_regular_file(status)) bytes += it->file_size(ec);
        else if (!fs::is_directory(status)) return false;
        if (ec) return false;
    }
    return !ec;
}

// A copy in the history: save-backups/card0/<time>-<sequence>, a folder of folders and files no larger than a card,
// reached through no link.
bool backup_ok(const fs::path& data, const fs::path& backup, std::string& error) {
    const fs::path history = data / kHistory;
    const fs::path relative = backup.lexically_normal().lexically_relative(history.lexically_normal());
    const std::vector<fs::path> parts(relative.begin(), relative.end());
    if (parts.size() != 2 || parts[0] != kCard || !copy_name(qilin::utf8_path(parts[1])))
        return fail(error, "not a copy in the saves' history");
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

// A crash in the middle of a restore's swap (the card moved aside, the copy not yet in its place) undone; one after
// it (both there) finished.
void settle_swap(const fs::path& card) {
    fs::path aside = card;
    aside += ".old";
    std::error_code ec;
    if (!fs::exists(aside, ec)) return;
    if (fs::exists(card, ec)) {
        fs::remove_all(aside, ec);
    } else {
        rename_retrying(aside, card, ec);
        qilin::rt::log("saves: a restore cut short was undone (%s)", ec ? ec.message().c_str() : "the card put back");
    }
}

}  // namespace

fs::path card_folder_of(const fs::path& data) { return data / "memcards" / kCard; }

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
    const fs::path history = data / kHistory, dir = history / kCard;
    for (const fs::path& p : {history, dir}) {
        const auto entry = fs::symlink_status(p, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) return fail(error, "cannot inspect the saves' history", ec);
        if (!ec && fs::is_symlink(entry)) return fail(error, "a link in the saves' history");
    }
    fs::create_directories(dir, ec);
    if (ec) return fail(error, "cannot make the saves' history", ec);
    // Copies cut short by a crash (their temporary names) go.
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".tmp" && copy_name(qilin::utf8_path(it->path().stem()))) {
            std::error_code ignored;
            fs::remove_all(it->path(), ignored);
        }
    if (ec) return fail(error, "cannot list the saves' history", ec);
    const auto ticks = std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    fs::path destination;
    for (unsigned sequence = 0;; ++sequence) {
        char name[40];
        std::snprintf(name, sizeof name, "%020lld-%06u", static_cast<long long>(ticks), sequence);
        destination = dir / name;
        const bool exists = fs::exists(destination, ec);
        if (ec) return fail(error, "cannot inspect a copy's name", ec);
        if (!exists) break;
    }
    fs::path temporary = destination;
    temporary += ".tmp";
    if (!copy_tree(card, temporary, error)) {
        fs::remove_all(temporary, ec);
        return false;
    }
    fs::rename(temporary, destination, ec);
    if (ec) {
        const auto reason = ec;
        fs::remove_all(temporary, ec);
        return fail(error, "cannot keep the card's copy", reason);
    }
    snapshot = std::move(destination);
    error.clear();
    return true;
}

bool read_restore_selection(const fs::path& data, const fs::path& request, fs::path& backup,
                            std::string& relative, bool& missing, std::string& error) {
    if (!qilin::host::read_file(request, relative, &missing, 1024))
        return missing ? true : fail(error, "cannot read the restore request (at most 1024 bytes)");
    if (relative.starts_with("\xEF\xBB\xBF")) relative.erase(0, 3);
    if (relative.ends_with('\n')) relative.pop_back();
    if (relative.ends_with('\r')) relative.pop_back();
    if (relative.empty() || relative.find_first_of("\r\n") != std::string::npos || relative.find('\0') != std::string::npos)
        return fail(error, "the restore request isn't one line");
    try {
        backup = data / kHistory / qilin::native_path(relative);
    } catch (const std::system_error& e) {
        return fail(error, "cannot decode the restore request path", e.code());
    }
    return true;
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
    fs::path selected;
    std::string relative, ignored;
    bool missing = false;
    if (!read_restore_selection(data, data / kRequest, selected, relative, missing, ignored))
        selected.clear();
    for (size_t i = 0; i + kSaveBackupsKept < copies.size(); ++i) {
        if (!selected.empty() && copies[i].lexically_normal() == selected.lexically_normal()) continue;
        fs::remove_all(copies[i], ec);
        if (ec) return fail(error, "cannot remove an old copy", ec);
    }
    error.clear();
    return true;
}

}  // namespace

bool backup_card(const fs::path& data, std::string& error) {
    const std::lock_guard lock(history_mutex);
    fs::path snapshot;
    return snapshot_card(data, snapshot, error) && (snapshot.empty() || retain_backups(data, snapshot.parent_path(), error));
}

std::vector<SaveBackup> save_backups(const fs::path& data) {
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
    return out;
}

bool request_save_restore(const fs::path& data, const fs::path& backup, std::string& error) {
    const std::lock_guard lock(history_mutex);
    if (!backup_ok(data, backup, error)) return false;
    const fs::path request = data / kRequest;
    const std::string selection = std::string(kCard) + "/" + qilin::utf8_path(backup.filename()) + "\n";
    if (!qilin::host::atomic_write(request, selection)) return fail(error, "cannot write " + qilin::utf8_path(request));
    error.clear();
    return true;
}

bool save_restore_pending(const fs::path& data) {
    std::error_code ec;
    return fs::is_regular_file(fs::symlink_status(data / kRequest, ec));
}

bool cancel_save_restore(const fs::path& data, std::string& error) {
    const std::lock_guard lock(history_mutex);
    const auto request = data / kRequest;
    std::error_code ec;
    const auto status = fs::symlink_status(request, ec);
    if (status.type() != fs::file_type::not_found) {
        if (ec) return fail(error, "Cannot inspect the restore request", ec);
        if (!fs::is_regular_file(status)) return fail(error, "The restore request is not a regular file.");
        fs::remove(request, ec);
        if (ec) return fail(error, "Cannot cancel the restore request", ec);
    }
    error.clear();
    return true;
}

bool apply_save_restore(const fs::path& data, std::string& error) {
    const std::lock_guard lock(history_mutex);
    const fs::path card = card_folder_of(data);
    settle_swap(card);
    const fs::path request = data / kRequest;
    std::error_code ec;
    fs::path backup;
    std::string relative;
    bool missing = false;
    if (!read_restore_selection(data, request, backup, relative, missing, error)) return false;
    if (missing) {
        error.clear();
        return true;
    }
    if (!backup_ok(data, backup, error)) return false;
    // Keep the requested backup until the live card has been replaced. It may be the oldest in the history.
    fs::path staged = card, aside = card;
    staged += ".restore.tmp";
    aside += ".old";
    fs::remove_all(staged, ec);
    fs::create_directories(card.parent_path(), ec);
    if (!copy_tree(backup, staged, error)) {
        fs::remove_all(staged, ec);
        return false;
    }
    uintmax_t staged_bytes = 0;
    if (!tree_bytes(staged, staged_bytes) || staged_bytes > kCardBytes) {
        fs::remove_all(staged, ec);
        return fail(error, "the staged copy is not a valid memory card");
    }
    fs::path snapshot;
    if (!snapshot_card(data, snapshot, error)) {
        fs::remove_all(staged, ec);
        return false;
    }
    const auto discard_staged = [&] {
        std::error_code ignored;
        fs::remove_all(staged, ignored);
        if (!snapshot.empty()) fs::remove_all(snapshot, ignored);
    };
    const bool had_card = fs::exists(card, ec);
    if (ec) {
        discard_staged();
        return fail(error, "cannot inspect the present card", ec);
    }
    if (had_card) {
        rename_retrying(card, aside, ec);
        if (ec) {
            discard_staged();
            return fail(error, "cannot move the present card aside", ec);
        }
    }
    rename_retrying(staged, card, ec);
    if (ec) {
        const auto reason = ec;
        if (had_card) rename_retrying(aside, card, ec);
        discard_staged();
        return fail(error, "cannot restore " + qilin::utf8_path(card), reason);
    }
    fs::remove_all(aside, ec);
    fs::remove(request, ec);
    if (ec) return fail(error, "the card was restored, but the request couldn't be removed", ec);
    qilin::rt::log("saves: the memory card restored from %s", relative.c_str());
    if (!retain_backups(data, backup.parent_path(), error)) {
        error = "the card was restored, but " + error;
        return false;
    }
    error.clear();
    return true;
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

void restart_program() {
    std::fflush(nullptr);
#if defined(_WIN32)
    // The command line exactly as this process got it: arguments with spaces (disc folders often have them) stay
    // quoted as the player quoted them.
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::wstring executable(MAX_PATH, L'\0');
    for (;;) {
        const DWORD size = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (!size) qilin::rt::fatal("restart: cannot find the running program (error %lu)", GetLastError());
        if (size < executable.size()) {
            executable.resize(size);
            break;
        }
        executable.resize(executable.size() * 2);
    }
    std::wstring line = GetCommandLineW();
    if (!CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        qilin::rt::fatal("restart: cannot start the program again (error %lu)", GetLastError());
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
#else
    if (g_args.empty()) qilin::rt::fatal("restart: the command line wasn't recorded");
    std::vector<char*> argv;
    for (std::string& a : g_args) argv.push_back(a.data());
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());  // returns only on failure (the data folder's lock is closed on exec)
    qilin::rt::fatal("restart: cannot start %s again", argv[0]);
#endif
}

}  // namespace tokyobus
