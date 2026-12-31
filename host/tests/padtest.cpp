// A controller reaches the game: a virtual Xbox-layout gamepad (SDL's own
// virtual joystick), connected before the window opens as a player's usually
// is, others beside it, and ones connected later. Each press must show in
// Display::buttons(), the left stick pushed furthest must be the one read, and
// rumble must be renewed while it is on and stop by itself when it is no
// longer asked for, or at once when turned off.
// Needs a window: skips (exit 77) where there's no display or no Vulkan 1.3
// (with QILIN_REQUIRE_GRAPHICS set, as in CI under Xvfb and Mesa, that is a
// failure instead).
// Runs headless by default: SDL's offscreen video driver (a window that is
// never shown, on a Vulkan headless surface), its keyboard focus given as a
// video driver gives it, so a plain ctest shows nothing and takes no focus;
// where Vulkan has no VK_EXT_headless_surface (most Windows drivers) it skips
// (77). A real window only with QILIN_WINDOW_TESTS=1 or QILIN_REQUIRE_GRAPHICS
// (CI, which has no desktop to disturb, sets them). Billy Hatcher's convention.
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "qilin/host/display.hpp"
#include "qilin/host/vulkan.hpp"

// This test links the pinned SDL static library. Inject focus at the same
// point as its video backends so virtual controllers work on a CI desktop
// that cannot activate a window. Display still enforces its normal focus gate.
extern "C" bool SDL_SetKeyboardFocus(SDL_Window* window);
extern "C" void SDL_SetMouseFocus(SDL_Window* window);
// What SDL's iPadOS and Android sides call as the app leaves the front and comes back.
extern "C" void SDL_OnApplicationWillEnterBackground(void);
extern "C" void SDL_OnApplicationDidEnterBackground(void);
extern "C" void SDL_OnApplicationWillEnterForeground(void);
extern "C" void SDL_OnApplicationDidEnterForeground(void);
extern "C" void SDL_OnApplicationDidReceiveMemoryWarning(void);

namespace {
// Whether the Vulkan loader SDL loaded offers an instance extension.
bool has_instance_extension(const char* name) {
    const auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    const auto list = get ? reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(get(nullptr, "vkEnumerateInstanceExtensionProperties")) : nullptr;
    uint32_t n = 0;
    if (!list || list(nullptr, &n, nullptr) != VK_SUCCESS) return false;
    std::vector<VkExtensionProperties> extensions(n);
    if (list(nullptr, &n, extensions.data()) != VK_SUCCESS) return false;
    for (uint32_t i = 0; i < n; ++i)
        if (std::strcmp(extensions[i].extensionName, name) == 0) return true;
    return false;
}
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

struct Rumble {
    std::atomic<unsigned> calls{0}, level{0};
};
SDL_JoystickID attach_pad(const char* name, Rumble* rumble = nullptr, bool gyro = false) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.vendor_id = 0x045e;  // Microsoft
    desc.product_id = 0x0b12; // Xbox Series controller
    desc.name = name;
    const SDL_VirtualJoystickSensorDesc gyro_desc{SDL_SENSOR_GYRO, 100.0f};
    if (gyro) {
        desc.nsensors = 1;
        desc.sensors = &gyro_desc;
        desc.SetSensorsEnabled = [](void*, bool) { return true; };
    }
    if (rumble) {
        desc.userdata = rumble;
        desc.Rumble = [](void* data, Uint16 low, Uint16 high) {
            auto& state = *static_cast<Rumble*>(data);
            state.level.store(unsigned(low) + high);
            state.calls.fetch_add(1);
            return true;
        };
    }
    const auto id = SDL_AttachVirtualJoystick(&desc);
    if (SDL_Joystick* joystick = SDL_OpenJoystick(id)) {
        SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768);
        SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768);
        SDL_CloseJoystick(joystick);
    }
    return id;
}

// Poll until the buttons are `want` (events take a pass or two to arrive).
bool reaches(qilin::host::Display& d, uint32_t want) {
    for (int i = 0; i < 50; ++i) {
        d.poll();
        if ((d.buttons() & ~uint32_t(qilin::host::kPadClick)) == want) return true;
        SDL_Delay(5);
    }
    return false;
}

