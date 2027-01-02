// Where a wheel's axes rest, asked of a joystick just opened. SDL knows an axis only from the device's first
// report: read at once, every pedal stood in the middle, and wheel_mapping took the gas and the brake for two
// halves of one axis.
#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace qilin::host {

// Waits until each axis is known, `most_ms` at most (an axis that says nothing counts as in the middle).
inline std::vector<int16_t> axes_at_rest(SDL_Joystick* joystick, unsigned most_ms = 150) {
    const int axes = std::max(SDL_GetNumJoystickAxes(joystick), 0);
    std::vector<int16_t> rest(size_t(axes), 0);
    for (const Uint64 from = SDL_GetTicks();; SDL_Delay(2)) {
        SDL_UpdateJoysticks();
        int known = 0;
        for (int a = 0; a < axes; ++a) {
            Sint16 v = 0;
            const bool first = SDL_GetJoystickAxisInitialState(joystick, a, &v);
            known += first;
            rest[size_t(a)] = first ? v : SDL_GetJoystickAxis(joystick, a);
        }
        if (known == axes || SDL_GetTicks() - from >= most_ms) return rest;
    }
}

}  // namespace qilin::host
