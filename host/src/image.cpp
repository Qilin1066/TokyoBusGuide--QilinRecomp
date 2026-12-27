#include "qilin/host/image.hpp"
#include "qilin/host/file_store.hpp"
#include "png_read.hpp"
#include "png_write.hpp"
#if __has_include("path.hpp")  // (the Dreamcast ports' recomp/runtime; Tokyo Bus Guide's runtime/include)
#include "path.hpp"
#else
#include "qilin/path.hpp"
#endif

#include <SDL3/SDL.h>

#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <new>

namespace qilin::host {

namespace {

std::filesystem::path png_path(const std::filesystem::path& file) {
#if defined(_WIN32)
    const auto& name = file.native();
    if (name.starts_with(L"\\\\?\\") || name.starts_with(L"\\\\.\\")) return file;
    std::error_code ec;
    auto absolute = std::filesystem::absolute(file, ec).lexically_normal().make_preferred();
    if (ec || absolute.native().size() < 248) return file;
    const auto& full = absolute.native();
    if (full.starts_with(L"\\\\")) return L"\\\\?\\UNC\\" + full.substr(2);
    return L"\\\\?\\" + full;
#else
    return file;
#endif
}

// Reject a truncated spelling before passing it to native file APIs.
bool valid_path(const std::filesystem::path& path) {
    return !path.empty() && path.native().find(std::filesystem::path::value_type{}) == std::filesystem::path::string_type::npos;
}

std::string utf8(const std::filesystem::path& p) {
    return qilin::utf8_path(p);  // (never throws: odd Windows names)
}

}  // namespace

static bool save_png_impl(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint32_t* rgba, std::string& error, bool create) {
    if (width == 0 || height == 0 || width > 16384 || height > 16384) return error = "an empty or too large picture", false;
    if (!rgba) return error = "missing picture pixels", false;
    error.clear();
    std::vector<uint8_t> png;
    try {
        png = png_file(reinterpret_cast<const uint8_t*>(rgba), width, height, true);
    } catch (const std::bad_alloc&) {
        return error = "no memory for the PNG file", false;
    }
    const auto encode = [&](std::FILE* staged) {
        const bool written = std::fwrite(png.data(), 1, png.size(), staged) == png.size();
        if (!written) error = "Could not write complete PNG data";
        return written;
    };
    const bool ok = create ? atomic_create(file, encode) : atomic_write(file, encode);
    if (!ok && error.empty()) error = "Could not publish PNG: " + utf8(file);
    return ok;
}

bool save_png(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint32_t* rgba, std::string& error) {
    if (!valid_path(file)) return error = "Invalid PNG destination path", false;
    return save_png_impl(png_path(file), width, height, rgba, error, false);
}

NewPng save_new_png(const std::filesystem::path& requested, uint32_t width, uint32_t height, const uint32_t* rgba, std::string& error) {
    if (!valid_path(requested)) return error = "Invalid PNG destination path", NewPng::failed;
    const auto file = png_path(requested);
    const auto existing = [&]() -> std::optional<NewPng> {
        std::error_code ec;
        const auto status = std::filesystem::symlink_status(file, ec);
        if (status.type() == std::filesystem::file_type::not_found) return std::nullopt;
        if (std::filesystem::is_regular_file(status) ||
            (std::filesystem::is_symlink(status) && std::filesystem::is_regular_file(file, ec))) {
            error.clear();
            return NewPng::kept;
        }
        error = "PNG destination is not a regular file: " + utf8(file);
        return NewPng::failed;
    };
    if (const auto result = existing()) return *result;
    if (save_png_impl(file, width, height, rgba, error, true)) return NewPng::written;
    if (const auto result = existing()) return *result;
    return NewPng::failed;
}

bool load_png(const std::filesystem::path& requested, uint32_t& width, uint32_t& height, std::vector<uint32_t>& rgba,
              std::string& error, uint32_t max_dimension) {
    if (!valid_path(requested)) return error = "Invalid PNG source path", false;
    const auto file = png_path(requested);
    // The whole file in one go (a stream of small reads and seeks took a system call each); one another program holds
    // is waited for a moment.
    std::string bytes;
    size_t size = 0;
    try {
        bool missing = false;
        if (!read_file(file, bytes, &missing, 96 * 1024 * 1024))
            return error = (missing ? "No such PNG file: " : "Cannot read PNG file (or more than 96 MB): ") + utf8(file), false;
        size = bytes.size();
        if (size < 24) return error = "invalid PNG file", false;
        bytes.resize(size + kPngPadding);
    } catch (const std::bad_alloc&) {
        return error = "no memory for the PNG file", false;
    }
    const auto* const header = reinterpret_cast<const uint8_t*>(bytes.data());
    constexpr uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    if (std::memcmp(header, signature, sizeof signature) != 0) return error = "invalid PNG header", false;
    const auto be32 = [&](size_t i) {
        return uint32_t{header[i]} << 24 | uint32_t{header[i + 1]} << 16 | uint32_t{header[i + 2]} << 8 | header[i + 3];
    };
    const auto w = be32(16), h = be32(20);
    if (!w || !h || w > max_dimension || h > max_dimension) return error = "an empty or too large picture", false;
    if (w > static_cast<uint32_t>(std::numeric_limits<int>::max() / 4) ||
        h > static_cast<uint32_t>(std::numeric_limits<int>::max()) || uint64_t{w} * h > rgba.max_size())
        return error = "PNG dimensions exceed the pixel buffer limits", false;
    try {
        std::vector<uint32_t> pixels;
        if (png_pixels({header, size}, w, h, pixels)) {
            rgba = std::move(pixels);
            width = w;
            height = h;
            error.clear();
            return true;
        }
    } catch (const std::bad_alloc&) {
        return error = "Cannot allocate PNG pixels", false;
    }
    // Another kind of PNG (a palette, 16 bits, interlaced), or a damaged one: SDL's reader decides.
    const std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)> stream(SDL_IOFromConstMem(bytes.data(), size), SDL_CloseIO);
    if (!stream) return error = SDL_GetError(), false;
    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
    Surface loaded(SDL_LoadPNG_IO(stream.get(), false), SDL_DestroySurface);
    if (!loaded) return error = SDL_GetError(), false;
    if (loaded->w != static_cast<int>(w) || loaded->h != static_cast<int>(h))
        return error = "PNG dimensions differ from header", false;
    // SDL_ConvertSurface makes a copy even if the format already matches.
    if (loaded->format != SDL_PIXELFORMAT_RGBA32 || SDL_SurfaceHasColorKey(loaded.get())) {
        Surface converted(SDL_ConvertSurface(loaded.get(), SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
        if (!converted) return error = SDL_GetError(), false;
        loaded = std::move(converted);
    }
    if (!SDL_LockSurface(loaded.get())) return error = SDL_GetError(), false;
    const std::unique_ptr<SDL_Surface, decltype(&SDL_UnlockSurface)> locked(loaded.get(), SDL_UnlockSurface);
    const size_t row_bytes = size_t{w} * sizeof(uint32_t);
    if (!loaded->pixels || loaded->pitch < static_cast<int>(row_bytes))
        return error = "PNG decoder returned an invalid pixel buffer", false;
    try {
        rgba.resize(size_t{w} * h);
    } catch (const std::bad_alloc&) {
        return error = "Cannot allocate PNG pixels", false;
    }
    const auto* row = static_cast<const uint8_t*>(loaded->pixels);
    for (uint32_t y = 0; y < h; ++y)
        std::memcpy(rgba.data() + size_t{y} * w, row + size_t{y} * static_cast<size_t>(loaded->pitch), row_bytes);
    width = w;
    height = h;
    error.clear();
    return true;
}

}  // namespace qilin::host
