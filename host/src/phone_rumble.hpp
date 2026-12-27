// The motor of a phone or tablet itself, through SDL, for a game played with the controls on its screen.
#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <utility>

#include "qilin/host/rumble.hpp"

namespace qilin::host {

using Say = void (*)(const char* format, ...);

// The phone's own motor, for a game played with the sticks and buttons on its screen. Opened at the first rumble; a
// tablet without one is asked once.
class PhoneRumble {
public:
    explicit PhoneRumble(Say say) : say_(say) {}
    PhoneRumble(const PhoneRumble&) = delete;
    PhoneRumble& operator=(const PhoneRumble&) = delete;
    ~PhoneRumble() {
        if (haptic_) SDL_CloseHaptic(haptic_);
        if (started_) SDL_QuitSubSystem(SDL_INIT_HAPTIC);
    }
    void update(uint64_t now, uint16_t low, uint16_t high) {
        if (!(low || high) && !haptic_) return;
        if (!asked_) open();
        if (!haptic_) return;
        output_.update(now, low, high, [this, now](uint16_t l, uint16_t h) {
            if (!l && !h) return SDL_StopHapticRumble(haptic_);
            tap_after_ = now + 150;
            // One motor for the two.
            return SDL_PlayHapticRumble(haptic_, float(std::max(l, h)) / 65535.0f, 250);
        });
    }

    // One short knock (a finger on a control), unless a rumble is going on.
    void tap(uint64_t now) {
        if (now < tap_after_) return;
        if (!asked_) open();
        if (!haptic_) return;
        SDL_PlayHapticRumble(haptic_, 0.5f, 18);
        tap_after_ = now + 40;
    }

private:
    void open() {
        asked_ = true;
        started_ = SDL_InitSubSystem(SDL_INIT_HAPTIC);
        int n = 0;
        SDL_HapticID* ids = started_ ? SDL_GetHaptics(&n) : nullptr;
        for (int i = 0; i < n && !haptic_; ++i) {
            haptic_ = SDL_OpenHaptic(ids[i]);
            if (haptic_ && !SDL_InitHapticRumble(haptic_)) SDL_CloseHaptic(std::exchange(haptic_, nullptr));
        }
        SDL_free(ids);
        say_("rumble: %s", haptic_ ? "the device's own motor plays it while no controller is connected"
                                   : "this device has no motor of its own");
    }
    Say say_;
    SDL_Haptic* haptic_ = nullptr;
    bool asked_ = false, started_ = false;
    uint64_t tap_after_ = 0;
    RumbleOutput output_;
};

}  // namespace qilin::host
