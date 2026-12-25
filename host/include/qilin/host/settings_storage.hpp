#pragma once

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

#include "qilin/host/publish_new.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdlib.h>  // (_doserrno)
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

namespace qilin::settings_io {

// Settings are small text files. Refuse oversized files before parsing, and
// enforce the same limit while reading in case the file is still growing.
inline constexpr size_t max_settings_bytes = 1024 * 1024;

inline bool read_text(const std::filesystem::path& file, std::string& bytes, bool& missing) {
    namespace fs = std::filesystem;
    missing = false;
    if (file.empty() || file.native().find(fs::path::value_type{}) != fs::path::string_type::npos) return false;
    std::error_code ec;
    const auto entry = fs::symlink_status(file, ec);
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory ||
        (!ec && entry.type() == fs::file_type::not_found)) {
        missing = true;
        return false;
    }
    if (ec || !fs::is_regular_file(file, ec) || ec || fs::file_size(file, ec) > max_settings_bytes || ec)
        return false;
    std::ifstream input(file, std::ios::binary);
#if defined(_WIN32)
    // Held by another program just now (a sync client, a backup, a virus scanner): waited for up to half a second. Read
    // once at the start, a failure left out the player's settings, and the saving of any change, for the whole run.
    for (int tries = 0; !input && tries < 50 && (_doserrno == ERROR_SHARING_VIOLATION || _doserrno == ERROR_LOCK_VIOLATION); ++tries) {
        Sleep(10);
        input.open(file, std::ios::binary);
    }
#endif
    if (!input) return false;
    std::string candidate;
    char chunk[4096];
    while (input.read(chunk, sizeof chunk) || input.gcount() != 0) {
        const auto count = static_cast<size_t>(input.gcount());
        if (count > max_settings_bytes - candidate.size()) return false;
        candidate.append(chunk, count);
    }
    if (input.bad() || !input.eof()) return false;
    input.clear();
    input.close();
    if (input.fail()) return false;
    bytes.swap(candidate);
    return true;
}

// A settings file's text as UTF-8 with \n line ends: a UTF-8 byte order mark
// dropped; UTF-16 with its byte order mark, either order (Notepad's "Unicode"
// and "Unicode big endian"), converted (a lone surrogate, or an odd last byte,
// becomes U+FFFD); \r\n and a lone \r (an old Mac editor's) become \n. Every
// line read as garbage, then the file replaced by the defaults, before.
inline std::string text_as_utf8(std::string_view bytes) {
    std::string out;
    const auto put = [&out](uint32_t c) {
        if (c < 0x80) {
            out += char(c);
        } else if (c < 0x800) {
            out += char(0xC0 | (c >> 6)), out += char(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += char(0xE0 | (c >> 12)), out += char(0x80 | ((c >> 6) & 0x3F)), out += char(0x80 | (c & 0x3F));
        } else {
            out += char(0xF0 | (c >> 18)), out += char(0x80 | ((c >> 12) & 0x3F)), out += char(0x80 | ((c >> 6) & 0x3F));
            out += char(0x80 | (c & 0x3F));
        }
    };
    const auto byte = [&bytes](size_t i) { return static_cast<unsigned char>(bytes[i]); };
    std::string text;
    if (bytes.size() >= 2 && ((byte(0) == 0xFF && byte(1) == 0xFE) || (byte(0) == 0xFE && byte(1) == 0xFF))) {
        const bool little = byte(0) == 0xFF;
        const auto unit = [&](size_t i) -> uint32_t {
            return little ? uint32_t(byte(i)) | uint32_t(byte(i + 1)) << 8 : uint32_t(byte(i)) << 8 | uint32_t(byte(i + 1));
        };
        out.reserve(bytes.size());
        size_t i = 2;
        for (; i + 1 < bytes.size(); i += 2) {
            const uint32_t u = unit(i);
            if (u >= 0xD800 && u < 0xDC00 && i + 3 < bytes.size()) {
                const uint32_t low = unit(i + 2);
                if (low >= 0xDC00 && low < 0xE000) {
                    put(0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00));
                    i += 2;
                    continue;
                }
            }
            put(u >= 0xD800 && u < 0xE000 ? 0xFFFD : u);
        }
        if (i < bytes.size()) put(0xFFFD);
        text.swap(out);
    } else {
        text.assign(bytes.size() >= 3 && byte(0) == 0xEF && byte(1) == 0xBB && byte(2) == 0xBF ? bytes.substr(3) : bytes);
    }
    out.clear();
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\r') out += text[i];
        else if (i + 1 >= text.size() || text[i + 1] != '\n') out += '\n';
    }
    return out;
}

