// Optional, read-only physical-angle input for a MOZA wheel base (MOZA's SDK 1.0.1.8, MSVC2022-64, Windows x64),
// as APB Arcade's (ours) reads it: the player's own MOZA_SDK.dll, loaded at run time, never bundled; only its
// install, remove and HID-data functions are called, and only the first float of HIDData (the steering wheel's
// angle in degrees) is copied. No motor, range or calibration commands. docs/wheels.md.
#pragma once

#include <SDL3/SDL.h>

#include <optional>
#include <string>

namespace tokyobus {

class MozaAngle {
public:
    MozaAngle() = default;
    ~MozaAngle() { close(); }
    MozaAngle(const MozaAngle&) = delete;
    MozaAngle& operator=(const MozaAngle&) = delete;
    bool open(const std::string& path);
    void close();
    std::optional<double> read();  // degrees, or nothing (status() says why)
    const std::string& status() const { return status_; }
    bool is_open() const { return module_ != nullptr; }

private:
    using Lifecycle = void (*)();
    using Read = const void* (*)(int&);
    SDL_SharedObject* module_ = nullptr;
    Lifecycle remove_ = nullptr;
    Read read_ = nullptr;
    std::string status_ = "MOZA physical-angle input is off";
};

}  // namespace tokyobus