// Another display in a display's place, as after a lost graphics device: the controllers stay open, each
// with its id, and the players keep their ports.
void another_display(const qilin::host::Display::Options& o) {
    auto d = std::make_unique<qilin::host::Display>(o);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);  // (main's own start: only the display's is left, as in the game)
    const SDL_JoystickID one = attach_pad("Kept controller"), two = attach_pad("Kept controller");
    SDL_Joystick *j1 = SDL_OpenJoystick(one), *j2 = SDL_OpenJoystick(two);
    const auto focus = [&] {
        d->poll();
        SDL_SetKeyboardFocus(static_cast<SDL_Window*>(d->sdl_window()));
        d->poll();
    };
    focus();
    for (SDL_Joystick* j : {j2, j1}) {  // the second joins first
        SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_EAST, true);
        check(reaches(*d, qilin::host::kPadB), "a controller joins");
        SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_EAST, false);
        check(reaches(*d, 0), "and lets go");
    }
    const auto ports = [&] { return d->pad_state(0).controller_instance == two && d->pad_state(1).controller_instance == one; };
    check(ports(), "the second controller has port A, the first port B");
    using Wait = qilin::host::Display::CardWait;
    for (int k = 0; k < 2; ++k) {
        // (The first waits for a card, as the game does; the second is told to stop waiting.)
        unsigned passes = 0;
        check(d->wait_for_card([&](unsigned) { ++passes; return k == 0; }) == (k == 0 ? Wait::Back : Wait::Closed), "a card is waited for, or not");
        check(k ? passes == 1 : passes > 10, "with the window polled meanwhile");
        d->leave_pads();
        d.reset();
        check(SDL_JoystickConnected(j1) && SDL_JoystickConnected(j2), "the controllers go on without a display");
        d = std::make_unique<qilin::host::Display>(o);
        focus();
        check(ports(), "the next display has them with their ids, on their ports");
    }
    SDL_SetJoystickVirtualButton(j1, SDL_GAMEPAD_BUTTON_EAST, true);
    check(reaches(*d, qilin::host::kPadB) && (d->pad_state(1).buttons & qilin::host::kPadB) && !(d->pad_state(0).buttons & qilin::host::kPadB),
          "and a press is the same player's");
    SDL_SetJoystickVirtualButton(j1, SDL_GAMEPAD_BUTTON_EAST, false);
    check(SDL_InitSubSystem(SDL_INIT_GAMEPAD), "SDL's gamepads for the rest of the test");
    SDL_CloseJoystick(j1), SDL_CloseJoystick(j2);
    SDL_DetachVirtualJoystick(one), SDL_DetachVirtualJoystick(two);
    d->poll();
}
}  // namespace