namespace detail {

inline bool publish_backup(const std::filesystem::path& stage, const std::filesystem::path& backup) {
#if defined(_WIN32)
    // A file just written and closed is often opened for a moment by an antivirus or the
    // search indexer: retried for up to half a second, as the file store's publication is
    // (a failure here turned saving the settings off for the whole run).
    for (int attempt = 0;; ++attempt) {
        if (MoveFileExW(stage.c_str(), backup.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
        const DWORD error = GetLastError();
        if (attempt == 50 || (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION && error != ERROR_ACCESS_DENIED))
            return false;
        Sleep(10);
    }
#else
    // (A FAT or exFAT drive has no hard links: the bad file's copy was never kept there.)
    return host::publish_without_replacing(stage.c_str(), backup.c_str());
#endif
}

inline bool sync_backup(std::FILE* out) {
    if (std::fflush(out) != 0) return false;
#if defined(_WIN32)
    return _commit(_fileno(out)) == 0;
#else
    const int fd = fileno(out);
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    if (fcntl(fd, F_FULLFSYNC) == 0) return true;
#endif
    return fsync(fd) == 0;
#endif
}

}  // namespace detail

// Stage the contents before exposing a backup. An existing backup always
// owns its name, even when it appears while another process is recovering.
inline std::filesystem::path keep_bad_copy(const std::filesystem::path& file, std::string_view bytes) {
    namespace fs = std::filesystem;
    if (file.empty() || file.native().find(fs::path::value_type{}) != fs::path::string_type::npos) return {};
    auto base = file;
    base += ".bad";
    static std::atomic<unsigned> serial{0};
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path stage;
    std::FILE* out = nullptr;
    for (unsigned attempt = 0; attempt < 32 && !out; ++attempt) {
        stage = file.parent_path() / (".qilin-settings-backup-" + std::to_string(tick) + "-" +
                                     std::to_string(serial.fetch_add(1, std::memory_order_relaxed)));
#if defined(_WIN32)
        out = _wfopen(stage.c_str(), L"wbx");
#else
        out = std::fopen(stage.c_str(), "wbx");
#endif
        if (!out && errno != EEXIST) return {};
    }
    if (!out) return {};
    const bool written = (bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), out) == bytes.size()) &&
                         detail::sync_backup(out);
    const bool closed = std::fclose(out) == 0;
    fs::path published;
    if (written && closed) {
        for (unsigned version = 0; version < 10000; ++version) {
            auto backup = base;
            if (version) backup += "." + std::to_string(version);
            if (detail::publish_backup(stage, backup)) {
                published = std::move(backup);
                break;
            }
            std::error_code ec;
            if (!fs::exists(fs::symlink_status(backup, ec))) break;
        }
    }
    std::error_code ignored;
    fs::remove(stage, ignored);  // Also remove the staging name after a hard-link publication.
#if !defined(_WIN32)
    if (!published.empty()) {
        const auto parent = published.has_parent_path() ? published.parent_path() : fs::path(".");
        const int dir = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir >= 0) {
            (void)fsync(dir);
            close(dir);
        }
    }
#endif
    return published;
}

}  // namespace qilin::settings_io
