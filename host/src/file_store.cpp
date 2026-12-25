#include "qilin/host/file_store.hpp"
#include "qilin/host/publish_new.hpp"
#include <span>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <thread>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <fcntl.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#include <unistd.h>
#endif

namespace qilin::host {
namespace {
bool valid_path(const std::filesystem::path& path) {
    return !path.empty() && path.native().find(std::filesystem::path::value_type{}) == std::filesystem::path::string_type::npos;
}
}

bool retry_while_held(const std::filesystem::path& path, const std::function<bool()>& open, std::chrono::milliseconds wait, bool* held) {
    if (held) *held = false;
#ifdef _WIN32
    const auto deadline = std::chrono::steady_clock::now() + wait;
    for (;;) {
        if (open()) return true;
        // (The C and C++ libraries say only that it failed: the system is asked why.)
        const HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);  // let go between the two, or `open` fails for a reason of its own
            return open();
        }
        const DWORD error = GetLastError();
        if (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) return false;
        if (std::chrono::steady_clock::now() >= deadline) {
            if (held) *held = true;
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
#else
    (void)path, (void)wait;
    return open();
#endif
}

namespace {
bool open_to_read(const std::filesystem::path& path, std::ifstream& input) {
    return retry_while_held(path, [&] {
        input.clear();
        input.open(path, std::ios::binary);
        return input.is_open();
    });
}
}

bool read_file(const std::filesystem::path& path, std::string& bytes, bool* missing, size_t limit) {
    if (missing) *missing = false;
    if (!valid_path(path)) return false;
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    // (A file where a folder of the path should be: nothing can be there either. Linux and
    // macOS say ENOTDIR, which was taken for a file that exists and can't be read.)
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory ||
        (!ec && status.type() == std::filesystem::file_type::not_found)) {
        if (missing) *missing = true;
        return false;
    }
    if (ec) return false;
    if (!std::filesystem::is_regular_file(path, ec) || ec) return false;
    if (std::filesystem::file_size(path, ec) > limit || ec) return false;
    std::ifstream input;
    if (!open_to_read(path, input)) return false;
    std::string candidate;
    char block[65536];
    for (;;) {
        input.read(block, sizeof(block));
        const size_t count = static_cast<size_t>(input.gcount());
        if (count > limit - candidate.size()) return false;
        candidate.append(block, count);
        if (input.bad()) return false;
        if (input.eof()) break;
        if (input.fail()) return false;
    }
    bytes = std::move(candidate);
    return true;
}

namespace {

#if !defined(_WIN32)
bool sync_descriptor(int fd) {
    int result;
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    // On macOS and iOS fsync leaves the data in the drive's own cache: a power cut or a
    // panic right after a save could still lose it. F_FULLFSYNC flushes that too (as the
    // settings' backup and the captures do); a file system without it falls back to fsync.
    do {
        result = fcntl(fd, F_FULLFSYNC);
    } while (result == -1 && errno == EINTR);
    if (result == 0) return true;
#endif
    do {
        result = fsync(fd);
    } while (result == -1 && errno == EINTR);
    return result == 0;
}
#endif

void remove_staging_file(const std::filesystem::path& path) {
#if defined(_WIN32)
    for (int attempt = 0;; ++attempt) {
        if (DeleteFileW(path.c_str())) return;
        const DWORD error = GetLastError();
        if (attempt == 50 || (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION))
            return;
        Sleep(10);
    }
#else
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
#endif
}

std::atomic<uint64_t> serial{0};
enum class Publish { replace, create };
enum class WriteResult { failed, written, already_exists };

#ifdef _WIN32
bool publish_windows(const std::filesystem::path& source, const std::filesystem::path& destination,
                     bool replace) {
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    // A read-only file in the way (a save or settings file copied from a disc, an archive or another
    // PC keeps the attribute) is replaced as elsewhere, where a rename doesn't ask the file it
    // replaces: here every later write of that file failed. Its attribute is put back if the
    // replacement still fails. (From Wii Party's.)
    DWORD cleared = 0;
    const auto refused = [&](DWORD error) {
        if (cleared) (void)SetFileAttributesW(destination.c_str(), cleared);
        SetLastError(error);
        return false;
    };
    // Indexers and sync clients can briefly hold either file without delete sharing.
    for (int tries = 0;; ++tries) {
        if (MoveFileExW(source.c_str(), destination.c_str(), flags)) return true;
        const DWORD error = GetLastError();
        if (tries == 50 ||
            (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION))
            return refused(error);
        const DWORD attributes = GetFileAttributesW(destination.c_str());
        const bool gone = attributes == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND;
        if (replace && !cleared && error == ERROR_ACCESS_DENIED && attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & FILE_ATTRIBUTE_READONLY) && !(attributes & FILE_ATTRIBUTE_DIRECTORY) &&
            SetFileAttributesW(destination.c_str(), attributes & ~DWORD{FILE_ATTRIBUTE_READONLY})) {
            cleared = attributes;
            continue;
        }
        const bool can_retry = attributes == INVALID_FILE_ATTRIBUTES
            ? gone
            : replace && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY));
        if (!can_retry) return refused(error);
        Sleep(10);
    }
}
#else
// (A FAT or exFAT drive has no hard links: a new memory card, a save's copy or a dumped
// texture could never be created there. publish_new.hpp falls back to a checked rename.)
bool publish_new(const std::filesystem::path& source, const std::filesystem::path& destination) {
    return publish_without_replacing(source.c_str(), destination.c_str());
}
#endif

