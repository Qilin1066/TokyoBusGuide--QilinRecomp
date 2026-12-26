#include "qilin/host/cache_file.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <process.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#endif

namespace qilin::host::cache_file {

namespace {
#if !defined(_WIN32)
bool sync_descriptor(int fd) {
    int result;
    do {
        result = fsync(fd);
    } while (result == -1 && errno == EINTR);
    return result == 0;
}
#endif

bool valid_path(const std::filesystem::path& path) {
    return !path.empty() && path.native().find(std::filesystem::path::value_type{}) == std::filesystem::path::string_type::npos;
}

// Whether a file's name is one replace() gives a temporary: ".qilin.tmp.cache.<process>.<number>".
// (Compared as the system has it: u8string() throws at half a UTF-16 pair, which Windows allows in a name.)
bool is_temporary_name(std::basic_string_view<std::filesystem::path::value_type> name) {
    const std::filesystem::path begins(".qilin.tmp.cache.");
    const std::basic_string_view<std::filesystem::path::value_type> prefix = begins.native();
    if (!name.starts_with(prefix)) return false;
    name.remove_prefix(prefix.size());
    const size_t dot = name.find('.');
    if (dot == 0 || dot == name.npos || dot + 1 == name.size()) return false;
    for (size_t k = 0; k < name.size(); ++k)
        if (k != dot && (name[k] < '0' || name[k] > '9')) return false;
    return true;
}

// Whether the process of that number runs still (or another has its number now).
bool process_running(unsigned long id) {
#ifdef _WIN32
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (!process) return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    const bool runs = !GetExitCodeProcess(process, &code) || code == STILL_ACTIVE;
    CloseHandle(process);
    return runs;
#else
    return kill(static_cast<pid_t>(id), 0) == 0 || errno == EPERM;
#endif
}

// The process that wrote a cache's temporary as the versions before 14 December 2026 named it,
// "pipelines<...>.tmp.<process>.<number>", or 0: another file. (Compared as the system has the name:
// u8string() throws at half a UTF-16 pair, which Windows allows in one.)
unsigned long old_temporary(const std::filesystem::path& path) {
    const std::filesystem::path file = path.filename(), begins("pipelines"), mark(".tmp.");
    const auto& name = file.native();
    const size_t at = name.find(mark.native());
    if (!name.starts_with(begins.native()) || at == name.npos) return 0;
    size_t k = at + mark.native().size();
    unsigned long process = 0;
    const size_t first = k;
    for (; k < name.size() && name[k] >= '0' && name[k] <= '9'; ++k) {
        if (k - first == 9) return 0;  // (no process's number)
        process = process * 10 + static_cast<unsigned long>(name[k] - '0');
    }
    if (k == name.size() || name[k] != '.' || ++k == name.size()) return 0;
    for (; k < name.size(); ++k)
        if (name[k] < '0' || name[k] > '9') return 0;
    return process;
}

// Those of programs that ended while they wrote one: nothing has taken them away since the name changed
// (249 MB of them were found in one data folder). Once a day old, and that program not running.
void remove_old_temporaries(const std::filesystem::path& folder) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    for (fs::directory_iterator it(folder.empty() ? fs::path(".") : folder, ec), end; !ec && it != end; it.increment(ec)) {
        const unsigned long process = old_temporary(it->path());
        std::error_code each;
        if (!process || !fs::is_regular_file(it->symlink_status(each)) || each) continue;
        const auto written = fs::last_write_time(it->path(), each);
        if (!each && now - written > std::chrono::hours(24) && !process_running(process)) fs::remove(it->path(), each);
    }
}

// The temporaries a crash or a power cut left beside `path` (a pipeline cache's can be tens of
// megabytes, and nothing else ever took them away): removed once they are ten minutes old, so a
// second copy of the game writing one now keeps its own.
void remove_stale_temporaries(const std::filesystem::path& path) {
    remove_old_temporaries(path.parent_path());
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path folder = path.has_parent_path() ? path.parent_path() : fs::path(".");
    const auto now = fs::file_time_type::clock::now();
    std::vector<fs::path> stale;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (!is_temporary_name(it->path().filename().native())) continue;
        std::error_code status;
        const auto written = fs::last_write_time(it->path(), status);
        // (Not what a link of that name leads to.)
        if (!status && fs::is_regular_file(it->symlink_status(status)) && now - written > std::chrono::minutes(10)) stale.push_back(it->path());
    }
    for (const fs::path& file : stale) fs::remove(file, ec);
}

