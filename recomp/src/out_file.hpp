// The generated files `qilin lift` and `qilin vu` write: whole or not at all, and left alone when unchanged.
#pragma once

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "qilin/path.hpp"

namespace qilin {

// errno as text (not strerror, which MSVC deprecates).
inline std::string errno_text(int error) {
    return error ? std::error_code(error, std::generic_category()).message() : std::string("the write failed");
}

// Whether `path` holds exactly `text`.
inline bool file_holds(const std::filesystem::path& path, std::string_view text) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size != text.size()) return false;
    std::FILE* f = open_file(path, "rb");
    if (!f) return false;
    std::string old(text.size(), '\0');
    const bool same = std::fread(old.data(), 1, old.size(), f) == old.size() && old == text;
    std::fclose(f);
    return same;
}

// Writes `text` to `path`, unless the file already holds it: then it is left alone, its time too (so that a build
// doesn't compile it again), and the result is false. The text goes to "<path>.tmp" first and takes the file's place
// once whole: a full disk or a folder that can't be written throws std::runtime_error saying so, and leaves neither a
// cut-short file nor the temporary one behind.
inline bool write_file_if_changed(const std::filesystem::path& path, std::string_view text) {
    if (file_holds(path, text)) return false;
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    std::FILE* f = open_file(temporary, "wb");
    if (!f) throw std::runtime_error("can't create " + utf8_path(temporary) + ": " + errno_text(errno));
    bool ok = text.empty() || std::fwrite(text.data(), 1, text.size(), f) == text.size();
    int error = ok ? 0 : errno;
    if (std::fclose(f) != 0 && ok) {
        ok = false;
        error = errno;
    }
    std::error_code ec;
    if (ok) {
        std::filesystem::rename(temporary, path, ec);
        if (!ec) return true;
    }
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    throw std::runtime_error("can't write " + utf8_path(path) + ": " + (ec ? ec.message() : errno_text(error)));
}

}  // namespace qilin
