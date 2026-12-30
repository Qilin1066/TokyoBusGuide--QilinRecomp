// Where this port keeps what it writes (paths.hpp).
#include "qilin/host/paths.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#include "qilin/host/vulkan.hpp"
#if defined(_WIN32)
#include <optional>
#include <utility>
#include "qilin/host/file_store.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif
#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#endif

namespace qilin::host {

namespace {
std::string g_app = QILIN_APP;  // set_app_name's (before user_folder() is first asked)

// An environment variable as a path, empty if unset or empty. Read as UTF-16
// on Windows (a narrow getenv gives the ANSI code page, with '?' for what it
// lacks): a user name in any letters.
std::filesystem::path env_path(const char* name) {
#if defined(_WIN32)
    const std::wstring wide(name, name + std::strlen(name));  // (the names are ASCII)
    const wchar_t* value = _wgetenv(wide.c_str());
#else
    const char* value = std::getenv(name);
#endif
    return value && *value ? std::filesystem::path(value) : std::filesystem::path();
}

std::filesystem::path user_data_base() {
#if defined(_WIN32)
    return env_path("LOCALAPPDATA");
#elif defined(QILIN_IOS)
    // The app's Documents, which the Files app shows (UIFileSharingEnabled):
    // the player can copy saves and texture packs in and out.
    return ios::documents();
#elif defined(__APPLE__)
    if (const auto home = env_path("HOME"); !home.empty()) return home / "Library" / "Application Support";
    return {};
#else
    if (auto data = env_path("XDG_DATA_HOME"); data.is_absolute()) return data;
    if (const auto home = env_path("HOME"); !home.empty()) return home / ".local" / "share";
    return {};
#endif
}

// For messages: UTF-8 everywhere (path::string() is the ANSI code page on
// Windows, which can't spell every user name).
std::string utf8(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

std::filesystem::path per_user_folder() {
    const std::filesystem::path base = user_data_base();
    // (Naming only what this system looks at.)
#if defined(_WIN32)
    constexpr const char* looked_at = "no LOCALAPPDATA";
#elif defined(QILIN_IOS)
    constexpr const char* looked_at = "the app has no Documents folder";
#elif defined(__APPLE__)
    constexpr const char* looked_at = "no HOME";
#else
    constexpr const char* looked_at = "no XDG_DATA_HOME or HOME";
#endif
    if (base.empty()) die("can't find a folder for saves: %s (or set %s or QILIN_SAVE_DIR)", looked_at, save_dir_variable().c_str());
    return base / "qilin" / g_app;
}

#if defined(_WIN32)
std::filesystem::path executable_folder() {
    std::wstring name(512, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
        if (!n) die("can't find the executable's folder for saves");
        if (n < name.size()) {
            name.resize(n);
            break;
        }
        name.resize(name.size() * 2);
    }
    return std::filesystem::path(name).parent_path();
}

// A key of the launcher's kit files (its ADOPTING.md, "kit/game.txt"):
// name=value lines, spaces around '=' allowed, '#' starting a comment line,
// the last line with the key the one that counts. Nothing if the file or the
// key isn't there.
std::optional<std::string> kit_value(const std::filesystem::path& file, std::string_view key) {
    std::string bytes;
    bool missing = false;
    if (!read_file(file, bytes, &missing, 1u << 20)) {
        if (missing) return std::nullopt;
        die("%s can't be read, or is over 1 MiB", utf8(file).c_str());
    }
    std::string_view text = bytes;
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    const auto trim = [](std::string_view s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
        return s;
    };
    std::optional<std::string> value;
    while (!text.empty()) {
        const auto newline = text.find('\n');
        const auto l = trim(text.substr(0, newline));
        text = newline == text.npos ? std::string_view{} : text.substr(newline + 1);
        const size_t eq = l.find('=');
        if (l.empty() || l.front() == '#' || eq == l.npos || trim(l.substr(0, eq)) != key) continue;
        value = std::string(trim(l.substr(eq + 1)));
    }
    return value;
}

bool same_component(const std::filesystem::path& left, const std::filesystem::path& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// Windows: the per-user folder (%LOCALAPPDATA%\qilin\<app>), or data\<app>
// beside the download, as the launcher's kit says (game.txt's data_folder,
// which games\<app>.txt can override). The launcher passes the folder in
// QILIN_SAVE_DIR; this is for the game's program started by itself, from the
// kit's work\ (one game) or work\<app>\ (a download of several games).
// Outside a kit (a development build), data\<app> beside the program where
// the build asks for it (QILIN_DATA_BESIDE), the per-user folder otherwise.
std::filesystem::path windows_data_folder() {
    const std::filesystem::path folder = executable_folder();
    const std::filesystem::path work = same_component(folder.filename(), g_app) ? folder.parent_path() : folder;
    const std::filesystem::path top = work.parent_path(), kit = top / "kit";
    std::error_code ec;
    if (same_component(work.filename(), L"work") && std::filesystem::is_regular_file(kit / "game.txt", ec)) {
        auto where = kit_value(kit / "game.txt", "data_folder");
        if (auto own = kit_value(kit / "games" / (g_app + ".txt"), "data_folder")) where = std::move(own);
        if (!where || *where == "user") return per_user_folder();
        if (*where == "beside") return top / "data" / g_app;
        die("%s says data_folder = %s (user or beside)", utf8(kit / "game.txt").c_str(), where->c_str());
    }
#if defined(QILIN_DATA_BESIDE)
    return folder / "data" / g_app;
#else
    return per_user_folder();
#endif
}
#endif

}  // namespace

void set_app_name(const char* name) {
    if (name && *name) g_app = name;
}

std::string save_dir_variable() {
    std::string name = QILIN_APP;
    for (char& c : name) c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    return name + "_SAVE_DIR";
}

std::filesystem::path long_folder(const std::filesystem::path& folder) {
#if defined(_WIN32)
    const std::wstring text = folder.lexically_normal().make_preferred().native();
    if (text.size() < 160 || !folder.is_absolute() || text.starts_with(L"\\\\?\\") || text.starts_with(L"\\\\.\\")) return folder;
    if (text.starts_with(L"\\\\")) return std::filesystem::path(L"\\\\?\\UNC" + text.substr(1));
    return std::filesystem::path(L"\\\\?\\" + text);
#else
    return folder;
#endif
}

std::filesystem::path user_folder() {
    static const std::filesystem::path folder = [] {
        std::filesystem::path p;
        std::error_code ec;
        if (auto own = env_path(save_dir_variable().c_str()); !own.empty()) p = std::move(own);
        else if (auto launcher = env_path("QILIN_SAVE_DIR"); !launcher.empty()) p = std::move(launcher);
        else {
#if defined(_WIN32)
            p = windows_data_folder();
#else
            p = per_user_folder();
#endif
        }
        if (!p.is_absolute()) {
            const auto absolute = std::filesystem::absolute(p, ec);
            if (ec) die("can't resolve %s: %s", utf8(p).c_str(), ec.message().c_str());
            p = absolute;
        }
        p = long_folder(p);
        std::filesystem::create_directories(p, ec);
        if (ec) die("can't create %s: %s", utf8(p).c_str(), ec.message().c_str());
        return p;
    }();
    return folder;
}

namespace {
std::mutex g_lock_mutex;
enum class LockAttempt { acquired, busy, unavailable };
#if defined(_WIN32)
HANDLE g_lock = INVALID_HANDLE_VALUE;  // <QILIN_APP>.lock, opened unshared
#else
int g_lock = -1;  // <QILIN_APP>.lock, under flock
#endif

LockAttempt attempt_lock(const std::filesystem::path& path) {
    const std::lock_guard lock(g_lock_mutex);
#if defined(_WIN32)
    if (g_lock != INVALID_HANDLE_VALUE) return LockAttempt::busy;
    // No sharing: another process can't open the file while this handle lives.
    // Deleted when the handle closes (on unlock, or by Windows when the process ends, however it ends), so
    // no .lock is left in the folder after the game for a player to take as a sign it didn't close properly.
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        g_lock = h;
        return LockAttempt::acquired;
    }
    const DWORD error = GetLastError();
    // (ERROR_DELETE_PENDING: the last copy's .lock, still held open by another program, an
    // antivirus, as it closed. Busy and asked again, not run unlocked beside the next copy.)
    if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION || error == ERROR_DELETE_PENDING) return LockAttempt::busy;
    std::fprintf(stderr, QILIN_APP ": %s can't be opened (error %lu): another copy of the game on this folder won't be noticed\n",
                 utf8(path).c_str(), static_cast<unsigned long>(error));
#else
    if (g_lock >= 0) return LockAttempt::busy;
    int fd;
    do { fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644); } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        std::fprintf(stderr, QILIN_APP ": %s can't be opened (%s): another copy of the game on this folder won't be noticed\n",
                     path.c_str(), std::strerror(errno));
        return LockAttempt::unavailable;
    }
    int result;
    do { result = flock(fd, LOCK_EX | LOCK_NB); } while (result != 0 && errno == EINTR);
    if (result == 0) {
        g_lock = fd;
        return LockAttempt::acquired;
    }
    const int error = errno;
    close(fd);
    if (error == EWOULDBLOCK || error == EAGAIN) return LockAttempt::busy;
    std::fprintf(stderr, QILIN_APP ": %s can't be locked (%s): another copy of the game on this folder won't be noticed\n",
                 path.c_str(), std::strerror(error));
#endif
    return LockAttempt::unavailable;
}
}  // namespace

bool lock_user_folder(unsigned wait_ms) {
    const auto path = user_folder() / (QILIN_APP ".lock");
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;) {
        if (attempt_lock(path) != LockAttempt::busy) return true;
        const auto now = std::chrono::steady_clock::now();
        if (now >= until) return false;
        std::this_thread::sleep_until(std::min(until, now + std::chrono::milliseconds(50)));
    }
}

void unlock_user_folder() {
    const std::lock_guard lock(g_lock_mutex);
#if defined(_WIN32)
    if (g_lock != INVALID_HANDLE_VALUE) CloseHandle(g_lock), g_lock = INVALID_HANDLE_VALUE;
#else
    if (g_lock >= 0) close(g_lock), g_lock = -1;
#endif
}

}  // namespace qilin::host