// Road Rage's checked replacement: a unique sibling temporary, synced and
// closed before replacing the last complete cache. No game data belongs here.
std::atomic<unsigned> serial{0};
template <typename Write>
bool replace(const std::filesystem::path& path, Write write_contents) {
    if (!valid_path(path)) return false;
    remove_stale_temporaries(path);
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(getpid());
#endif
    std::filesystem::path temporary;
    std::FILE* file = nullptr;
    for (unsigned attempt = 0; attempt < 32 && !file; ++attempt) {
        temporary = path.parent_path() / (".qilin.tmp.cache." + std::to_string(pid) + "." + std::to_string(serial.fetch_add(1)));
#ifdef _WIN32
        file = _wfopen(temporary.c_str(), L"wbx");
#else
        file = std::fopen(temporary.c_str(), "wbx");
#endif
        if (!file && errno != EEXIST) break;
    }
    if (!file) return false;
    bool ok = write_contents(file) && std::fflush(file) == 0;
#ifdef _WIN32
    if (ok) ok = _commit(_fileno(file)) == 0;
#else
    if (ok) ok = sync_descriptor(fileno(file));
#endif
    if (std::fclose(file) != 0) ok = false;
    if (ok) {
#ifdef _WIN32
        // A replacement fails for a moment with ACCESS_DENIED or SHARING_VIOLATION while the file it
        // replaces is held: by another writer's rename to the same name (two at once fail this way on
        // some volumes every time), a virus scanner or the search indexer reading the new file. Tried
        // again for up to a second, not for a folder in its place. (One such moment failed the write.)
        // A read-only cache (a data folder copied from a disc or an archive) is replaced too, as elsewhere.
        DWORD cleared = 0;
        for (int tries = 0;; ++tries) {
            ok = MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
            if (ok || tries == 100) break;
            const DWORD error = GetLastError();
            const DWORD attributes = GetFileAttributesW(path.c_str());
            if (!cleared && error == ERROR_ACCESS_DENIED && attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_READONLY) && !(attributes & FILE_ATTRIBUTE_DIRECTORY) &&
                SetFileAttributesW(path.c_str(), attributes & ~DWORD{FILE_ATTRIBUTE_READONLY})) {
                cleared = attributes;
                continue;
            }
            if ((error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) ||
                (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)))
                break;
            Sleep(10);
        }
        if (!ok && cleared) (void)SetFileAttributesW(path.c_str(), cleared);
#else
        std::error_code ec;
        std::filesystem::rename(temporary, path, ec);
        ok = !ec;
        if (ok) {
            const auto parent = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
            const int directory = open(parent.c_str(), O_RDONLY | O_DIRECTORY);
            if (directory >= 0) { (void)sync_descriptor(directory); close(directory); }
        }
#endif
    }
    if (!ok) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
    }
    return ok;
}

bool put(std::FILE* file, std::string_view bytes) {
    return bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
}
}  // namespace

bool write(const std::filesystem::path& path, std::string_view bytes) {
    return write(path, {}, bytes);
}

bool write(const std::filesystem::path& path, std::string_view header, std::string_view bytes) {
    return replace(path, [&](std::FILE* file) { return put(file, header) && put(file, bytes); });
}

// Keep a key journal whole on failure, so the producer can retry every byte
// without appending a duplicate prefix or a second header after a short write.
// The renderer's saver serializes journal updates.
bool append(const std::filesystem::path& path, std::string_view bytes) {
    if (!valid_path(path)) return false;
    if (bytes.empty()) return true;
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec) return false;
    if (!exists) return write(path, bytes);
    if (!std::filesystem::is_regular_file(path, ec) || ec) return false;
    return replace(path, [&](std::FILE* file) {
        std::ifstream input(path, std::ios::binary);
        if (!input) return false;
        std::array<char, 65536> block;
        for (;;) {
            input.read(block.data(), static_cast<std::streamsize>(block.size()));
            if (input.bad() || (input.fail() && !input.eof()) ||
                !put(file, {block.data(), static_cast<size_t>(input.gcount())})) return false;
            if (input.eof()) break;
        }
        // Close the original before replacing it on Windows.
        input.clear();
        input.close();
        return !input.fail() && put(file, bytes);
    });
}

}  // namespace qilin::host::cache_file