int main() {
    // A real window only where that is asked for; otherwise the offscreen driver: nothing is shown
    // on somebody's desktop and no focus is taken from it.
    const bool headless = !std::getenv("QILIN_WINDOW_TESTS") && !std::getenv("QILIN_REQUIRE_GRAPHICS");
    if (headless) SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "offscreen", SDL_HINT_OVERRIDE);
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::printf("padtest: no display here (%s): skipped\n", SDL_GetError());
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;  // CI under Xvfb and Mesa: a skip is a failure
    }
    // The window is Vulkan: skip where there's no Vulkan loader (a macOS
    // runner without MoltenVK), as vktest does, rather than fail to open it.
    if (!SDL_Vulkan_LoadLibrary(nullptr)) {
        std::printf("padtest: no Vulkan here (%s): skipped\n", SDL_GetError());
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;  // CI under Xvfb and Mesa: a skip is a failure
    }
    // The offscreen window's surface is VK_EXT_headless_surface, which Mesa's drivers have and most
    // Windows drivers don't: without it Display couldn't make its window (a fatal stop), so a skip.
    if (headless && !has_instance_extension("VK_EXT_headless_surface")) {
        std::puts("padtest: this Vulkan has no headless surface (VK_EXT_headless_surface): skipped "
                  "(QILIN_WINDOW_TESTS=1 uses a real window)");
        SDL_Vulkan_UnloadLibrary();
        return 77;
    }
    SDL_Vulkan_UnloadLibrary();
    if (const SDL_JoystickID any = attach_pad("Kept controller")) {
        SDL_DetachVirtualJoystick(any);
        qilin::host::Display::Options kept;
        kept.width = 320, kept.height = 180;
        another_display(kept);
    }
    const SDL_JoystickID first = attach_pad("Virtual Xbox controller");
    if (!first) {
        std::printf("padtest: SDL has no virtual joysticks here: skipped\n");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;  // CI under Xvfb and Mesa: a skip is a failure
    }
    SDL_Joystick* j = SDL_OpenJoystick(first);
    qilin::host::Display::Options o;
    o.width = 320, o.height = 180;
    SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
    check(SDL_InitSubSystem(SDL_INIT_AUDIO), "another component owns audio");
    {
        qilin::host::Display d(o);  // SDL_Init again: counted, harmless
        int windows = 0;
        SDL_Window** window = SDL_GetWindows(&windows);
        SDL_Window* const test_window = windows == 1 ? window[0] : nullptr;
        SDL_free(window);
        d.poll();  // Drain window creation events before injecting focus.
        SDL_SetKeyboardFocus(test_window);
        check(d.focused(), "test window has input focus");

        // (Vulkan's: one of no kind is OpenGL's on a Mac, which the offscreen driver there doesn't have.)
        SDL_Window* const other_window = SDL_CreateWindow("Unrelated window", 64, 64, SDL_WINDOW_HIDDEN | SDL_WINDOW_VULKAN);
        check(other_window != nullptr, "create an unrelated SDL window");
        if (other_window) {
            SDL_Event close{};
            close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
            close.window.windowID = SDL_GetWindowID(other_window);
            check(SDL_PushEvent(&close) && d.poll(), "another window can close without quitting the game");
            const SDL_WindowID other_id = SDL_GetWindowID(other_window);
            const SDL_WindowID game_id = SDL_GetWindowID(test_window);
            unsigned foreign_keys = 0, foreign_wheels = 0, game_keys = 0, game_wheels = 0;
            d.set_event_hook([&](const void* raw) {
                const auto& event = *static_cast<const SDL_Event*>(raw);
                if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_SPACE) {
                    if (event.key.windowID == other_id) ++foreign_keys;
                    if (event.key.windowID == game_id) ++game_keys;
                }
                if (event.type == SDL_EVENT_MOUSE_WHEEL) {
                    if (event.wheel.windowID == other_id) ++foreign_wheels;
                    if (event.wheel.windowID == game_id) ++game_wheels;
                }
                return false;
            });
            SDL_Event key{};
            key.type = SDL_EVENT_KEY_DOWN;
            key.key.windowID = other_id;
            key.key.key = SDLK_F11;
            const bool fullscreen = d.fullscreen();
            check(SDL_PushEvent(&key) && d.poll() && d.fullscreen() == fullscreen,
                  "F11 sent to a different window leaves the game window alone");
            if (d.fullscreen() != fullscreen) d.set_fullscreen(fullscreen);
            key.key.key = SDLK_SPACE;
            check(SDL_PushEvent(&key), "queue a key for the other window");
            key.key.windowID = game_id;
            check(SDL_PushEvent(&key), "queue a key for the game window");
            SDL_Event wheel{};
            wheel.type = SDL_EVENT_MOUSE_WHEEL;
            wheel.wheel.windowID = other_id;
            check(SDL_PushEvent(&wheel), "queue a scroll for the other window");
            wheel.wheel.windowID = game_id;
            check(SDL_PushEvent(&wheel), "queue a scroll for the game window");
            check(d.poll() && foreign_keys == 0 && game_keys == 1, "the game hook receives only its own keyboard input");
            check(foreign_wheels == 0 && game_wheels == 1, "the game hook receives only its own mouse input");
            d.set_event_hook({});
            SDL_DestroyWindow(other_window);
        }
        SDL_Event motion{};
        motion.type = SDL_EVENT_MOUSE_MOTION;
        motion.motion.windowID = SDL_GetWindowID(test_window);
        motion.motion.xrel = 8;
        SDL_SetKeyboardFocus(nullptr);
        check(SDL_PushEvent(&motion) && d.poll(), "process queued motion after focus loss");
        float dx = -1, dy = -1;
        d.mouse_delta(dx, dy);
        check(dx == 0 && dy == 0, "queued relative motion is suppressed once focus is lost");
        SDL_SetKeyboardFocus(test_window);

        namespace h = qilin::host;
        d.poll();
        const auto density = SDL_GetWindowPixelDensity(test_window);
        motion.motion.xrel = std::numeric_limits<float>::quiet_NaN();
        motion.motion.yrel = 3;
        check(SDL_PushEvent(&motion), "queue invalid movement on one axis");
        motion.motion.xrel = 2;
        motion.motion.yrel = 4;
        check(SDL_PushEvent(&motion) && d.poll(), "queue valid movement after the invalid event");
        d.mouse_delta(dx, dy);
        check(dx == 2 * density && dy == 7 * density,
              "nonfinite movement cannot erase other movement in the same poll");

        SDL_SetMouseFocus(test_window);
        d.poll();
        SDL_Event click{};
        click.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        click.button.windowID = SDL_GetWindowID(test_window);
        click.button.button = SDL_BUTTON_LEFT;
        click.button.x = 24;
        click.button.y = 36;
        check(SDL_PushEvent(&click), "queue a mouse press");
        click.type = SDL_EVENT_MOUSE_BUTTON_UP;
        check(SDL_PushEvent(&click) && d.poll(), "queue its release before polling");
        float px = 0, py = 0;
        check((d.buttons() & h::kPadClick) && d.mouse_moved(px, py),
              "a quick click supplies its own position and is visible for one poll");
        check(reaches(d, 0) && !(d.buttons() & h::kPadClick), "the quick click clears at the next poll");
        check(reaches(d, 0), "connected before the window: nothing held");
        SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, true);
        check(reaches(d, h::kPadA), "A (south) reaches the game: the pad was opened at start-up");
        check(d.pad_state(0).connected && (d.pad_state(0).buttons & h::kPadA) && !d.pad_state(1).connected,
              "the first controller to press a button is port A's");
        check(SDL_SetKeyboardFocus(nullptr), "remove SDL keyboard focus");
        d.poll();
        check(!d.focused() && d.buttons() == 0 && d.pad_state(0).connected && d.pad_state(0).buttons == 0,
              "an unfocused window suppresses input and keeps the assigned pad");
        check(SDL_SetKeyboardFocus(test_window) && reaches(d, h::kPadA), "a held button returns when the game regains focus");
        SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, false);
        SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_EAST, true);
        SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true);
        check(reaches(d, h::kPadB | h::kPadRB), "B and RB together");
        SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_EAST, false);
        SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false);
        check(reaches(d, 0), "pad is neutral before the tap");
        SDL_Event tap{};
        tap.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        tap.gbutton.which = first;
        tap.gbutton.button = SDL_GAMEPAD_BUTTON_WEST;
        check(SDL_PushEvent(&tap), "queue a gamepad press");
        tap.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
        check(SDL_PushEvent(&tap) && d.poll(), "queue both gamepad edges before polling");
        check((d.buttons() & h::kPadX) && (d.pad_state(0).buttons & h::kPadX),
              "a gamepad tap appears in both aggregate and per-port buttons");
        check(d.poll() && !(d.buttons() & h::kPadX) && !(d.pad_state(0).buttons & h::kPadX),
              "the gamepad tap expires at the next poll");
        SDL_Event trigger{};
        trigger.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
        trigger.gaxis.which = first;
        trigger.gaxis.axis = SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
        trigger.gaxis.value = 28000;
        check(SDL_PushEvent(&trigger), "queue a trigger squeeze");
        trigger.gaxis.value = 0;
        check(SDL_PushEvent(&trigger) && d.poll(), "release the trigger before polling");
        check((d.buttons() & h::kPadLT) && d.pad_state(0).lt > 0.8f && d.pad_state(0).rt == 0,
              "a quick trigger squeeze reaches both digital and analog input");
        check(d.poll() && !(d.buttons() & h::kPadLT) && d.pad_state(0).lt == 0,
              "the trigger squeeze expires at the next poll");
        SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, -32767);
        SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767);
        check(reaches(d, h::kPadLeft | h::kPadRT), "the left stick as the D-pad, the trigger as a button");
        SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, -15500);
        SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -1768);
        check(reaches(d, h::kPadLeft | h::kPadRT), "the menu retains its held stick direction and trigger through jitter");
        SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 0);
        SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768);
        check(reaches(d, 0), "let go");

        // A second controller, pressed: port B's, port A's staying where it is.
        const SDL_JoystickID other = attach_pad("Other virtual controller");
        SDL_Joystick* jo = SDL_OpenJoystick(other);
        SDL_SetJoystickVirtualButton(jo, SDL_GAMEPAD_BUTTON_NORTH, true);
        check(reaches(d, h::kPadY), "a second controller's button");
        check((d.pad_state(1).buttons & h::kPadY) && !(d.pad_state(0).buttons & h::kPadY), "the second controller to press is port B's");
        SDL_SetJoystickVirtualButton(jo, SDL_GAMEPAD_BUTTON_NORTH, false);
        check(reaches(d, 0), "let go of the second");
        // Port A's stick idle inside its dead zone, port B's all the way: the stick read is the one pushed furthest.
        SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 8000);
        SDL_SetJoystickVirtualAxis(jo, SDL_GAMEPAD_AXIS_LEFTX, 32767);
        bool pushed = false;
        for (int i = 0; i < 50 && !pushed; ++i) {
            d.poll();
            float x = 0, y = 0;
            d.left_stick(x, y);
            pushed = x > 0.99f;
            if (!pushed) SDL_Delay(5);
        }
        check(pushed, "the left stick pushed furthest is the one read");
        SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 0);
        SDL_SetJoystickVirtualAxis(jo, SDL_GAMEPAD_AXIS_LEFTX, 0);
        check(reaches(d, 0), "let go of both sticks");

        // Port A's unplugged, then another plugged in and pressed: it takes port A, port B's staying.
        SDL_CloseJoystick(j);
        SDL_DetachVirtualJoystick(first);
        d.poll();
        check(!d.pad_state(0).connected && d.pad_state(1).connected, "port A unplugged: port B's stays port B's");
        Rumble rumble;
        const SDL_JoystickID second = attach_pad("Second virtual controller", &rumble);
        SDL_Joystick* j2 = SDL_OpenJoystick(second);
        SDL_SetJoystickVirtualButton(j2, SDL_GAMEPAD_BUTTON_START, true);
        check(reaches(d, h::kPadStart), "a controller connected later is used");
        check((d.pad_state(0).buttons & h::kPadStart) && !(d.pad_state(1).buttons & h::kPadStart), "it takes the unplugged port A");
        d.rumble(0, 0.5f);
        d.poll();
        check(rumble.level.load() > 0, "rumble starts");
        for (int i = 0; i < 12; ++i) { d.rumble(0, 0.5f); SDL_Delay(40); d.poll(); }
        check(rumble.level.load() > 0, "constant strength renews the short lease");
        for (int i = 0; i < 100 && rumble.level.load(); ++i) { SDL_Delay(5); d.poll(); }
        check(rumble.level.load() == 0, "rumble stops after a stalled producer's lease expires");
        // On or off (the first pad's): off stops at once, without waiting for the lease.
        d.rumble(true);
        d.poll();
        check(rumble.level.load() > 0, "rumble turned on");
        d.rumble(false);
        d.poll();
        check(rumble.level.load() == 0, "rumble turned off stops at once");

        const SDL_JoystickID third = attach_pad("Third virtual controller"), fourth = attach_pad("Fourth virtual controller");
        SDL_Joystick* j3 = SDL_OpenJoystick(third);
        SDL_Joystick* j4 = SDL_OpenJoystick(fourth);
        SDL_SetJoystickVirtualButton(j3, SDL_GAMEPAD_BUTTON_SOUTH, true);
        SDL_SetJoystickVirtualButton(j4, SDL_GAMEPAD_BUTTON_EAST, true);
        for (int i = 0; i < 10; ++i) { d.poll(); SDL_Delay(5); }
        check(d.pad_state(2).connected && d.pad_state(3).connected, "four ports filled");
        const SDL_JoystickID late = attach_pad("Waiting controller attached first");
        SDL_Joystick* jl = SDL_OpenJoystick(late);
        const SDL_JoystickID waiting = attach_pad("Waiting controller pressed first");
        SDL_Joystick* jw = SDL_OpenJoystick(waiting);
        SDL_SetJoystickVirtualButton(jw, SDL_GAMEPAD_BUTTON_NORTH, true);
        for (int i = 0; i < 10; ++i) { d.poll(); SDL_Delay(5); }
        SDL_SetJoystickVirtualButton(jw, SDL_GAMEPAD_BUTTON_NORTH, false);
        SDL_SetJoystickVirtualButton(jl, SDL_GAMEPAD_BUTTON_BACK, true);
        d.poll();
        SDL_SetJoystickVirtualButton(jl, SDL_GAMEPAD_BUTTON_BACK, false);
        d.poll();
        SDL_CloseJoystick(j2);
        SDL_DetachVirtualJoystick(second);
        d.poll();
        for (int i = 0; i < 20 && !d.pad_state(0).connected; ++i) { d.poll(); SDL_Delay(5); }
        check(d.pad_state(0).connected, "the earlier press claims a free port before any new input");
        // SDL's Xbox mapping can give every virtual gamepad the same public
        // name. Identify the promoted device through its unique live input.
        SDL_SetJoystickVirtualButton(jw, SDL_GAMEPAD_BUTTON_NORTH, true);
        for (int i = 0; i < 20 && !(d.pad_state(0).buttons & h::kPadY); ++i) { d.poll(); SDL_Delay(5); }
        check((d.pad_state(0).buttons & h::kPadY) && !(d.pad_state(1).buttons & h::kPadY) &&
              !(d.pad_state(2).buttons & h::kPadY) && !(d.pad_state(3).buttons & h::kPadY),
              "the earliest press claims the freed port even when that controller connected later");
        check(d.pad_state(1).connected && d.pad_state(2).connected && d.pad_state(3).connected, "other controllers keep their ports");
        SDL_SetKeyboardFocus(nullptr);
        d.poll();
        check(!d.focused() && d.buttons() == 0 && d.pad_state(0).buttons == 0, "focus loss suppresses controller input");
        check(d.pad_state(0).connected && d.pad_state(0).controller_instance == waiting,
              "focus loss preserves the physical controller's connection ID");
        SDL_SetKeyboardFocus(test_window);
        check(reaches(d, h::kPadY | h::kPadA | h::kPadB), "focus restoration resumes held controller input");
        Rumble spare_rumble;
        const SDL_JoystickID spare = attach_pad("Unassigned rumble controller", &spare_rumble);
        d.poll();
        d.rumble(true);
        d.poll();
        check(spare_rumble.level.load() > 0, "global rumble reaches a controller without a port");
        d.reset_player_order();
        d.poll();
        check(spare_rumble.level.load() == 0, "resetting controller order stops rumble on unassigned controllers");
        SDL_DetachVirtualJoystick(spare);
        d.poll();

        // Give an assigned controller to the game's wheel reader. The next
        // waiting pad must be able to claim its port without an unplug.
        SDL_SetJoystickVirtualButton(j3, SDL_GAMEPAD_BUTTON_SOUTH, false);
        SDL_SetJoystickVirtualButton(j4, SDL_GAMEPAD_BUTTON_EAST, false);
        SDL_SetJoystickVirtualButton(jw, SDL_GAMEPAD_BUTTON_NORTH, false);
        d.poll();
        SDL_SetJoystickVirtualButton(jo, SDL_GAMEPAD_BUTTON_WEST, true);
        d.poll();
        SDL_SetJoystickVirtualButton(j3, SDL_GAMEPAD_BUTTON_SOUTH, true);
        SDL_SetJoystickVirtualButton(j4, SDL_GAMEPAD_BUTTON_EAST, true);
        SDL_SetJoystickVirtualButton(jw, SDL_GAMEPAD_BUTTON_NORTH, true);
        d.poll();
        check(d.pad_state(3).connected, "all four ports are occupied before the replacement queues");
        SDL_SetJoystickVirtualButton(jl, SDL_GAMEPAD_BUTTON_BACK, true);
        d.poll();
        const auto exclude = static_cast<uint32_t>(other);
        unsigned replacement_port = 4;
        for (unsigned port = 0; port < 4; ++port)
            if (d.pad_state(port).buttons & h::kPadX) replacement_port = port;
        check(replacement_port < 4, "the controller to be excluded has a port");
        d.set_pad_excluded([exclude](uint32_t id) { return id == exclude; });
        d.poll();
        check(replacement_port < 4 && d.pad_state(replacement_port).connected &&
                  (d.pad_state(replacement_port).buttons & h::kPadBack) && !(d.buttons() & h::kPadX),
              "a controller used as a wheel no longer takes up a gamepad port");
        SDL_CloseJoystick(j3);
        SDL_DetachVirtualJoystick(third);
        d.poll();
        d.set_pad_excluded({});
        d.poll();
        const auto has_wheel_on_port = [&] {
            for (unsigned port = 0; port < 4; ++port)
                if (d.pad_state(port).buttons & h::kPadX) return true;
            return false;
        };
        check((d.buttons() & h::kPadX) && !has_wheel_on_port(),
              "returning a wheel to gamepad input does not join on its stale press");
        SDL_SetJoystickVirtualButton(jo, SDL_GAMEPAD_BUTTON_WEST, false);
        for (int i = 0; i < 20 && (d.buttons() & h::kPadX); ++i) { d.poll(); SDL_Delay(5); }
        check(!(d.buttons() & h::kPadX), "returning controller releases its button");
        SDL_SetJoystickVirtualButton(jo, SDL_GAMEPAD_BUTTON_WEST, true);
        for (int i = 0; i < 20 && !has_wheel_on_port(); ++i) { d.poll(); SDL_Delay(5); }
        check(has_wheel_on_port(), "a fresh press on the returning controller can join");
        SDL_CloseJoystick(j4); SDL_CloseJoystick(jw);
        SDL_CloseJoystick(jo); SDL_CloseJoystick(jl);

        const SDL_JoystickID motion_first = attach_pad("First motion controller", nullptr, true);
        const SDL_JoystickID motion_second = attach_pad("Second motion controller", nullptr, true);
        SDL_Joystick* jm1 = SDL_OpenJoystick(motion_first);
        SDL_Joystick* jm2 = SDL_OpenJoystick(motion_second);
        float gx = 0, gy = 0, gz = 0;
        d.has_gyro();  // ask Display to enable the sensors on the next poll
        d.poll();
        check(jm1 && jm2 && d.has_gyro(), "the virtual motion sensors are available");
        if (jm1 && jm2) {
            const float bad[3] = {std::numeric_limits<float>::quiet_NaN(), 0, 0};
            const float good[3] = {0.5f, -1.0f, 2.0f};
            check(SDL_SendJoystickVirtualSensorData(jm1, SDL_SENSOR_GYRO, SDL_GetTicksNS(), bad, 3) &&
                      SDL_SendJoystickVirtualSensorData(jm2, SDL_SENSOR_GYRO, SDL_GetTicksNS(), good, 3),
                  "queue a nonfinite sample followed by a valid one on the other sensor");
            d.poll();
            check(d.gyro(gx, gy, gz) && gx == good[0] && gy == good[1] && gz == good[2],
                  "gyroscope input falls back to the first finite sample");
            check(SDL_SendJoystickVirtualSensorData(jm2, SDL_SENSOR_GYRO, SDL_GetTicksNS(), bad, 3),
                  "queue a nonfinite sample on both sensors");
            d.poll();
            check(!d.gyro(gx, gy, gz) && gx == 0 && gy == 0 && gz == 0,
                  "no finite gyroscope sample is reported as unavailable");
        }
        if (jm1) SDL_CloseJoystick(jm1);
        if (jm2) SDL_CloseJoystick(jm2);
        SDL_DetachVirtualJoystick(motion_first);
        SDL_DetachVirtualJoystick(motion_second);

        // Exercise the window-backed Vulkan path while this test owns a window.
        // Hiding a window must not count attempted uploads as presented frames.
        const uint8_t pixel[] = {0, 128, 255, 255};
        const auto show_pixel = [&] {
            for (int i = 0; i < 12; ++i) {
                d.poll();
                d.present(1, 1, pixel, 16.0f / 9.0f, 0);
                if (d.take_present_stats().presents) return true;
                SDL_Delay(5);
            }
            return false;
        };
        check(show_pixel(), "the Vulkan window accepts a frame");
        check(SDL_HideWindow(test_window), "hide the Vulkan window");
        d.poll();
        const auto frames = d.frame_times().size();
        d.present(1, 1, pixel, 16.0f / 9.0f, 0);
        check(d.take_present_stats().presents == 0 && d.frame_times().size() == frames, "hidden frames do not count");
        check(SDL_SetWindowSize(test_window, 640, 360) && SDL_ShowWindow(test_window), "resize and show the Vulkan window");
        check(show_pixel(), "presentation resumes after the window returns");
        check(d.frame_times().size() == frames, "time spent hidden does not become a frame interval");

        // The app may skip all draws while hidden. Send both visibility
        // events together without hiding the native test window.
        SDL_Event visibility{};
        visibility.window.windowID = SDL_GetWindowID(test_window);
        visibility.type = SDL_EVENT_WINDOW_HIDDEN;
        check(SDL_PushEvent(&visibility), "queue hide without an intervening present");
        visibility.type = SDL_EVENT_WINDOW_SHOWN;
        check(SDL_PushEvent(&visibility), "queue show before the same poll");
        const auto before_visibility_gap = d.frame_times().size();
        check(show_pixel() && d.frame_times().size() == before_visibility_gap,
              "a visibility gap with no draw is not counted as a slow frame");
        {
            // A phone's or an iPad's app out of the front: SDL tells only its event watches. The picture stood still for
            // the rest of an iPad's run after that.
            int kept = 0;
            d.set_background_step([&] { ++kept; });
            SDL_OnApplicationWillEnterBackground();
            SDL_OnApplicationDidEnterBackground();
            check(d.in_background() && kept == 1, "leaving the front: what is only in memory is kept at once, and once");
            d.poll();
            d.present(1, 1, pixel, 16.0f / 9.0f, 0);
            check(d.take_present_stats().presents == 0 && !d.focused(), "out of the front: no picture, no controls");
            SDL_OnApplicationWillEnterForeground();
            SDL_OnApplicationDidEnterForeground();
            check(!d.in_background() && show_pixel(), "in front again: the pictures go on");
            SDL_OnApplicationWillEnterBackground();
            SDL_OnApplicationDidEnterForeground();
            check(!d.in_background() && kept == 2 && show_pixel(), "a call over the game, and back before the next poll: the pictures go on");
            d.set_background_step({});
            // Away and back so fast that SDL tells nobody: only the window is another one (Android's, set here by hand).
            const unsigned remade = d.surfaces_remade();
            int another = 0;
            SDL_SetPointerProperty(SDL_GetWindowProperties(test_window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, &another);
            check(show_pixel() && show_pixel() && d.surfaces_remade() == remade + 1, "another native window, unannounced: another surface, once");
            SDL_ClearProperty(SDL_GetWindowProperties(test_window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER);
            check(show_pixel() && d.surfaces_remade() == remade + 1, "none just now: the surface stays");
            check(!d.take_low_memory(), "memory is asked for back: not yet");
            SDL_OnApplicationDidReceiveMemoryWarning();
            d.poll();
            check(d.take_low_memory() && !d.take_low_memory(), "memory is asked for back: known after a poll, and told once");
        }
        // A present that is dropped (its wait for the GPU, the previous
        // present or a swapchain image timed out, or the surface went out of
        // date) restarts timing, so on a loaded machine the frame after a
        // shown one can be a retry that rightly adds nothing. Check a pair
        // of presents that were both shown, with no poll (no window event)
        // between them, and retry the pair when the second was dropped.
        const auto consecutive_frames_count = [&] {
            for (int i = 0; i < 12; ++i) {
                if (!show_pixel()) return false;
                const auto before = d.frame_times().size();
                d.present(1, 1, pixel, 16.0f / 9.0f, 0);
                if (d.take_present_stats().presents) return d.frame_times().size() == before + 1;
                SDL_Delay(5);
            }
            return false;
        };
        check(consecutive_frames_count(), "consecutive visible frames still contribute to timing");

        // A renderer-owned image uses the two submission slots in the
        // window path. Also switch to an effect and back with work queued.
        h::Gpu& gpu = d.gpu();
        auto image = h::Image::create(gpu, 8, 8, VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        VkCommandPoolCreateInfo pci{};
        pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pci.queueFamilyIndex = gpu.family;
        VkCommandPool pool = VK_NULL_HANDLE;
        h::check(vkCreateCommandPool(gpu.device, &pci, nullptr, &pool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo cai{};
        cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        h::check(vkAllocateCommandBuffers(gpu.device, &cai, &cmd), "vkAllocateCommandBuffers");
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        h::check(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer");
        h::transition(cmd, image.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkClearColorValue blue{{0.0f, 0.5f, 1.0f, 1.0f}};
        const VkImageSubresourceRange colour{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &blue, 1, &colour);
        h::transition(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        h::check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        VkCommandBufferSubmitInfo command{};
        command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        command.commandBuffer = cmd;
        VkSubmitInfo2 submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos = &command;
        h::check(vkQueueSubmit2(gpu.queue, 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit2");
        const auto show_image = [&](uint64_t revision) {
            for (int attempt = 0; attempt < 12; ++attempt) {
                d.poll();
                if (d.present_image(image.image, image.view, 8, 8, 1.0f, 8, true, revision)) return true;
                SDL_Delay(5);
            }
            return false;
        };
        auto picture = d.picture();
        picture.low_latency = false;
        d.set_picture(picture);
        bool shown = true;
        for (uint64_t i = 1; i <= 6; ++i) shown &= show_image(i);
        check(shown, "the window presents consecutive renderer-owned frames");
        picture.smaa = true;
        d.set_picture(picture);
        check(show_image(7), "the window can enable effects after direct frames");
        picture.smaa = false;
        d.set_picture(picture);
        check(show_image(8) && show_image(9), "the window resumes direct frames after an effect");
        h::check(vkQueueWaitIdle(gpu.queue), "vkQueueWaitIdle");
        vkDestroyCommandPool(gpu.device, pool, nullptr);
        image.destroy(gpu);
    }
    check((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) != 0, "display destruction preserves another owner's audio");
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_Quit();  // the test's original video/gamepad references
    std::printf("padtest: %s\n", g_failures ? "FAILED" : "passed");
    return g_failures ? 1 : 0;
}