template <typename Write>
WriteResult replace_file(const std::filesystem::path& requested, Write write, Publish mode = Publish::replace) {
    if (!valid_path(requested)) return WriteResult::failed;
    std::error_code path_error;
    const auto destination = std::filesystem::absolute(requested, path_error);
    if (path_error) return WriteResult::failed;
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(getpid());
#endif
    std::filesystem::path temporary;
    std::FILE* file = nullptr;
    for (int attempt = 0; attempt < 32 && !file; ++attempt) {
        temporary = destination.parent_path() /
                    (".qilin.tmp.save." + std::to_string(pid) + "." + std::to_string(serial.fetch_add(1, std::memory_order_relaxed)));
#ifdef _WIN32
        file = _wfopen(temporary.c_str(), L"wbx");
#else
        file = std::fopen(temporary.c_str(), "wbx");
#endif
        if (!file && errno != EEXIST) break;
    }
    if (!file) return WriteResult::failed;
    bool ok;
    try {
        ok = write(file) && std::fflush(file) == 0 && std::ferror(file) == 0;
    } catch (...) {
        std::fclose(file);
        remove_staging_file(temporary);
        throw;
    }
#ifdef _WIN32
    if (ok) ok = _commit(_fileno(file)) == 0;
#else
    if (ok) ok = sync_descriptor(fileno(file));
#endif
    if (std::fclose(file) != 0) ok = false;
    bool exists = false;
    if (ok) {
#ifdef _WIN32
        ok = publish_windows(temporary, destination, mode == Publish::replace);
        if (!ok && mode == Publish::create) {
            const DWORD error = GetLastError();
            exists = error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS ||
                     GetFileAttributesW(destination.c_str()) != INVALID_FILE_ATTRIBUTES;
        }
#else
        if (mode == Publish::create) {
            ok = publish_new(temporary, destination);
            exists = !ok && errno == EEXIST;
        } else {
            ok = rename(temporary.c_str(), destination.c_str()) == 0;
        }
        if (ok) {
            const auto parent = destination.has_parent_path() ? destination.parent_path() : std::filesystem::path(".");
            const int directory = open(parent.c_str(), O_RDONLY | O_DIRECTORY);
            if (directory >= 0) { (void)sync_descriptor(directory); close(directory); }
        }
#endif
    }
    if (!ok) {
        remove_staging_file(temporary);
    }
    return ok ? WriteResult::written : exists ? WriteResult::already_exists : WriteResult::failed;
}

#ifdef _WIN32
using FileOffset = int64_t;
int seek_file(std::FILE* file, FileOffset offset, int origin) { return _fseeki64(file, offset, origin); }
FileOffset tell_file(std::FILE* file) { return _ftelli64(file); }
#else
using FileOffset = off_t;
int seek_file(std::FILE* file, FileOffset offset, int origin) { return fseeko(file, offset, origin); }
FileOffset tell_file(std::FILE* file) { return ftello(file); }
#endif

// The existing file, to write in place. `missing`: it isn't there (only then
// may write_range create it). On Windows a file another thread or process has
// just published (replace_file's rename), or that an indexer or a virus scan
// is reading, can be held for a moment without write sharing: that is waited
// out, as publish_windows does, and not taken for an unreadable file.
std::FILE* open_existing_range(const std::filesystem::path& destination, bool& missing) {
    missing = false;
#ifdef _WIN32
    for (int tries = 0;; ++tries) {
        const HANDLE handle = CreateFileW(destination.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_RDWR | _O_BINARY);
            if (fd == -1) {
                CloseHandle(handle);
                return nullptr;
            }
            std::FILE* file = _fdopen(fd, "r+b");
            if (!file) _close(fd);
            return file;
        }
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            missing = true;
            return nullptr;
        }
        if (tries == 50 || (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION && error != ERROR_ACCESS_DENIED &&
                            error != ERROR_DELETE_PENDING))
            return nullptr;
        if (error == ERROR_ACCESS_DENIED) {
            // Also a folder, which waiting doesn't change, or a read-only file. A file
            // deleted while something still holds it open (delete pending) fails with
            // ERROR_ACCESS_DENIED both here and in GetFileAttributesW until its last
            // handle closes; then it is gone, and the next try finds it missing.
            const DWORD attributes = GetFileAttributesW(destination.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                const DWORD why = GetLastError();
                if (why != ERROR_FILE_NOT_FOUND && why != ERROR_PATH_NOT_FOUND && why != ERROR_ACCESS_DENIED &&
                    why != ERROR_DELETE_PENDING)
                    return nullptr;
            } else if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                return nullptr;
            } else if ((attributes & FILE_ATTRIBUTE_READONLY) != 0) {
                // (A memory card copied from a disc or an archive: taken as a replacement takes it,
                // publish_windows. No save to it ever reached the disk.)
                if (!SetFileAttributesW(destination.c_str(), attributes & ~DWORD{FILE_ATTRIBUTE_READONLY})) return nullptr;
                continue;
            }
        }
        Sleep(10);
    }
