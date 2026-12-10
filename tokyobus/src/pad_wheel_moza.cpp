// MOZA physical angle (pad_wheel_moza.hpp), after APB Arcade's moza.cpp.
#include "pad_wheel_moza.hpp"

#include <cmath>
#include <cstring>

namespace tokyobus {

bool MozaAngle::open(const std::string& path) {
    close();
#if defined(SDL_PLATFORM_WINDOWS) && (defined(_M_X64) || defined(__x86_64__))
    // The exports of MOZA's MSVC2022-64 SDK 1.0.1.8. Pointer/int-only functions: the same Win64 calling convention
    // for MSVC and LLVM-MinGW builds.
    module_ = SDL_LoadObject(path.c_str());
    if (!module_) {
        status_ = std::string("MOZA SDK could not load: ") + SDL_GetError();
        return false;
    }
    const auto install = reinterpret_cast<Lifecycle>(SDL_LoadFunction(module_, "?installMozaSDK@moza@@YAXXZ"));
    remove_ = reinterpret_cast<Lifecycle>(SDL_LoadFunction(module_, "?removeMozaSDK@moza@@YAXXZ"));
    read_ = reinterpret_cast<Read>(SDL_LoadFunction(module_, "?getHIDData@moza@@YAPEBUHIDData@@AEAW4ERRORCODE@@@Z"));
    if (!install || !remove_ || !read_) {
        const std::string error = SDL_GetError();
        remove_ = nullptr;  // nothing installed: nothing to remove
        close();
        status_ = "Unsupported MOZA DLL: use MSVC2022-64 SDK 1.0.1.8 (" + error + ")";
        return false;
    }
    install();
    status_ = "Waiting for MOZA Pit House and the wheel's angle";
    return true;
#else
    (void)path;
    status_ = "MOZA's physical-angle SDK needs 64-bit Windows";
    return false;
#endif
}

void MozaAngle::close() {
    if (module_) {
        if (remove_) remove_();
        SDL_UnloadObject(module_);
    }
    module_ = nullptr;
    remove_ = nullptr;
    read_ = nullptr;
}

std::optional<double> MozaAngle::read() {
    if (!read_) return std::nullopt;
    int error = 0;
    const void* data = read_(error);
    // SDK code 5 (COLLECTIONCYCLEDATALOSS): samples were missed, the angle is still good. Other codes: no angle.
    if ((error != 0 && error != 5) || !data) {
        status_ = "MOZA angle unavailable (SDK error " + std::to_string(error) + "): check Pit House and the wheel";
        return std::nullopt;
    }
    float degrees = 0;
    std::memcpy(&degrees, data, sizeof degrees);  // HIDData's first member: fSteeringWheelAngle
    if (!std::isfinite(degrees)) {
        status_ = "MOZA has not given a wheel angle yet";
        return std::nullopt;
    }
    status_ = "MOZA physical angle is being read";
    return degrees;
}

}  // namespace tokyobus
