// A wheel whose pedals rest at the top of their axes gets its gas and brake (wheel_rest.hpp, wheel.hpp), though
// its first report comes some time after it is opened. SDL's virtual joystick; no window.
#include <SDL3/SDL.h>

#include <cstdio>
#include <string>

#include "qilin/host/wheel.hpp"
#include "qilin/host/wheel_rest.hpp"

namespace {
struct Wheel {
    SDL_Joystick* joystick = nullptr;
    int updates = 0;
};
}  // namespace

int main() {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_Init(SDL_INIT_JOYSTICK)) {
        std::printf("wheel_rest_test: no joysticks here (%s): skipped\n", SDL_GetError());
        return 77;
    }
    Wheel wheel;
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_WHEEL;
    desc.naxes = 3, desc.nbuttons = 10;
    desc.name = "A wheel with two pedals";
    desc.userdata = &wheel;
    desc.Update = [](void* data) {
        Wheel& w = *static_cast<Wheel*>(data);
        if (!w.joystick || ++w.updates < 4) return;  // (the first report is late)
        SDL_SetJoystickVirtualAxis(w.joystick, 0, 300);
        SDL_SetJoystickVirtualAxis(w.joystick, 1, 32767);
        SDL_SetJoystickVirtualAxis(w.joystick, 2, 32767);
    };
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    SDL_Joystick* const joystick = id ? SDL_OpenJoystick(id) : nullptr;
    if (!joystick) {
        std::printf("wheel_rest_test: SDL has no virtual joysticks here: skipped\n");
        return 77;
    }
    wheel.joystick = joystick;
    const auto rest = qilin::host::axes_at_rest(joystick);
    const std::string line = qilin::host::wheel_mapping("guid", "wheel", 3, 10, 0, rest);
    const bool ok = rest.size() == 3 && rest[1] > 30000 && rest[2] > 30000 && line.find("righttrigger:~a1,lefttrigger:~a2,") != std::string::npos;
    std::printf("%s the pedals of a wheel that reports late: %s\n", ok ? "ok  " : "FAIL", line.c_str());
    SDL_CloseJoystick(joystick);
    SDL_DetachVirtualJoystick(id);
    SDL_Quit();
    return ok ? 0 : 1;
}