#else
    std::FILE* file = std::fopen(destination.c_str(), "r+b");
    if (!file) missing = errno == ENOENT;
    return file;
#endif
}
} // namespace

bool atomic_replace_staged(const std::filesystem::path& staged, const std::filesystem::path& destination) {
    if (!valid_path(staged) || !valid_path(destination) || staged == destination) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(staged, ec)) || ec) return false;
#ifdef _WIN32
    return publish_windows(staged, destination, true);
#else
    if (rename(staged.c_str(), destination.c_str()) != 0) return false;
    for (const auto& path : {staged.parent_path(), destination.parent_path()}) {
        const auto directory = path.empty() ? std::filesystem::path(".") : path;
        const int fd = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
        if (fd >= 0) {
            (void)sync_descriptor(fd);
            close(fd);
        }
    }
    return true;
#endif
}

bool atomic_create(const std::filesystem::path& destination, const std::function<bool(std::FILE*)>& write) {
    return write && replace_file(destination, write, Publish::create) == WriteResult::written;
}

bool atomic_write(const std::filesystem::path& destination, std::string_view text) {
    return replace_file(destination, [&](std::FILE* file) {
        return text.empty() || std::fwrite(text.data(), 1, text.size(), file) == text.size();
    }) == WriteResult::written;
}

bool atomic_write(const std::filesystem::path& destination, const std::function<bool(std::FILE*)>& write) {
    return write && replace_file(destination, write) == WriteResult::written;
}

std::filesystem::path atomic_write_unique(const std::filesystem::path& path, const std::function<bool(std::FILE*)>& write) {
    if (!valid_path(path) || !path.has_filename() || path.filename() == "." || path.filename() == ".." || !write) return {};
    auto stem = path.parent_path() / path.stem();
    for (unsigned suffix = 0; suffix < 10000; ++suffix) {
        auto candidate = path;
        if (suffix) {
            candidate = stem;
            candidate += "_" + std::to_string(suffix);
            candidate += path.extension();
        }
        std::error_code ec;
        if (std::filesystem::exists(std::filesystem::symlink_status(candidate, ec))) continue;
        const auto result = replace_file(candidate, write, Publish::create);
        if (result == WriteResult::written) return candidate;
        if (result != WriteResult::already_exists) return {};
    }
    return {};
}

bool write_range(const std::filesystem::path& destination, const uint8_t* image, size_t size, size_t offset, size_t count) {
    if (!valid_path(destination) || (!image && size) || offset > size || count > size - offset ||
        size > static_cast<uint64_t>(std::numeric_limits<FileOffset>::max())) return false;
    if (size == 0) return true;
    bool missing = false;
    std::FILE* file = open_existing_range(destination, missing);
    if (!file) {
        if (!missing) return false;  // never truncate an unreadable existing file
        const auto result = replace_file(destination, [&](std::FILE* staged) {
            return std::fwrite(image, 1, size, staged) == size;
        }, Publish::create);
        if (result == WriteResult::written) return true;
        // Another writer created it meanwhile: this packet goes into its image.
        if (result != WriteResult::already_exists || !(file = open_existing_range(destination, missing))) return false;
    }
    bool ok = seek_file(file, 0, SEEK_END) == 0 && tell_file(file) == static_cast<FileOffset>(size);
    if (ok && count) ok = seek_file(file, static_cast<FileOffset>(offset), SEEK_SET) == 0 && std::fwrite(image + offset, 1, count, file) == count;
    if (std::fflush(file) != 0) ok = false;
    // On the disk before it is said written, as every other write here is.
#ifdef _WIN32
    if (ok && _commit(_fileno(file)) != 0) ok = false;
#else
    if (ok && !sync_descriptor(fileno(file))) ok = false;
#endif
    if (std::fclose(file) != 0) ok = false;
    return ok;
}

bool atomic_copy(const std::filesystem::path& source, const std::filesystem::path& destination) {
    if (!valid_path(source)) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(source, ec) || ec) return false;
    std::ifstream input;
    if (!open_to_read(source, input)) return false;
    return replace_file(destination, [&](std::FILE* file) {
        std::array<char, 65536> buffer;
        for (;;) {
            input.read(buffer.data(), buffer.size());
            const auto count = static_cast<size_t>(input.gcount());
            if (input.bad() || (input.fail() && !input.eof()) || std::fwrite(buffer.data(), 1, count, file) != count) return false;
            if (input.eof()) break;
        }
        // Close before replacement, including when source == destination on Windows.
        input.clear(); input.close();
        return !input.fail();
    }) == WriteResult::written;
}
} // namespace qilin::host
