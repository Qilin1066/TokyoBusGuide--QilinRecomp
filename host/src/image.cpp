#include "qilin/host/image.hpp"

#include <SDL3/SDL.h>

#include <cstring>
#include <memory>

namespace qilin::host {

namespace {

std::string utf8(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

}  // namespace

bool save_png(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint32_t* rgba, std::string& error) {
    if (width == 0 || height == 0 || width > 16384 || height > 16384) return error = "an empty or too large picture", false;
    if (!rgba) return error = "missing picture pixels", false;
    SDL_Surface* s = SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height), SDL_PIXELFORMAT_RGBA32, const_cast<uint32_t*>(rgba),
                                           static_cast<int>(width * 4));
    if (!s) return error = SDL_GetError(), false;
    const bool ok = SDL_SavePNG(s, utf8(file).c_str());
    if (!ok) error = SDL_GetError();
    else error.clear();
    SDL_DestroySurface(s);
    return ok;
}

bool load_png(const std::filesystem::path& file, uint32_t& width, uint32_t& height, std::vector<uint32_t>& rgba,
              std::string& error, uint32_t max_dimension) {
    const std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)> stream(SDL_IOFromFile(utf8(file).c_str(), "rb"), SDL_CloseIO);
    if (!stream) return error = SDL_GetError(), false;
    const auto size = SDL_GetIOSize(stream.get());
    if (size < 24 || size > 96 * 1024 * 1024) return error = "invalid or oversized PNG file", false;
    uint8_t header[24];
    constexpr uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    if (SDL_ReadIO(stream.get(), header, sizeof header) != sizeof header || std::memcmp(header, signature, sizeof signature))
        return error = "invalid PNG header", false;
    const auto be32 = [&](size_t i) {
        return uint32_t{header[i]} << 24 | uint32_t{header[i + 1]} << 16 | uint32_t{header[i + 2]} << 8 | header[i + 3];
    };
    const auto w = be32(16), h = be32(20);
    if (!w || !h || w > max_dimension || h > max_dimension) return error = "an empty or too large picture", false;
    if (SDL_SeekIO(stream.get(), 0, SDL_IO_SEEK_SET) != 0) return error = SDL_GetError(), false;
    SDL_Surface* loaded = SDL_LoadPNG_IO(stream.get(), false);
    if (!loaded) return error = SDL_GetError(), false;
    if (loaded->w != static_cast<int>(w) || loaded->h != static_cast<int>(h)) {
        SDL_DestroySurface(loaded);
        return error = "PNG dimensions differ from header", false;
    }
    SDL_Surface* s = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(loaded);
    if (!s) return error = SDL_GetError(), false;
    width = static_cast<uint32_t>(s->w), height = static_cast<uint32_t>(s->h);
    rgba.resize(size_t{width} * height);
    const auto* row = static_cast<const uint8_t*>(s->pixels);
    for (uint32_t y = 0; y < height; ++y) std::memcpy(rgba.data() + size_t{y} * width, row + size_t{y} * static_cast<size_t>(s->pitch), size_t{width} * 4);
    SDL_DestroySurface(s);
    error.clear();
    return true;
}

}  // namespace qilin::host
