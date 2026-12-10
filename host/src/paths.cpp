// Where this port keeps what it writes (paths.hpp).
#include "qilin/host/paths.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#include <fstream>
#include <optional>
#include <sstream>
#include <string_view>
#include <utility>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include "qilin/host/vulkan.hpp"
#include "qilin/path.hpp"

namespace qilin::host {

namespace {
std::string g_app = "tokyobus";  // set_app_name's (before user_folder() is first asked)
// (The environment read as UTF-16 on Windows, qilin::env_path: a user name in any letters.)
std::filesystem::path user_data_base() {
#if defined(_WIN32)
    return env_path("LOCALAPPDATA");
#elif defined(QILIN_IOS)
    // The app's Documents, which the Files app shows (UIFileSharingEnabled): the player can copy saves in and out.
    if (const auto home = env_path("HOME"); !home.empty()) return home / "Documents";
#elif defined(__APPLE__)
    if (const auto home = env_path("HOME"); !home.empty()) return home / "Library" / "Application Support";
#else
    if (auto data = env_path("XDG_DATA_HOME"); !data.empty()) return data;
    if (const auto home = env_path("HOME"); !home.empty()) return home / ".local" / "share";
#endif
#if !defined(_WIN32)
    return {};
#endif
}

std::filesystem::path per_user_folder() {
    const std::filesystem::path base = user_data_base();
    // (Naming only what this system looks at.)
#if defined(_WIN32)
    constexpr const char* looked_at = "no LOCALAPPDATA";
#elif defined(__APPLE__)
    constexpr const char* looked_at = "no HOME";
#else
    constexpr const char* looked_at = "no XDG_DATA_HOME or HOME";
#endif
    if (base.empty()) die("can't find a folder for saves: %s (or set TOKYOBUS_SAVE_DIR)", looked_at);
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

// A key of the launcher's kit files (its ADOPTING.md, "kit/game.txt"): name=value lines, spaces around '=' allowed,
// '#' starting a comment line, the last line with the key the one that counts. Nothing if the file or the key isn't
// there.
std::optional<std::string> kit_value(const std::filesystem::path& file, std::string_view key) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return std::nullopt;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec || size > (1u << 20)) die("%s can't be read, or is over 1 MiB", utf8_path(file).c_str());
    std::ifstream in(file, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    if (!in) die("%s can't be read", utf8_path(file).c_str());
    const auto trim = [](std::string_view v) {
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) v.remove_suffix(1);
        return v;
    };
    std::optional<std::string> value;
    for (std::string line; std::getline(text, line);) {
        const std::string_view l = trim(line);
        const size_t eq = l.find('=');
        if (l.empty() || l.front() == '#' || eq == l.npos || trim(l.substr(0, eq)) != key) continue;
        value = std::string(trim(l.substr(eq + 1)));
    }
    return value;
}

// Windows: the per-user folder (%LOCALAPPDATA%\qilin\<game>), or data\<game> beside the download, as the launcher's
// kit says (game.txt's data_folder, which games\<game>.txt can override). The launcher passes the folder in
// QILIN_SAVE_DIR; this is for the game's program started by itself, from the kit's work\<game>\ (this download carries
// both games, tokyobus1 and tokyobus2) or work\. Outside a kit (a development build), data\<game> beside the program
// where the build asks for it (QILIN_DATA_BESIDE), the per-user folder otherwise.
std::filesystem::path windows_data_folder() {
    const std::filesystem::path folder = executable_folder();
    const std::filesystem::path work = folder.filename() == g_app ? folder.parent_path() : folder;
    const std::filesystem::path top = work.parent_path(), kit = top / "kit";
    std::error_code ec;
    if (work.filename() == "work" && std::filesystem::is_regular_file(kit / "game.txt", ec)) {
        auto where = kit_value(kit / "game.txt", "data_folder");
        if (auto own = kit_value(kit / "games" / (g_app + ".txt"), "data_folder")) where = std::move(own);
        if (!where || *where == "user") return per_user_folder();
        if (*where == "beside") return top / "data" / g_app;
        die("%s says data_folder = %s (user or beside)", utf8_path(kit / "game.txt").c_str(), where->c_str());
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

std::filesystem::path user_folder() {
    static const std::filesystem::path folder = [] {
        std::filesystem::path p;
        std::error_code ec;
        // TOKYOBUS_SAVE_DIR, or QILIN_SAVE_DIR (the launcher's, with data_folder = beside), else (Windows) where the
        // kit's data_folder says, else the per-user folder.
        if (const auto env = env_path("TOKYOBUS_SAVE_DIR"); !env.empty()) {
            p = env;
        } else if (const auto launcher = env_path("QILIN_SAVE_DIR"); !launcher.empty()) {
            p = launcher;
        } else {
#if defined(_WIN32)
            p = windows_data_folder();
#else
            p = per_user_folder();
#endif
        }
        std::filesystem::create_directories(p, ec);
        if (ec) die("can't create %s: %s", utf8_path(p).c_str(), ec.message().c_str());
        return p;
    }();
    return folder;
}

namespace {
#if defined(_WIN32)
HANDLE g_lock = INVALID_HANDLE_VALUE;  // tokyobus.lock, opened unshared
#else
int g_lock = -1;  // tokyobus.lock, under flock
#endif
}  // namespace

bool lock_user_folder(unsigned wait_ms) {
    const std::filesystem::path path = user_folder() / "tokyobus.lock";
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;) {
#if defined(_WIN32)
        // No sharing: a second open fails with a sharing violation while this handle lives.
        const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            g_lock = h;
            return true;
        }
        const DWORD error = GetLastError();
        if (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) {
            std::fprintf(stderr, "tokyobus: %s can't be opened (error %lu): another copy of the game on this folder won't be noticed\n",
                         utf8_path(path).c_str(), static_cast<unsigned long>(error));
            return true;
        }
#else
        const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) {
            std::fprintf(stderr, "tokyobus: %s can't be opened (%s): another copy of the game on this folder won't be noticed\n",
                         path.c_str(), std::strerror(errno));
            return true;
        }
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            g_lock = fd;
            return true;
        }
        const int error = errno;
        close(fd);
        if (error != EWOULDBLOCK) {
            std::fprintf(stderr, "tokyobus: %s can't be locked (%s): another copy of the game on this folder won't be noticed\n",
                         path.c_str(), std::strerror(error));
            return true;
        }
#endif
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

void unlock_user_folder() {
#if defined(_WIN32)
    if (g_lock != INVALID_HANDLE_VALUE) CloseHandle(g_lock), g_lock = INVALID_HANDLE_VALUE;
#else
    if (g_lock >= 0) close(g_lock), g_lock = -1;
#endif
}

}  // namespace qilin::host
