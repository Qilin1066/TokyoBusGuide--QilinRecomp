// The window and presentation (display.hpp).
//
// Each present draws into the window's image (or, headless, the target)
// with dynamic rendering: black, then the picture through its look in the
// rectangle the scaling gives (after SMAA and FSR 1 where they're on:
// post.hpp), the second picture in its corner, then the overlay. Two
// submissions take turns, each with its own command buffer, fence and
// descriptor sets: a picture drawn on the GPU without effects is recorded
// while the one before may still be in flight; an uploaded picture, or one
// with effects (whose images are shared), waits for both.
#include "qilin/host/game_mode.hpp"
#include "qilin/host/display.hpp"
#include "qilin/host/refresh_rate.hpp"
#include "qilin/host/rumble.hpp"
#include "qilin/host/settings_storage.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <mutex>
#include <span>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

#include "phone_rumble.hpp"
#include "post.hpp"
#include "qilin/host/analog.hpp"
#include "qilin/host/app_front.hpp"
#include "qilin/host/controller_key.hpp"
#include "qilin/host/device_names.hpp"
#include "qilin/host/layout.hpp"
#include "qilin/host/linux_pads.hpp"
#include "qilin/host/vulkan.hpp"
#include "qilin/host/tilt.hpp"
#include "qilin/host/wheel.hpp"
#include "qilin/host/wheel_rest.hpp"
#include "qilin/host/window_place.hpp"
#include "qilin/host/window_watch.hpp"
#include "qilin/host/driver_ahead.hpp"
#include "shaders.inc"

#if defined(__linux__) && !defined(__ANDROID__)
#include <unistd.h>
#endif

namespace qilin::host {

namespace {
constexpr VkFormat kFrameFormat = VK_FORMAT_R8G8B8A8_UNORM;
using PresentClock = std::chrono::steady_clock;

struct GamepadButton {
    SDL_GamepadButton sdl;
    uint32_t bit;
};
static constexpr GamepadButton kGamepadButtons[] = {
    {SDL_GAMEPAD_BUTTON_DPAD_UP, kPadUp},         {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kPadDown},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kPadLeft},     {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kPadRight},
    {SDL_GAMEPAD_BUTTON_SOUTH, kPadA},            {SDL_GAMEPAD_BUTTON_EAST, kPadB},
    {SDL_GAMEPAD_BUTTON_WEST, kPadX},             {SDL_GAMEPAD_BUTTON_NORTH, kPadY},
    {SDL_GAMEPAD_BUTTON_START, kPadStart},        {SDL_GAMEPAD_BUTTON_BACK, kPadBack},
    {SDL_GAMEPAD_BUTTON_GUIDE, kPadGuide},        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kPadLB},
    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kPadRB},  {SDL_GAMEPAD_BUTTON_LEFT_STICK, kPadL3},
    {SDL_GAMEPAD_BUTTON_RIGHT_STICK, kPadR3},
    // (They weren't read at all: a back paddle or the Share button couldn't be bound.)
    {SDL_GAMEPAD_BUTTON_MISC1, kPadMisc},         {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, kPadP1},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, kPadP2},    {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, kPadP3},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, kPadP4},    {SDL_GAMEPAD_BUTTON_TOUCHPAD, kPadTouchpad},
};

// Keep a completed squeeze for one update; a trigger still held uses
// the current pressure instead of the highest pressure seen this poll.
int sampled_trigger(SDL_Gamepad* pad, SDL_GamepadAxis axis, int peak) {
    const int current = SDL_GetGamepadAxis(pad, axis);
    return current > 0 ? current : peak;
}

bool accepts_event(const SDL_Event& event, SDL_WindowID window) {
    if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST)
        return event.window.windowID == window;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: return event.key.windowID == window;
    case SDL_EVENT_TEXT_INPUT: return event.text.windowID == window;
    case SDL_EVENT_TEXT_EDITING: return event.edit.windowID == window;
    case SDL_EVENT_TEXT_EDITING_CANDIDATES: return event.edit_candidates.windowID == window;
    case SDL_EVENT_MOUSE_MOTION: return event.motion.windowID == window;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: return event.button.windowID == window;
    case SDL_EVENT_MOUSE_WHEEL: return event.wheel.windowID == window;
    default: return true;
    }
}

double window_refresh(SDL_Window* window) {
    if (!window) return 0.0;
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
    if (!mode) return 0.0;
    return display_refresh(mode->refresh_rate_numerator, mode->refresh_rate_denominator, mode->refresh_rate).hz();
}

std::chrono::nanoseconds wait_budget(double refresh) {
    // One refresh plus some scheduling slack. Limit the wait even when
    // the display is asleep, using a stale mode, or missing a refresh rate.
    // (The limit is a 20 Hz refresh's: at 40 ms, a 24 or 25 Hz television's
    // refresh outlasted it, and every wait for a picture timed out.)
    if (!(refresh > 0.0) || !std::isfinite(refresh)) refresh = 60.0;
    return std::chrono::nanoseconds(static_cast<int64_t>(std::clamp(1.25e9 / refresh, 8.0e6, 62.5e6)));
}

uint64_t remaining_ns(PresentClock::time_point deadline) {
    const auto now = PresentClock::now();
    return now < deadline ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count()) : 0;
}

#if !defined(QILIN_IOS)
VkSurfaceKHR make_sdl_surface(VkInstance instance, void* window) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(window), instance, nullptr, &s))
        die("cannot create a Vulkan surface for the window: %s", SDL_GetError());
    return s;
}
#else
// iPadOS and iOS: the window is a Metal one, and its surface is made from its
// layer here, so SDL never looks for a Vulkan library of its own (MoltenVK
// is linked in, and SDL's search would find volk's names first).
SDL_MetalView g_metal_view = nullptr;
VkSurfaceKHR make_metal_surface(VkInstance instance, void* window) {
    if (!g_metal_view) g_metal_view = SDL_Metal_CreateView(static_cast<SDL_Window*>(window));  // (kept: a lost surface is made again from it)
    if (!g_metal_view) die("cannot make a Metal view for the window: %s", SDL_GetError());
    VkMetalSurfaceCreateInfoEXT ci{VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT};
    ci.pLayer = static_cast<const CAMetalLayer*>(SDL_Metal_GetLayer(g_metal_view));
    if (!ci.pLayer) die("the window's Metal view has no layer: %s", SDL_GetError());
    VkSurfaceKHR s = VK_NULL_HANDLE;
    check(vkCreateMetalSurfaceEXT(instance, &ci, nullptr, &s), "vkCreateMetalSurfaceEXT");
    return s;
}
#endif

void need_format(const Gpu& gpu, VkFormat f, VkFormatFeatureFlags want, const char* what) {
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(gpu.physical, f, &p);
    if ((p.optimalTilingFeatures & want) != want) die("%s: the GPU can't use format %d for that", what, static_cast<int>(f));
}

struct Push {
    float lines[2];
    float scanlines, mask;
    float rows[3][4], power;  // the player's colours (post/grade.glsl)
};
static_assert(sizeof(Push) == 68);

VkShaderModule module(const Gpu& gpu, const uint32_t* words, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = words;
    VkShaderModule m;
    check(vkCreateShaderModule(gpu.device, &ci, nullptr, &m), "vkCreateShaderModule");
    return m;
}

// What the console says about controllers, so a player can see what SDL found.
void say(const char* format, ...) {
    va_list a;
    va_start(a, format);
    std::fputs(QILIN_APP ": ", stderr);
    std::vfprintf(stderr, format, a);
    std::fputc('\n', stderr);
    va_end(a);
    std::fflush(stderr);
}

// The present mode: FIFO with vsync (every driver has it; a variable-refresh display follows it).
// Without, on a variable-refresh display immediate, which keeps the display following each picture
// (mailbox turns that off on the desktop drivers: the display back at its fixed rate, frames shown
// unevenly); otherwise mailbox, which doesn't tear, else immediate.
VkPresentModeKHR present_mode(const std::vector<VkPresentModeKHR>& modes, bool vsync, bool variable_refresh) {
    const auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
    if (vsync) return VK_PRESENT_MODE_FIFO_KHR;
    if (variable_refresh && has(VK_PRESENT_MODE_IMMEDIATE_KHR)) return VK_PRESENT_MODE_IMMEDIATE_KHR;
    if (has(VK_PRESENT_MODE_MAILBOX_KHR)) return VK_PRESENT_MODE_MAILBOX_KHR;
    if (has(VK_PRESENT_MODE_IMMEDIATE_KHR)) return VK_PRESENT_MODE_IMMEDIATE_KHR;
    return VK_PRESENT_MODE_FIFO_KHR;
}

// Controllers there that this account may not read (Linux: no udev rule gives it the device), which
// SDL can't open and so doesn't mention: "my pad isn't found", with nothing said why.
std::vector<std::string> refused_pads() {
    std::vector<std::string> refused;
#if defined(__linux__) && !defined(__ANDROID__)
    std::string list;
    if (std::FILE* const f = std::fopen("/proc/bus/input/devices", "r")) {  // (no size to read it by)
        char part[4096];
        for (size_t got; (got = std::fread(part, 1, sizeof part, f)) > 0;) list.append(part, got);
        std::fclose(f);
    }
    for (const ListedPad& pad : listed_pads(list))
        if (access(("/dev/input/" + pad.event).c_str(), R_OK) != 0 && errno == EACCES &&
            std::find(refused.begin(), refused.end(), pad.name) == refused.end())
            refused.push_back(pad.name);
    // (One SDL reads another way, through its hidraw device, is there all the same.)
    int count = 0;
    SDL_JoystickID* const sticks = SDL_GetJoysticks(&count);
    if (count > 0) refused.clear();
    SDL_free(sticks);
#endif
    return refused;
}

// The player's own gamecontrollerdb.txt, beside the program or in the data folder.
void use_controller_db(const std::string& data_folder) {
#if defined(_WIN32)
    constexpr const char* kSeparator = "\\";  // (a long data folder is given as \\?\C:\..., where "/" separates nothing)
#else
    constexpr const char* kSeparator = "/";
#endif
    const char* const base = SDL_GetBasePath();
    std::string last;
    for (const std::string& folder : {std::string(base ? base : ""), data_folder}) {
        if (folder.empty()) continue;
        const std::string path = folder + (folder.back() == '/' || folder.back() == '\\' ? "" : kSeparator) + "gamecontrollerdb.txt";
        if (path == last || !SDL_GetPathInfo(path.c_str(), nullptr)) continue;
        last = path;
        // Read here, as the settings are: saved by Notepad as "Unicode" (UTF-16) SDL finds no layout in it, and
        // a UTF-8 mark at its beginning loses the first one.
        size_t size = 0;
        void* const bytes = SDL_LoadFile(path.c_str(), &size);
        const std::string text = bytes ? qilin::settings_io::text_as_utf8({static_cast<const char*>(bytes), size}) : std::string();
        SDL_free(bytes);
        const int added = !bytes ? -1 : text.empty() ? 0 : SDL_AddGamepadMappingsFromIO(SDL_IOFromConstMem(text.data(), text.size()), true);
        if (added < 0) say("controllers: gamecontrollerdb.txt can't be used: %s", SDL_GetError());
        else say("controllers: %d layouts from the %s gamecontrollerdb.txt", added, folder == data_folder ? "data folder's" : "program's");
    }
}

// The name each display has in the settings: SDL's, two alike numbered (device_names.hpp).
std::vector<std::pair<SDL_DisplayID, std::string>> named_displays() {
    std::vector<std::pair<SDL_DisplayID, std::string>> out;
    std::vector<std::string> names;
    int n = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&n)) {
        for (int i = 0; i < n; ++i)
            if (const char* name = SDL_GetDisplayName(ids[i])) out.emplace_back(ids[i], ""), names.emplace_back(name);
        SDL_free(ids);
    }
    names = numbered_names(std::move(names));
    for (size_t i = 0; i < out.size(); ++i) out[i].second = names[i];
    return out;
}

// Every joystick SDL sees, and whether it knows its layout (a gamepad).
void list_controllers() {
    int n = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&n);
    if (n == 0) say("controllers: none found (keyboard and mouse only). One plugged in later is picked up.");
    for (int i = 0; i < n; ++i) {
        const char* name = SDL_GetJoystickNameForID(ids[i]);
        say("controllers: \"%s\" (vendor %04x, product %04x)%s", name ? name : "?", SDL_GetJoystickVendorForID(ids[i]),
            SDL_GetJoystickProductForID(ids[i]),
            SDL_IsGamepad(ids[i]) ? "" : ": SDL doesn't know its button layout, so it can't be used as a pad (its line in a "
                                    "gamecontrollerdb.txt in the data folder or beside the program gives it one)");
    }
    SDL_free(ids);
    for (const std::string& name : refused_pads())
        say("controllers: %s is connected, but this account may not read it, so it isn't used; the steam-devices package has the udev "
            "rules that allow it", name.c_str());
}

SDL_DisplayID display_named(const std::string& name) {
    if (name.empty()) return SDL_GetPrimaryDisplay();
    for (const auto& [id, display] : named_displays())
        if (display == name) return id;
    SDL_Log("the settings' display \"%s\" isn't connected: using the main one", name.c_str());
    return SDL_GetPrimaryDisplay();
}

// A steering wheel or a throttle (pedals among them), even one SDL has a gamepad mapping for.
bool wheel_like(SDL_JoystickID id) {
    const SDL_JoystickType type = SDL_GetJoystickTypeForID(id);
    return type == SDL_JOYSTICK_TYPE_WHEEL || type == SDL_JOYSTICK_TYPE_THROTTLE;
}
}  // namespace

struct Display::Impl {
    std::array<bool, SDL_SCANCODE_COUNT> tapped_keys{};
    std::array<bool, SDL_SCANCODE_COUNT> consumed_keys{};
    SDL_MouseButtonFlags consumed_mouse = 0;
    SDL_MouseButtonFlags menu_mouse_buttons = 0;
    uint32_t menu_pad_buttons = 0;
    // D-pad bits held only by a stick (stick_as_dpad), not by any pad's d-pad: left out of what
    // binding a control takes, as play takes the d-pad's own buttons only.
    uint32_t stick_only_dpad = 0;

    // A picture to show: drawn by the caller (image), or uploaded (null: frame, or frame2 for the second).
    struct Src {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        uint32_t w = 0, h = 0;
        float aspect = 16.0f / 9.0f;
        uint32_t lines = 0;
        uint64_t revision = 0;  // a drawn image's contents (present_image's source_revision)
    };
    Options options;
    Picture picture;
    SDL_Window* window = nullptr;
    uint64_t cursor_activity_at = 0;
    bool cursor_idle_hidden = false;
    void show_idle_cursor(bool hidden) {
        if (hidden == cursor_idle_hidden) return;
        if (hidden ? SDL_HideCursor() : SDL_ShowCursor()) cursor_idle_hidden = hidden;
    }
    void cursor_activity() {
        cursor_activity_at = SDL_GetTicks();
        show_idle_cursor(false);
    }
    void update_idle_cursor() {
        const uint64_t now = SDL_GetTicks();
        const bool over = has_focus() && SDL_GetMouseFocus() == window;
        const bool held = SDL_GetMouseState(nullptr, nullptr) != 0;
        if (!over || held || mouse_captured) cursor_activity_at = now;
        show_idle_cursor(over && !held && !mouse_captured && now - cursor_activity_at >= 3000);
    }
    Gpu gpu;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swap_format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    std::vector<VkImage> swap_images;
    std::vector<VkImageView> swap_views;
    std::vector<VkSemaphore> rendered;  // one per swapchain image
    struct Submission {
        VkSemaphore acquired = VK_NULL_HANDLE;
        VkFence done = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE, set2 = VK_NULL_HANDLE;  // the picture's, the second's
    };
    static constexpr unsigned kSubmissionCount = 2;
    Submission submissions[kSubmissionCount];
    unsigned next_submission = 0;
    VkCommandPool pool = VK_NULL_HANDLE;

    Submission& latest_submission() { return submissions[next_submission ^ 1u]; }
    // Both submissions' fences, waited for together (a CPU upload or the effects' shared images).
    VkResult wait_all(uint64_t timeout_ns) {
        const VkFence fences[kSubmissionCount] = {submissions[0].done, submissions[1].done};
        return vkWaitForFences(gpu.device, kSubmissionCount, fences, VK_TRUE, timeout_ns);
    }
    Buffer staging;
    Image frame;      // the uploaded frame
    Buffer staging2;  // the second picture's, when it's uploaded
    Image frame2;
    Image target;     // headless: what's presented
    bool need_rebuild = false;
    bool vsync_built = true;  // the present mode the swapchain has
    bool low_latency_built = true;  // and its image count's rule
    bool vrr_built = false;         // ... and chosen for a variable-refresh display (present_mode)
    unsigned gpu_timeouts_in_a_row = 0;
    std::chrono::steady_clock::time_point first_gpu_timeout{};
    // set_live_resize's step, and whether it is running (never re-entered: it presents, and a
    // present can bring window events of its own).
    std::function<void()> live_step;
    bool in_live_step = false;
    static bool SDLCALL live_watch(void* user, SDL_Event* e) {
        Impl& w = *static_cast<Impl*>(user);
        if (e->type != SDL_EVENT_WINDOW_EXPOSED || e->window.data1 != 1 || !w.window || e->window.windowID != SDL_GetWindowID(w.window) ||
            !w.live_step || w.in_live_step)
            return true;
        w.in_live_step = true;
        w.live_step();
        w.in_live_step = false;
        return true;
    }
    bool live_watched = false;
    // Rebuilds for a suboptimal swapchain since the window last changed size:
    // a few, then it is used as it is (a surface that stays suboptimal would
    // otherwise cost a rebuild, with a wait for the GPU, every frame).
    unsigned suboptimal_rebuilds = 0;
    unsigned surfaces_lost = 0;  // in a row, without a present between
    FailingFor swapchain_refused;     // vkCreateSwapchainKHR's "not now"
    ShowWatch watch;                  // pictures that don't reach the window, for the log
    const char* why_not = nullptr;    // why build_swapchain made none; null: nothing is to be shown (minimised)
    std::chrono::steady_clock::time_point first_surface_loss{}, last_surface_loss{};  // the first and the last of those
    std::chrono::steady_clock::time_point hidden_next{};  // minimised: the next present's time
    bool fullscreen_changed = false;  // (take_fullscreen_changed)
    // iPadOS and Android: whether the app is in front (not in the background, nor another app's or the
    // system's view over it). Nothing is drawn or submitted while it isn't.
    AppFront front;
    SurfaceWindow surface_window;
    unsigned surfaces_remade = 0;
    // Android's; null elsewhere.
    const void* native_window() const { return SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr); }
    std::function<void()> on_background;  // (set_background_step)
    std::thread::id loop_thread;
    bool app_watched = false;
    std::atomic<bool> low_memory{false};  // take_low_memory
    VkFence leaving_fence = VK_NULL_HANDLE;  // (finish_gpu_work)
    bool leaving_pending = false;            // submitted, and not seen finished
    static bool SDLCALL app_watch(void* user, SDL_Event* event);
    bool finish_gpu_work(std::chrono::milliseconds limit);
    // With vsync, low latency and VK_KHR_present_wait: each present has an id,
    // and the next frame waits until the one before is on screen, so at most
    // one waits in the queue. 0: none yet on this swapchain.
    uint64_t present_id = 0, waitable_id = 0;
    std::chrono::nanoseconds present_budget = wait_budget(0.0);
    PresentStats present_stats;
    uint32_t buttons = 0;
    // Every controller SDL lists is opened (but wheels, unless
    // Options::wheels_as_pads): the first it lists can be a virtual pad or a
    // wheel's base, with the player's real one after it. Each takes a place
    // (port A, then B, C, D) when it first has a button pressed: the first
    // whose controller is unplugged, else the next. No one connected ever
    // moves up; an unplugged controller (known by its serial, or its kind and
    // name) takes its place back when it's plugged in again, unless another
    // has taken it meanwhile.
    static constexpr unsigned kPlaces = 4;
    struct Pad {
        SDL_Gamepad* pad = nullptr;
        SDL_JoystickID id = 0;
        std::string key;
        Display::PadState state;  // as of the last poll
        uint32_t buttons = 0;     // with the stick's ways and the triggers as buttons
        uint32_t pressed = 0;     // button-down events collected for this poll
        int trigger_tap_l = 0, trigger_tap_r = 0;
        uint32_t analog_held = 0; // separate from the physical D-pad's buttons
        RumbleOutput rumble;
        bool awaiting_release = false;
        uint64_t join_order = 0;  // first observed press, including while all ports are occupied
        bool gyro = false;      // it has a gyroscope, and it is on
        bool gyro_tried = false;
        bool accelerometer = false, accelerometer_on = false;  // (read_tilt)
        TiltHand hand;
        bool excluded = false;  // the game reads it some other way (set_pad_excluded), as of the last poll
        uint32_t consumed_buttons = 0, menu_tapped = 0;
    };
    std::vector<Pad> pads;
    uint64_t next_pad_scan = 0;
    std::set<SDL_JoystickID> unopenable_pads;  // SDL lists them but won't open them: said once
    std::map<std::string, std::string> last_paths;
    uint64_t next_join_order = 0;
    std::vector<std::string> joined;  // the places' controllers, by key, in the order they joined
    std::function<bool(uint32_t)> pad_excluded;  // set_pad_excluded's
    mutable bool gyro_wanted = false;  // gyro() or has_gyro() asked: the pads' gyroscopes are turned on (not before)
    bool log_input = false;    // QILIN_INPUT_LOG: every change of the buttons
    uint32_t logged = 0;
    // The controllers from a display to the one made in its place (Display::leave_pads).
    struct KeptPads {
        std::vector<Pad> pads;
        std::vector<std::string> joined;
        std::map<std::string, std::string> last_paths;
        std::set<SDL_JoystickID> unopenable_pads;
        std::vector<SDL_JoystickID> mapped_wheels;
        std::function<bool(uint32_t)> pad_excluded;
        uint64_t next_join_order = 0;
        unsigned deadzone = 25;
    };
    static std::optional<KeptPads>& kept_pads() {
        static std::optional<KeptPads> kept;
        return kept;
    }
    bool pads_left = false;  // left for the next display: SDL's gamepads aren't stopped with this one
    void let_go_of_card();

    void open_pad(SDL_JoystickID id, bool announce_wheel = true) {
        for (const Pad& p : pads)
            if (p.id == id) return;
        if (!options.wheels_as_pads && wheel_like(id)) {
            const char* name = SDL_GetJoystickNameForID(id);
            if (announce_wheel)
                say("controllers: \"%s\" is a steering wheel (or pedals): read as the wheel, not as a pad", name ? name : "a controller");
            return;
        }
        SDL_Gamepad* pad = SDL_OpenGamepad(id);
        if (!pad) {
            // Said once per controller: the scan asks again every second (a pad another
            // program holds for itself filled the log with a line a second).
            if (unopenable_pads.insert(id).second)
                say("controllers: can't open \"%s\": %s", SDL_GetGamepadNameForID(id) ? SDL_GetGamepadNameForID(id) : "?", SDL_GetError());
            return;
        }
        char guid[33]{};
        SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof guid);
        const char* identity = SDL_GetGamepadSerial(pad);
        std::string key = std::string(guid) + ":s:";
        if (!identity || !*identity) identity = SDL_GetGamepadName(pad), key = std::string(guid) + ":n:";
        constexpr char hex[] = "0123456789abcdef";
        if (identity)
            for (const unsigned char* at = reinterpret_cast<const unsigned char*>(identity); *at; ++at) key += hex[*at >> 4], key += hex[*at & 15];
        std::vector<std::string> open;
        open.reserve(pads.size());
        for (const Pad& existing : pads) open.push_back(existing.key);
        const char* path = SDL_GetGamepadPath(pad);
        key = controller_key(key, path, open, last_paths);
        if (path && *path) last_paths[key] = path;
        Pad entry;
        entry.pad = pad, entry.id = id, entry.key = key;
        pads.push_back(std::move(entry));
        const char* name = SDL_GetGamepadName(pad);
        const int place = place_of(key);
        if (place >= 0) say("controllers: \"%s\" is back, on port %c", name ? name : "a controller", 'A' + place);
        else say("controllers: \"%s\" connected (press a button and it takes the next port)", name ? name : "a controller");
    }
    void close_pad(SDL_JoystickID id) {
        for (size_t i = 0; i < pads.size(); ++i)
            if (pads[i].id == id) {
                const char* name = SDL_GetGamepadName(pads[i].pad);
                say("controllers: \"%s\" disconnected", name ? name : "the controller");
                SDL_RumbleGamepad(pads[i].pad, 0, 0, 0);
                SDL_CloseGamepad(pads[i].pad);
                pads.erase(pads.begin() + static_cast<std::ptrdiff_t>(i));
                return;
            }
    }
    void close_disconnected_pads() {
        for (size_t i = pads.size(); i > 0;) {
            --i;
            if (!SDL_GamepadConnected(pads[i].pad)) close_pad(pads[i].id);
        }
    }

    void refresh_gamepads(bool force_scan) {
        close_disconnected_pads();
        if (force_scan || SDL_GetTicks() >= next_pad_scan) open_all_pads(false);
    }

    // Wheels given a layout this run (wheel.hpp), by id: each is made once. SDL lists many wheels only
    // as joysticks: without one they couldn't be played with at all.
    std::vector<SDL_JoystickID> mapped_wheels;
    void map_wheel(SDL_JoystickID id) {
        if (SDL_IsGamepad(id) || SDL_GetJoystickTypeForID(id) != SDL_JOYSTICK_TYPE_WHEEL) return;
        if (std::find(mapped_wheels.begin(), mapped_wheels.end(), id) != mapped_wheels.end()) return;
        mapped_wheels.push_back(id);
        SDL_Joystick* j = SDL_OpenJoystick(id);
        if (!j) {
            const char* name = SDL_GetJoystickNameForID(id);
            say("controllers: can't open the steering wheel \"%s\": %s", name ? name : "?", SDL_GetError());
            return;
        }
        const int axes = std::max(SDL_GetNumJoystickAxes(j), 0), button_count = std::max(SDL_GetNumJoystickButtons(j), 0);
        const int hats = std::max(SDL_GetNumJoystickHats(j), 0);
        const std::vector<int16_t> rest = axes_at_rest(j);
        const char* name = SDL_GetJoystickName(j);
        const std::string wheel_name = name ? name : "";
        SDL_CloseJoystick(j);
        char guid[33]{};
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof guid);
        if (SDL_AddGamepadMapping(wheel_mapping(guid, wheel_name, axes, button_count, hats, rest).c_str()) < 0)
            say("controllers: the steering wheel \"%s\" can't be given a layout: %s", wheel_name.c_str(), SDL_GetError());
        else
            say("controllers: \"%s\" is a steering wheel (%d axes, %d buttons): the wheel steers as the left stick, its pedals are the triggers",
                wheel_name.c_str(), axes, button_count);
    }
    void map_wheels() {
        if (!options.wheels_as_pads) return;
        int n = 0;
        if (SDL_JoystickID* ids = SDL_GetJoysticks(&n)) {
            for (int i = 0; i < n; ++i) map_wheel(ids[i]);
            std::erase_if(mapped_wheels, [&](SDL_JoystickID gone) { return std::find(ids, ids + n, gone) == ids + n; });
            SDL_free(ids);
        }
    }

    void open_all_pads(bool announce_wheel = true) {
        next_pad_scan = SDL_GetTicks() + 1000;
        map_wheels();
        int n = 0;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
            for (int i = 0; i < n; ++i) open_pad(ids[i], announce_wheel);
            // A controller gone is forgotten: plugged in again, it is a new one.
            std::erase_if(unopenable_pads, [&](SDL_JoystickID gone) { return std::find(ids, ids + n, gone) == ids + n; });
            SDL_free(ids);
        }
    }
    int place_of(const std::string& key) const {
        const auto it = std::find(joined.begin(), joined.end(), key);
        return it == joined.end() ? -1 : static_cast<int>(it - joined.begin());
    }
    Pad* at_place(unsigned place) {
        if (place >= joined.size()) return nullptr;
        for (Pad& p : pads)
            if (!p.excluded && p.key == joined[place]) return &p;
        return nullptr;
    }
    const Pad* at_place(unsigned place) const { return const_cast<Impl*>(this)->at_place(place); }
    void join_waiting_pads() {
        for (unsigned place = 0; place < kPlaces; ++place) {
            if (at_place(place)) continue;
            Pad* waiting = nullptr;
            for (Pad& pad : pads) {
                if (pad.excluded || !pad.join_order || place_of(pad.key) >= 0) continue;
                if (!waiting || pad.join_order < waiting->join_order) waiting = &pad;
            }
            if (!waiting) break;
            if (place == joined.size()) joined.push_back(waiting->key);
            else joined[place] = waiting->key;
            const char* name = SDL_GetGamepadName(waiting->pad);
            say("controllers: \"%s\" works (buttons 0x%x): port %c", name ? name : "the controller",
                waiting->buttons, char('A' + place));
        }
    }
    bool has_focus() const {
        if (!window) return true;
#if defined(QILIN_IOS)
        return !front.away();  // the app's only window has the input whenever the app is in front
#else
        return (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0;
#endif
    }
    // A pad's rumble, 0 to 1 a motor: asked of it a third of a second at a time, renewed every 100 ms while it's on
    // (so a program that stops stops the rumble), and nothing while another window has the focus.
    void rumble_pad(Pad& p, float low, float high) {
        if (!has_focus() || p.excluded || !std::isfinite(low) || !std::isfinite(high)) low = high = 0.0f;
        const auto level = [](float v) { return static_cast<uint16_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f)); };
        const uint16_t lo = level(low), hi = level(high);
        p.rumble.update(SDL_GetTicks(), lo, hi, [&](Uint16 low_motor, Uint16 high_motor) {
            return SDL_RumbleGamepad(p.pad, low_motor, high_motor, low_motor || high_motor ? 300 : 0);
        });
    }
    float stick_x = 0, stick_y = 0, left_x = 0, left_y = 0;  // the sticks, dead zone removed, y up
    float left_trigger = 0, right_trigger = 0;
    unsigned deadzone = 25;  // the sticks' (set_stick_deadzone)
    float gyro[3] = {};      // rad/s
    bool gyro_ready = false;
    // The tilt (read_tilt): the phone's own accelerometer, opened as it is first wanted.
    bool tilt_wanted = false, device_sensor_asked = false, sensors_started = false;
    SDL_Sensor* device_sensor = nullptr;
    TiltHand device_hand;
    float device_tilt = 0;
    void read_device_tilt() {
        device_tilt = 0;
#if defined(__ANDROID__) || defined(QILIN_IOS)
        if (!tilt_wanted) {
            if (device_sensor) SDL_CloseSensor(std::exchange(device_sensor, nullptr));  // (it costs the battery)
            device_sensor_asked = false;
            return;
        }
        if (!std::exchange(device_sensor_asked, true)) {
            if (!sensors_started) sensors_started = SDL_InitSubSystem(SDL_INIT_SENSOR);
            int n = 0;
            if (SDL_SensorID* const ids = sensors_started ? SDL_GetSensors(&n) : nullptr) {
                for (int i = 0; i < n && !device_sensor; ++i)
                    if (SDL_GetSensorTypeForID(ids[i]) == SDL_SENSOR_ACCEL) device_sensor = SDL_OpenSensor(ids[i]);
                SDL_free(ids);
            }
            say(device_sensor ? "controllers: this device's tilt is read" : "controllers: this device can't say how it is tilted");
        }
        float at[3]{};
        if (!device_sensor || !SDL_GetSensorData(device_sensor, at, 3)) return;
        // (SDL's orientations as quarter turns to the left from upright.)
        const auto quarters = [](SDL_DisplayOrientation o) {
            return o == SDL_ORIENTATION_LANDSCAPE ? 1 : o == SDL_ORIENTATION_PORTRAIT_FLIPPED ? 2 : o == SDL_ORIENTATION_LANDSCAPE_FLIPPED ? 3 : 0;
        };
        const SDL_DisplayID screen = SDL_GetDisplayForWindow(window);
        turn_to_screen(at[0], at[1], quarters(SDL_GetCurrentDisplayOrientation(screen)) - quarters(SDL_GetNaturalDisplayOrientation(screen)) + 4);
        device_tilt = device_hand.follow(tilt_of(at[0], at[1], at[2]), SDL_GetTicks());
#endif
    }
    void read_pad_tilt(Pad& pad) {
        if (tilt_wanted != pad.accelerometer_on) {
            pad.accelerometer_on = tilt_wanted;
            pad.accelerometer = SDL_GamepadHasSensor(pad.pad, SDL_SENSOR_ACCEL) &&
                                SDL_SetGamepadSensorEnabled(pad.pad, SDL_SENSOR_ACCEL, tilt_wanted) && tilt_wanted;
        }
        float at[3]{};
        pad.state.tilt = pad.accelerometer && SDL_GetGamepadSensorData(pad.pad, SDL_SENSOR_ACCEL, at, 3)
                             ? pad.hand.follow(tilt_of(at[0], at[1], at[2]), SDL_GetTicks()) : 0.0f;
    }
    PhoneRumble phone_motor{say};
    bool gameplay_release_pending = false;
    Uint64 release_since = 0;  // when the wait began that is going on (0: not yet)
    bool moved = false;
    float mouse_x = 0, mouse_y = 0;  // window pixels
    float mouse_dx = 0, mouse_dy = 0;  // moved since the last poll, window pixels
    bool mouse_right = false;
    bool mouse_captured = false;
    float pic_x = 0, pic_y = 0, pic_w = 1, pic_h = 1;  // the picture's place, last present
    std::function<bool(const void*)> hook;
    std::function<void(VkCommandBuffer)> overlay;
    // read_window_next's: who gets the next presented picture; whether the swapchain's images can be copied from
    // (asked of the swapchain once a read is first wanted: until then it's made as it always was).
    using WindowReader = std::function<void(std::vector<uint8_t>, uint32_t, uint32_t)>;
    std::vector<WindowReader> window_readers;
    uint64_t window_read_epoch = 0;
    bool window_closed = false, closed_by_player = false;

    void finish_window_reads(std::vector<WindowReader>& readers, uint64_t epoch,
                             std::vector<uint8_t> pixels, uint32_t width, uint32_t height) {
        if (pixels.empty()) width = height = 0;
        for (size_t i = 0; i < readers.size() && epoch == window_read_epoch; ++i) {
            if (window_closed) readers[i]({}, 0, 0);
            else if (i + 1 == readers.size()) readers[i](std::move(pixels), width, height);
            else readers[i](pixels, width, height);
        }
        readers.clear();
    }

    void close_window_reads() {
        window_closed = true;
        auto readers = std::exchange(window_readers, {});
        finish_window_reads(readers, window_read_epoch, {}, 0, 0);
    }
    bool want_copyable = false, swap_copyable = false, built_for_copy = false;

    // The picture's drawing.
    VkShaderModule vert = VK_NULL_HANDLE, plain = VK_NULL_HANDLE, crt = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    VkSampler linear = VK_NULL_HANDLE, nearest = VK_NULL_HANDLE;
    VkFormat pipeline_format = VK_FORMAT_UNDEFINED;
    VkPipeline pipelines[4] = {};  // by Look, then those with the player's colours (Picture::brightness and the rest)
    Colours colours;               // colours_of(picture)
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;  // (set_pipeline_cache)
    Post post;  // SMAA and FSR 1 before the look, when the settings ask (post.hpp)

    // What was shown last (present_again): any picture, and the last uploaded one. frame and frame2 hold what was
    // last uploaded, ready to sample (the copy is recorded with the drawing that first shows it).
    Src last, last_second;
    bool last_had_second = false, shown_any = false;
    bool headless_pixels_ready = false;
    Src last_upload, last_upload_second;
    bool last_upload_had_second = false, uploaded_any = false;
    uint64_t upload_revision = 0;  // the uploaded frame's contents (SMAA's and FSR's results kept while it stays)
    // The second picture: its width as a fraction of the window's (0: not shown), and where it was drawn last.
    float inset_fraction = 0;
    Rect inset{};
    FrameTimes times;
    std::string mode_note;  // what fullscreen chose, and why (even_mode)
    SDL_DisplayID mode_display = 0;  // the display it was chosen for (0: not full screen)
    std::chrono::steady_clock::time_point last_new{};  // when the last new picture was presented
    bool counting = false;                            // last_new is set
    void count_new(std::chrono::steady_clock::time_point now) {  // a new picture was presented
        if (counting) times.add(std::chrono::duration<double, std::milli>(now - last_new).count());
        last_new = now, counting = true;
    }

    // The queue's lock (set_queue_lock), held for what follows; none if there is no lock.
    std::mutex* queue_lock = nullptr;
    std::unique_lock<std::mutex> lock_queue() { return queue_lock ? std::unique_lock<std::mutex>(*queue_lock) : std::unique_lock<std::mutex>(); }
    void wait_idle(const char* why) {
        const auto q = lock_queue();
        check(vkDeviceWaitIdle(gpu.device), why);
    }

    bool show(Src main, const Src* second, const uint8_t* rgba, const uint8_t* rgba2, bool new_picture = false);
    void fullscreen_on(bool on, SDL_DisplayID display);
    // An uploaded picture's pixels into its staging buffer, the image made at its size (the copy is recorded later).
    void stage(Buffer& buffer, Image& im, uint32_t width, uint32_t height, const uint8_t* rgba) {
        const VkDeviceSize bytes = VkDeviceSize{width} * height * 4;
        if (buffer.size < bytes) {
            buffer.destroy(gpu);
            buffer = Buffer::host_visible(gpu, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        }
        if (im.width != width || im.height != height) {
            im.destroy(gpu);
            im = Image::create(gpu, width, height, kFrameFormat, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        }
        std::memcpy(buffer.mapped, rgba, size_t(bytes));
    }

    void make_drawing() {
        vert = module(gpu, kPresentVert, sizeof kPresentVert);
        plain = module(gpu, kPlainFrag, sizeof kPlainFrag);
        crt = module(gpu, kCrtFrag, sizeof kCrtFrag);
        VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo sli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sli.bindingCount = 1;
        sli.pBindings = &b;
        check(vkCreateDescriptorSetLayout(gpu.device, &sli, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
        VkPushConstantRange pr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &set_layout;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pr;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &layout), "vkCreatePipelineLayout");
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSubmissionCount * 2};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = kSubmissionCount * 2;
        dpi.poolSizeCount = 1;
        dpi.pPoolSizes = &size;
        check(vkCreateDescriptorPool(gpu.device, &dpi, nullptr, &dpool), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = dpool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout;
        for (Submission& slot : submissions) {
            check(vkAllocateDescriptorSets(gpu.device, &ai, &slot.set), "vkAllocateDescriptorSets");
            check(vkAllocateDescriptorSets(gpu.device, &ai, &slot.set2), "vkAllocateDescriptorSets");
        }
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &linear), "vkCreateSampler");
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &nearest), "vkCreateSampler");
    }

    void destroy_pipelines() {
        for (VkPipeline& p : pipelines) {
            if (p) vkDestroyPipeline(gpu.device, p, nullptr);
            p = VK_NULL_HANDLE;
        }
    }

    // The two looks' pipelines, for the format drawn into.
    void make_pipelines(VkFormat format) {
        if (format == pipeline_format) return;
        destroy_pipelines();
        pipeline_format = format;
        for (unsigned which = 0; which < 2; ++which) pipelines[which] = build_pipeline(format, which, false);
    }
    VkPipeline build_pipeline(VkFormat format, unsigned which, bool graded) {
        VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                  {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].pName = "main";
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &att;
        const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &format;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &ds;
        pci.layout = layout;
        stages[1].module = which ? crt : plain;
        const VkBool32 with_colours = graded ? VK_TRUE : VK_FALSE;  // GRADED (shaders/post/grade.glsl)
        const VkSpecializationMapEntry entry{0, 0, sizeof with_colours};
        const VkSpecializationInfo constants{1, &entry, sizeof with_colours, &with_colours};
        stages[1].pSpecializationInfo = &constants;
        VkPipeline made = VK_NULL_HANDLE;
        check(vkCreateGraphicsPipelines(gpu.device, pipeline_cache, 1, &pci, nullptr, &made), "vkCreateGraphicsPipelines");
        return made;
    }
    // A look's, with the player's colours if they are any: those are made when first asked for.
    VkPipeline look_pipeline(unsigned which) {
        VkPipeline& p = pipelines[which + (colours.any ? 2u : 0u)];
        if (!p) p = build_pipeline(pipeline_format, which, colours.any);
        return p;
    }

    void destroy_views() {
        for (VkImageView v : swap_views) vkDestroyImageView(gpu.device, v, nullptr);
        swap_views.clear();
    }

    void destroy_swapchain() {
        destroy_views();
        if (swapchain) vkDestroySwapchainKHR(gpu.device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
        swap_images.clear();
        for (VkSemaphore s : rendered) vkDestroySemaphore(gpu.device, s, nullptr);
        rendered.clear();
        waitable_id = 0;  // ids belong to a swapchain
    }

    // The window's surface is gone (the display driver restarted, the window
    // moved to a display another adapter drives): a new one, and a swapchain
    // on it at the next present. (From Mario Kart: Double Dash!!'s host.)
    // Not with the queue's lock held: it takes it itself.
    // `left`: the app is back in front (Android), and the surface may belong to a window that is gone: no fault.
    void recreate_surface(bool left = false) {
        // Given up on only after some seconds of it: a display that is plugged in or changes mode
        // can take a second or two, and the retries came a frame apart (five in 80 ms ended the
        // game). Each retry after the first waits a little, so they don't spin. Some seconds since
        // the last: the window was minimised or the computer asleep, which isn't time of trying.
        const auto now = std::chrono::steady_clock::now();
        if (left || now - last_surface_loss > std::chrono::seconds(5)) surfaces_lost = 0;
        if (++surfaces_lost == 1) first_surface_loss = now;
        else if (surfaces_lost > 5 && now - first_surface_loss > std::chrono::seconds(30))
            die("the window's Vulkan surface is lost again and again: the display driver may have stopped");
        else std::this_thread::sleep_for(std::chrono::milliseconds(100));
        last_surface_loss = std::chrono::steady_clock::now();
        wait_idle("vkDeviceWaitIdle before surface recreation");
        destroy_swapchain();
        if (surface) vkDestroySurfaceKHR(gpu.instance, surface, nullptr);
        surface = VK_NULL_HANDLE;
        need_rebuild = true;
        waitable_id = 0;
        ++surfaces_remade;
        surface_window.made_on(native_window());  // (before: one that changes meanwhile is seen at the next picture)
#if defined(QILIN_IOS)
        surface = make_metal_surface(gpu.instance, window);
#else
        // (None to be had while a driver restarts: asked again at the next picture, build_swapchain, within
        // the half minute above. It ended the game. From Wii Fit's.)
        if (!SDL_Vulkan_CreateSurface(window, gpu.instance, nullptr, &surface)) {
            surface = VK_NULL_HANDLE;
            if (surfaces_lost == 1) say("the window's surface can't be made yet: %s", SDL_GetError());
            return;
        }
#endif
        VkBool32 can = VK_FALSE;
        const VkResult asked = vkGetPhysicalDeviceSurfaceSupportKHR(gpu.physical, gpu.family, surface, &can);
        if (asked == VK_ERROR_SURFACE_LOST_KHR) return;  // (lost again already: the next picture's to make)
        check(asked, "vkGetPhysicalDeviceSurfaceSupportKHR");
        if (!can) die("%s can't show the window any more (it is on a display another graphics adapter drives?)", gpu.name.c_str());
        suboptimal_rebuilds = 0;
        if (left) return;
        if (surfaces_lost <= 5) say("the window's surface was lost: made again");
        else if (surfaces_lost == 6) say("the window's surface keeps being lost: trying for half a minute");
    }

    // A picture that didn't reach the window, for the log.
    bool not_shown(const char* why) {
        if (const std::string said = watch.missed(std::chrono::steady_clock::now(), why); !said.empty()) say("display: %s", said.c_str());
        return false;
    }

    // Minimised, nothing is shown and a present returns at once: wait as a
    // 59.94 Hz display would, so the menu's loop doesn't spin (it is
    // otherwise paced by the display).
    void wait_hidden() {
        constexpr auto kPeriod = std::chrono::nanoseconds(16'683'350);
        const auto now = std::chrono::steady_clock::now();
        hidden_next += kPeriod;
        if (hidden_next <= now) hidden_next = now + kPeriod;  // do not burst through missed ticks
        std::this_thread::sleep_until(hidden_next);
    }

    // A surface query's or swapchain call's result: true if it went through. A lost surface is made again, and an
    // out-of-date one asks for a rebuild, both at the next present (the swapchain isn't there meanwhile); anything
    // else stops with the call's name. Not with the queue's lock held (recreate_surface). (From 18 Wheeler's host.)
    bool surface_ready(VkResult result, const char* operation) {
        if (result == VK_ERROR_SURFACE_LOST_KHR) {
            why_not = "the window's surface is lost";
            recreate_surface();
            return false;
        }
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_INCOMPLETE) {
            why_not = "the window's images are out of date as soon as they are made";
            need_rebuild = true;
            return false;
        }
        check(result, operation);
        return true;
    }

    // The window's pixel format. It doesn't depend on the window's size, so it is chosen even
    // while the window is minimised: the settings menu makes its pipeline for it at start-up,
    // which a minimised start used to leave VK_FORMAT_UNDEFINED. A surface that offers no
    // format at all can't be drawn to: stop rather than wait for one for ever.
    bool choose_format(VkSurfaceFormatKHR& chosen) {
        uint32_t n = 0;
        if (!surface_ready(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.physical, surface, &n, nullptr),
                           "vkGetPhysicalDeviceSurfaceFormatsKHR")) return false;
        if (!n) die("the window's surface offers no pixel format (the graphics driver's fault: update it)");
        std::vector<VkSurfaceFormatKHR> formats(n);
        if (!surface_ready(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.physical, surface, &n, formats.data()),
                           "vkGetPhysicalDeviceSurfaceFormatsKHR")) return false;
        if (!n) die("the window's surface offers no pixel format (the graphics driver's fault: update it)");
        formats.resize(n);
        chosen = formats.front();
        for (const auto& f : formats)
            if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
                f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
                chosen = f;
        // Keep the overlay format when available to avoid rebuilding its pipeline. In the plain colour space
        // only: the first entry with the format can be the display's HDR one, the whole picture in wrong colours.
        if (overlay && swap_format != VK_FORMAT_UNDEFINED && chosen.format != swap_format) {
            const auto current = std::find_if(formats.begin(), formats.end(), [&](const auto& format) {
                return format.format == swap_format && format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            });
            if (current != formats.end()) chosen = *current;
        }
        swap_format = chosen.format;
        need_format(gpu, swap_format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT, "the window's pixel format");
        return true;
    }

    // False if there is no swapchain to present to for now: minimised (the format is chosen all the same), or the
    // surface lost or out of date while building (made again or rebuilt at the next present).
    bool build_swapchain() {
        need_rebuild = true;
        why_not = nullptr;
        if (!surface) {  // (none could be made when the last was lost)
            why_not = "the system gives no surface for the window";
            recreate_surface();
            if (!surface) return false;
        }
        VkSurfaceFormatKHR chosen{};
        if (!choose_format(chosen)) return false;
        int w = 0, h = 0;
        if (!SDL_GetWindowSizeInPixels(window, &w, &h) || w <= 0 || h <= 0) return false;  // minimised
        VkSurfaceCapabilitiesKHR caps;
        if (!surface_ready(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu.physical, surface, &caps),
                           "vkGetPhysicalDeviceSurfaceCapabilitiesKHR")) return false;
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) die("the window's surface can't be drawn into");
        VkExtent2D size = caps.currentExtent;
        if (size.width == UINT32_MAX) {
            size = {std::clamp(static_cast<uint32_t>(w), caps.minImageExtent.width, caps.maxImageExtent.width),
                    std::clamp(static_cast<uint32_t>(h), caps.minImageExtent.height, caps.maxImageExtent.height)};
        } else if (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
            // Android gives a turned surface's size as the screen's own (a phone's portrait) way round: drawn
            // unturned (the identity below), the images are the window's way round (landscape), or the
            // compositor squeezes a portrait picture into the landscape window. Which way the window is
            // decides, so a system that already gives it turned is left as it is. (From Wii Sports'.)
            constexpr VkSurfaceTransformFlagsKHR kTurned =
                VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR |
                VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR;
            if ((caps.currentTransform & kTurned) && (w > h) != (size.width > size.height) &&
                size.height <= caps.maxImageExtent.width && size.width <= caps.maxImageExtent.height)
                std::swap(size.width, size.height);
        }
        if (!size.width || !size.height) return false;  // minimised
        uint32_t n = 0;
        uint32_t mn = 0;
        if (!surface_ready(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.physical, surface, &mn, nullptr),
                           "vkGetPhysicalDeviceSurfacePresentModesKHR")) return false;
        if (!mn) die("the window's surface offers no present mode");
        std::vector<VkPresentModeKHR> modes(mn);
        if (!surface_ready(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.physical, surface, &mn, modes.data()),
                           "vkGetPhysicalDeviceSurfacePresentModesKHR")) return false;
        if (!mn) die("the window's surface offers no present mode");
        modes.resize(mn);
        const VkPresentModeKHR mode = present_mode(modes, picture.vsync, picture.variable_refresh);
        vsync_built = picture.vsync;
        vrr_built = picture.variable_refresh;
        low_latency_built = picture.low_latency;
        VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        sci.surface = surface;
        // Low latency with vsync: the fewest images FIFO allows (two at least), so at most one
        // finished picture waits for the display; otherwise one more than the least.
        // (From Metropolis Street Racer's host.)
        const uint32_t least = std::max(caps.minImageCount, 2u);
        const uint32_t want = picture.vsync && picture.low_latency ? least : least + 1;
        sci.minImageCount = caps.maxImageCount ? std::min(want, caps.maxImageCount) : want;
        sci.imageFormat = chosen.format;
        sci.imageColorSpace = chosen.colorSpace;
        sci.imageExtent = size;
        sci.imageArrayLayers = 1;
        // Copied from only once read_window_next asks (and where the surface allows it).
        built_for_copy = want_copyable;
        swap_copyable = want_copyable && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
        sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (swap_copyable ? VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_SRC_BIT} : 0u);
        // Android's compositor turns the picture to the screen (an identity
        // pre-transform): the game doesn't draw it rotated, and with the
        // surface's own currentTransform (a phone's 90 degrees in landscape)
        // it was shown sideways and stretched. The desktops' is identity.
        sci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                               : caps.currentTransform;
        // A pre-transform other than the surface's own makes Android answer every acquire and
        // present with VK_SUBOPTIMAL_KHR: it is what is wanted, so that answer asks for no
        // rebuild (each one waits for the GPU: three hitches after every rotation or resume).
        if (sci.preTransform != caps.currentTransform) suboptimal_rebuilds = 3;
        // Opaque where the surface has it (every desktop one), else the first it offers.
        const uint32_t alpha = caps.supportedCompositeAlpha;
        if (!alpha) die("the window's surface supports no composite alpha mode");
        sci.compositeAlpha = (alpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                                                         : static_cast<VkCompositeAlphaFlagBitsKHR>(alpha & (0u - alpha));
        sci.presentMode = mode;
        // Capture reads the whole image, even where another window covers it.
        sci.clipped = swap_copyable ? VK_FALSE : VK_TRUE;
        sci.oldSwapchain = swapchain;
        wait_idle("vkDeviceWaitIdle before swapchain recreation");
        VkSwapchainKHR next = VK_NULL_HANDLE;
        const VkResult created = vkCreateSwapchainKHR(gpu.device, &sci, nullptr, &next);
        // Supplying oldSwapchain retires it even if creation fails.
        destroy_swapchain();
#if defined(__ANDROID__)
        // Some makers' drivers say it this way, for as long as they are asked, when the surface is a window's that is
        // gone: another surface is what helps.
        if (created == VK_ERROR_INITIALIZATION_FAILED || created == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) {
            why_not = "the graphics driver refuses the window's images";
            say("the graphics driver has no images for the window (%s)", result_name(created));
            recreate_surface();
            return false;
        }
#endif
        // Some drivers refuse one while the screen changes mode, another program holds it full screen or
        // the graphics memory is full: this picture isn't shown, and the next asks again. For ten seconds
        // of asking: it ended the game at the first. (From Road Rage's.)
        if (created == VK_ERROR_INITIALIZATION_FAILED || created == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR ||
            created == VK_ERROR_OUT_OF_DEVICE_MEMORY || created == VK_ERROR_OUT_OF_HOST_MEMORY) {
            why_not = "the graphics driver refuses the window's images";
            const auto refused_for = swapchain_refused.failed(std::chrono::steady_clock::now());
            if (refused_for == refused_for.zero())
                say("the graphics driver has no images for the window just now (%s): asking again for ten seconds", result_name(created));
            if (refused_for > std::chrono::seconds(10)) check(created, "vkCreateSwapchainKHR, for ten seconds,");
            return false;
        }
        if (!surface_ready(created, "vkCreateSwapchainKHR")) return false;
        swapchain_refused.worked();
        swapchain = next;
        if (!surface_ready(vkGetSwapchainImagesKHR(gpu.device, swapchain, &n, nullptr),
                           "vkGetSwapchainImagesKHR") || !n) return false;
        swap_images.resize(n);
        if (!surface_ready(vkGetSwapchainImagesKHR(gpu.device, swapchain, &n, swap_images.data()),
                           "vkGetSwapchainImagesKHR") || !n) return false;
        swap_images.resize(n);
        for (VkImage im : swap_images) {
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = im;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = swap_format;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView v;
            check(vkCreateImageView(gpu.device, &vci, nullptr, &v), "vkCreateImageView");
            swap_views.push_back(v);
        }
        rendered.resize(n);
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (auto& s : rendered) check(vkCreateSemaphore(gpu.device, &si, nullptr, &s), "vkCreateSemaphore");
        make_pipelines(swap_format);
        present_budget = wait_budget(window_refresh(window));
        extent = size;
        need_rebuild = false;
        return true;
    }

    // The picture's place in a target this size: see Scaling.
    VkRect2D place(VkExtent2D size, float aspect, uint32_t lines) const {
        if (picture.scaling == Scaling::stretch) return {{0, 0}, size};
        if (picture.scaling == Scaling::integer && lines && lines <= size.height) {
            const double rounded_width = std::round(static_cast<double>(lines) * aspect);
            if (rounded_width >= 1.0 && rounded_width <= size.width) {
                const auto base_width = static_cast<uint32_t>(rounded_width);
                const uint32_t scale = std::min(size.width / base_width, size.height / lines);
                const VkExtent2D placed_extent{base_width * scale, lines * scale};
                return {{int32_t((size.width - placed_extent.width) / 2), int32_t((size.height - placed_extent.height) / 2)}, placed_extent};
            }
        }
        double w = size.width, h = w / aspect;
        if (h > size.height) h = size.height, w = h * aspect;
        const VkExtent2D placed_extent{static_cast<uint32_t>(std::max(1.0, std::round(w))),
                                static_cast<uint32_t>(std::max(1.0, std::round(h)))};
        return {{int32_t((size.width - placed_extent.width) / 2), int32_t((size.height - placed_extent.height) / 2)}, placed_extent};
    }

    // A source ready to sample: an upload copied in (`upload`: new pixels in its staging buffer; else it is already
    // there, from the drawing that first showed it), or the caller's image waited for (if it is read at all).
    void prepare(VkCommandBuffer cmd, const Src& src, bool upload, bool read, const Buffer& buffer, const Image& im) {
        if (src.image == VK_NULL_HANDLE) {
            if (!upload) return;
            transition(cmd, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {im.width, im.height, 1};
            vkCmdCopyBufferToImage(cmd, buffer.buffer, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            transition(cmd, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        } else if (read) {
            transition(cmd, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
    }

    // Record: the sources ready to sample, the effects, then the drawing into
    // dst (the picture, the second in its corner, the overlay), left in
    // final_layout; the caller's images back as it gave them.
    VkRect2D record(const Submission& slot, VkImage dst, VkImageView dst_view, VkExtent2D dst_size, VkImageLayout final_layout,
                const Src& main, const Src* second, bool upload, bool upload2, bool reads_main, Rect& inset_bounds) {
        const VkCommandBuffer cmd = slot.cmd;
        prepare(cmd, main, upload, reads_main, staging, frame);
        if (second) prepare(cmd, *second, upload2, true, staging2, frame2);
        post.record(cmd);  // (the main picture's SMAA and FSR, as prepared in show())
        transition(cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = dst_view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, dst_size};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        const VkRect2D r = place(dst_size, main.aspect, main.lines);
        const VkViewport vp{float(r.offset.x), float(r.offset.y), float(r.extent.width), float(r.extent.height), 0, 1};
        const VkRect2D whole{{0, 0}, dst_size};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &whole);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, look_pipeline(picture.look == Look::crt ? 1 : 0));
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &slot.set, 0, nullptr);
        const uint32_t lines = main.lines;
        const double raster_width = std::round(static_cast<double>(lines) * main.aspect);
        Push p{{lines ? static_cast<float>(std::clamp(raster_width, 1.0, double{UINT32_MAX})) : vp.width, lines ? float(lines) : vp.height}, picture.scanlines,
                     picture.mask, {}, colours.power};
        for (size_t i = 0; i < 3; ++i) std::copy(colours.rows[i].begin(), colours.rows[i].end(), p.rows[i]);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        inset_bounds = {};
        if (second) {  // plain, always: the CRT look is the television's
            const Rect corner = corner_inset(float(dst_size.width), float(dst_size.height), inset_fraction, second->aspect);
            const VkViewport ivp{std::round(corner.x), std::round(corner.y), std::round(corner.w), std::round(corner.h), 0, 1};
            if (ivp.width > 0 && ivp.height > 0) {
                inset_bounds = {ivp.x, ivp.y, ivp.width, ivp.height};
                vkCmdSetViewport(cmd, 0, 1, &ivp);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, look_pipeline(0));
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &slot.set2, 0, nullptr);
                Push q = p;  // (its colours)
                q.lines[0] = ivp.width, q.lines[1] = ivp.height, q.scanlines = q.mask = 0;
                vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof q, &q);
                vkCmdDraw(cmd, 3, 1, 0, 0);
            }
        }
        if (overlay) {
            const VkViewport full{0, 0, float(dst_size.width), float(dst_size.height), 0, 1};
            vkCmdSetViewport(cmd, 0, 1, &full);
            overlay(cmd);
        }
        vkCmdEndRendering(cmd);
        transition(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, final_layout);
        if (main.image != VK_NULL_HANDLE && reads_main)
            transition(cmd, main.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        if (second && second->image != VK_NULL_HANDLE)
            transition(cmd, second->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        return r;
    }
};

Display::Display(const Options& options) : impl_(std::make_unique<Impl>()) {
#if defined(__ANDROID__)
    // The whole screen, always, whatever the settings file says: SDL shows the system's bars over any other window.
    constexpr bool full_screen = true;
#else
    [[maybe_unused]] const bool full_screen = options.fullscreen || steam_game_mode();
#endif
    Impl& d = *impl_;
    d.options = options;
    set_picture(options.picture);
    if (options.headless) {
        d.gpu = Gpu::create({}, false);
        d.target = Image::create(d.gpu, options.width, options.height, kFrameFormat,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    } else {
        driver_ahead::begin();  // (loaded while the window is made)
#if defined(__ANDROID__)
        if (const char* path = std::getenv("QILIN_TURNIP_LOADER"); path && *path)
            SDL_SetHintWithPriority(SDL_HINT_VULKAN_LIBRARY, path, SDL_HINT_OVERRIDE);
#endif
        // Keep discovering hotplug events in the background (the game is often started from
        // a console, which may keep the focus). poll() still suppresses controls and rumble
        // while another window has focus.
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        SDL_SetHint(SDL_HINT_APP_NAME, options.title);  // what the system's sound mixer and the like call it
#if defined(__ANDROID__)
        // Without it SDL lets a window that can be resized turn with the phone, whatever the app's manifest says: held
        // upright, the game was a strip across the middle.
        SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
        // By default SDL holds this thread inside SDL_PollEvent for as long as the app is in the background, before the
        // game can be paused: its other threads ran on. The program parks itself instead (in_background).
        SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");
#endif
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) die("SDL can't start: %s", SDL_GetError());
        d.log_input = std::getenv("QILIN_INPUT_LOG") != nullptr;
        if (auto kept = std::exchange(Impl::kept_pads(), std::nullopt)) {
            SDL_QuitSubSystem(SDL_INIT_GAMEPAD);  // (counted twice now: once is this display's)
            d.pads = std::move(kept->pads), d.joined = std::move(kept->joined), d.last_paths = std::move(kept->last_paths);
            d.unopenable_pads = std::move(kept->unopenable_pads), d.mapped_wheels = std::move(kept->mapped_wheels);
            d.pad_excluded = std::move(kept->pad_excluded);
            d.next_join_order = kept->next_join_order, d.deadzone = kept->deadzone;
        }
        use_controller_db(options.controller_db_folder);
        d.map_wheels();
        list_controllers();
        d.open_all_pads();  // those already connected (not only the ones SDL announces later)
        const SDL_DisplayID on = display_named(options.monitor);
        // Where it was left, if that can still be reached; else centred, made to fit the display.
        int window_w = static_cast<int>(options.width), window_h = static_cast<int>(options.height);
        std::vector<WindowRect> displays;
        for (const auto& [id, name] : named_displays())
            if (SDL_Rect r{}; SDL_GetDisplayUsableBounds(id, &r)) displays.push_back({r.x, r.y, r.w, r.h});
        const bool placed = options.x != Options::kCentered && options.y != Options::kCentered &&
                            window_in_reach({options.x, options.y, window_w, window_h}, displays);
        if (SDL_Rect free_area{}; !placed && SDL_GetDisplayUsableBounds(on, &free_area)) fit_window(window_w, window_h, free_area.w, free_area.h);
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, options.title);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, window_w);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, window_h);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, placed ? options.x : int(SDL_WINDOWPOS_CENTERED_DISPLAY(on)));
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, placed ? options.y : int(SDL_WINDOWPOS_CENTERED_DISPLAY(on)));
#if defined(QILIN_IOS)
        // The whole screen, always (the status bar hidden with it), its
        // surface from a Metal layer (make_metal_surface).
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_METAL_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);
#else
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, full_screen);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_MAXIMIZED_BOOLEAN, options.maximized && !full_screen);
#endif
        d.window = SDL_CreateWindowWithProperties(props);
        SDL_DestroyProperties(props);
        if (!d.window) die("can't open a window: %s", SDL_GetError());
        d.loop_thread = std::this_thread::get_id();
        d.surface_window.made_on(d.native_window());
        d.app_watched = SDL_AddEventWatch(Impl::app_watch, &d);
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
        // (Dragged down to a few pixels, the settings menu couldn't be used in it.)
        SDL_SetWindowMinimumSize(d.window, kLeastWindowWidth, kLeastWindowHeight);
#endif
        d.cursor_activity_at = SDL_GetTicks();
#if defined(QILIN_IOS)
        static const char* const ext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_METAL_SURFACE_EXTENSION_NAME};
        d.gpu = Gpu::create(ext, true, make_metal_surface, d.window, &d.surface);
#else
        Uint32 n = 0;
        const char* const* ext = SDL_Vulkan_GetInstanceExtensions(&n);
        if (!ext) die("SDL has no Vulkan surface support here: %s", SDL_GetError());
        driver_ahead::wait();
        d.gpu = Gpu::create(std::span(ext, n), true, make_sdl_surface, d.window, &d.surface);
#endif
    }
    need_format(d.gpu, kFrameFormat, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT,
                "frames");
    d.make_drawing();
    d.post.create(d.gpu);
    if (d.window) d.build_swapchain();
    else d.make_pipelines(kFrameFormat);
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = d.gpu.family;
    check(vkCreateCommandPool(d.gpu.device, &pci, nullptr, &d.pool), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = d.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (Impl::Submission& slot : d.submissions) {
        check(vkAllocateCommandBuffers(d.gpu.device, &cai, &slot.cmd), "vkAllocateCommandBuffers");
        if (d.window) check(vkCreateSemaphore(d.gpu.device, &si, nullptr, &slot.acquired), "vkCreateSemaphore");
        check(vkCreateFence(d.gpu.device, &fi, nullptr, &slot.done), "vkCreateFence");
    }
    if (d.window && full_screen) set_fullscreen(true);  // created borderless: now the mode that shows frames evenly
}

// Everything of the graphics device, and it: the window stays.
void Display::Impl::let_go_of_card() {
    Impl& d = *this;
    if (d.gpu.device) {
        {
            const auto q = d.lock_queue();
            vkDeviceWaitIdle(d.gpu.device);
        }
        if (d.leaving_fence) vkDestroyFence(d.gpu.device, d.leaving_fence, nullptr);
        d.staging.destroy(d.gpu);
        d.frame.destroy(d.gpu);
        d.staging2.destroy(d.gpu);
        d.frame2.destroy(d.gpu);
        d.target.destroy(d.gpu);
        d.destroy_pipelines();
        d.pipeline_cache = VK_NULL_HANDLE;
        d.post.destroy();
        vkDestroySampler(d.gpu.device, d.linear, nullptr);
        vkDestroySampler(d.gpu.device, d.nearest, nullptr);
        vkDestroyDescriptorPool(d.gpu.device, d.dpool, nullptr);
        vkDestroyPipelineLayout(d.gpu.device, d.layout, nullptr);
        vkDestroyDescriptorSetLayout(d.gpu.device, d.set_layout, nullptr);
        for (VkShaderModule m : {d.vert, d.plain, d.crt}) vkDestroyShaderModule(d.gpu.device, m, nullptr);
        for (VkSemaphore s : d.rendered) vkDestroySemaphore(d.gpu.device, s, nullptr);
        for (const Impl::Submission& slot : d.submissions) {
            if (slot.acquired) vkDestroySemaphore(d.gpu.device, slot.acquired, nullptr);
            vkDestroyFence(d.gpu.device, slot.done, nullptr);
        }
        vkDestroyCommandPool(d.gpu.device, d.pool, nullptr);
        d.destroy_views();
        if (d.swapchain) vkDestroySwapchainKHR(d.gpu.device, d.swapchain, nullptr);
    }
    if (d.surface) vkDestroySurfaceKHR(d.gpu.instance, d.surface, nullptr);
    d.surface = VK_NULL_HANDLE;
#if defined(QILIN_IOS)
    if (g_metal_view) SDL_Metal_DestroyView(g_metal_view);
    g_metal_view = nullptr;
#endif
    d.gpu.destroy();
}

Display::~Display() {
    Impl& d = *impl_;
    if (d.app_watched) SDL_RemoveEventWatch(Impl::app_watch, &d);
    if (d.live_watched) SDL_RemoveEventWatch(Impl::live_watch, &d);
    d.let_go_of_card();
    for (Impl::Pad& p : d.pads) {
        SDL_RumbleGamepad(p.pad, 0, 0, 0);
        SDL_CloseGamepad(p.pad);
    }
    d.pads.clear();
    if (d.window) {
        d.show_idle_cursor(false);
        SDL_DestroyWindow(d.window);
        // Only what this display started: SDL_Quit would also end the sound
        // output's audio subsystem, which it owns and quits itself.
        if (d.device_sensor) SDL_CloseSensor(d.device_sensor);
        if (d.sensors_started) SDL_QuitSubSystem(SDL_INIT_SENSOR);
        SDL_QuitSubSystem(d.pads_left ? SDL_INIT_VIDEO : SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    }
}

// The system's word on the app itself (iPadOS, Android): SDL queues none of these, it only tells its event watches, as
// the system may stop the app the moment they return. poll() waited for them in the queue: the game was never paused,
// and an iPad's picture stood still for the rest of the run once the app had been out of the front.
bool Display::Impl::app_watch(void* user, SDL_Event* event) {
    Impl& d = *static_cast<Impl*>(user);
    AppFront::Word word{};
    switch (event->type) {
    case SDL_EVENT_WILL_ENTER_BACKGROUND: word = AppFront::Word::will_leave; break;
    case SDL_EVENT_DID_ENTER_BACKGROUND: word = AppFront::Word::has_left; break;
    case SDL_EVENT_WILL_ENTER_FOREGROUND: word = AppFront::Word::will_come_back; break;
    case SDL_EVENT_DID_ENTER_FOREGROUND: word = AppFront::Word::in_front; break;
    case SDL_EVENT_TERMINATING: word = AppFront::Word::ending; break;
    case SDL_EVENT_LOW_MEMORY: d.low_memory.store(true, std::memory_order_relaxed); return true;  // (taken by take_low_memory: poll never sees it)
    default: return true;
    }
    switch (d.front.said(word)) {
    case AppFront::Turn::left:
        say("the app is in the background: the game is paused");
        // (Both on the window's thread, where SDL runs this: it holds none of the display's locks here.)
        if (std::this_thread::get_id() == d.loop_thread) {
            // What is only in memory first: it matters more than the picture, should the system's patience end.
            if (d.on_background) d.on_background();
            // iPadOS allows no GPU work in the background: what was submitted is let finish.
            if (!d.finish_gpu_work(std::chrono::seconds(1))) say("the GPU was still at work as the app left the front");
        }
        break;
    case AppFront::Turn::back: say("the app is in front again: the game goes on"); break;
    case AppFront::Turn::none: break;
    }
    // Into the queue, for poll and the menu, in its place among the others. (Not SDL_PushEvent, which would come back here.)
    SDL_Event queued = *event;
    if (!queued.common.timestamp) queued.common.timestamp = SDL_GetTicksNS();
    (void)SDL_PeepEvents(&queued, 1, SDL_ADDEVENT, 0, 0);
    return true;
}

// Everything submitted to the GPU so far finished, by whichever thread: true. False once `limit` has passed (the system
// ends an app that keeps it waiting as it leaves), or if the GPU can't be asked: the next picture meets that error.
bool Display::Impl::finish_gpu_work(std::chrono::milliseconds limit) {
    if (!gpu.device) return true;
    const auto deadline = PresentClock::now() + limit;
    if (!leaving_fence) {
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vkCreateFence(gpu.device, &fi, nullptr, &leaving_fence) != VK_SUCCESS) {
            leaving_fence = VK_NULL_HANDLE;
            return false;
        }
    }
    if (leaving_pending) {  // (the last time's, given up on: a fence can't be used again before it is done)
        if (vkWaitForFences(gpu.device, 1, &leaving_fence, VK_TRUE, remaining_ns(deadline)) != VK_SUCCESS) return false;
        leaving_pending = false;
    }
    if (vkResetFences(gpu.device, 1, &leaving_fence) != VK_SUCCESS) return false;
    {
        // An empty submission's fence is signalled once all the work submitted before it is done.
        std::unique_lock<std::mutex> q;
        if (queue_lock) {
            q = std::unique_lock<std::mutex>(*queue_lock, std::try_to_lock);
            while (!q.owns_lock()) {
                if (PresentClock::now() >= deadline) return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                (void)q.try_lock();
            }
        }
        if (vkQueueSubmit(gpu.queue, 0, nullptr, leaving_fence) != VK_SUCCESS) return false;
    }
    leaving_pending = vkWaitForFences(gpu.device, 1, &leaving_fence, VK_TRUE, remaining_ns(deadline)) != VK_SUCCESS;
    return !leaving_pending;
}

bool Display::stay_open() {
    Impl& d = *impl_;
    if (!d.window_closed || !d.closed_by_player) return false;
    SDL_FlushEvent(SDL_EVENT_QUIT);  // (SDL adds it to the last window's close)
    d.window_closed = d.closed_by_player = false;
    return true;
}

bool Display::poll() {
    Impl& d = *impl_;
    if (!d.window) return true;
    if (d.window_closed) return false;
    d.menu_pad_buttons = 0;
    for (Impl::Pad& pad : d.pads) pad.menu_tapped = 0;
    d.menu_mouse_buttons = 0;
    d.tapped_keys.fill(false);
    const SDL_WindowID keyboard_window = SDL_GetWindowID(d.window);
    bool accepts_keys = focused();
    SDL_Event e;
    d.moved = false;
    d.mouse_dx = d.mouse_dy = 0;
    const SDL_WindowID window_id = SDL_GetWindowID(d.window);
    bool accepts_presses = focused();
    SDL_MouseButtonFlags mouse_pressed = 0;
    for (Impl::Pad& pad : d.pads) pad.pressed = pad.trigger_tap_l = pad.trigger_tap_r = 0;
    const auto clear_focus_input = [&] {
        d.gameplay_release_pending = true, d.release_since = 0;
        mouse_pressed = 0;
        d.buttons = 0, d.moved = false, d.mouse_right = false;
        d.stick_only_dpad = 0;
        d.mouse_dx = d.mouse_dy = 0;
        for (Impl::Pad& pad : d.pads) {
            pad.state = {};
            pad.state.connected = !pad.excluded;
            // Focus loss silences input but does not disconnect the pad.
            if (pad.state.connected) pad.state.controller_instance = pad.id;
            pad.buttons = pad.analog_held = pad.pressed = 0;
            pad.trigger_tap_l = pad.trigger_tap_r = 0;
            d.rumble_pad(pad, 0.0f, 0.0f);
        }
    };
    bool refresh_pads = false;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND ||
            (e.type == SDL_EVENT_WINDOW_FOCUS_LOST && e.window.windowID == keyboard_window)) {
            d.tapped_keys.fill(false);
            d.menu_mouse_buttons = 0;
            for (Impl::Pad& pad : d.pads) pad.menu_tapped = 0;
            accepts_keys = false;
        } else if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND ||
                   (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED && e.window.windowID == keyboard_window)) {
            accepts_keys = focused();
        }
        if (!accepts_event(e, window_id)) continue;
        if ((e.type == SDL_EVENT_MOUSE_MOTION && (e.motion.xrel != 0 || e.motion.yrel != 0)) ||
            e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP ||
            e.type == SDL_EVENT_MOUSE_WHEEL || e.type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
            e.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
            d.cursor_activity();
        // No present may have been attempted during the visibility gap.
        // Reset here even if hide and show are delivered in the same poll.
        if (e.type == SDL_EVENT_WINDOW_HIDDEN || e.type == SDL_EVENT_WINDOW_SHOWN ||
            e.type == SDL_EVENT_WINDOW_MINIMIZED || e.type == SDL_EVENT_WINDOW_RESTORED ||
            e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
            d.counting = false;
            d.hidden_next = {};
        }
        if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED || e.type == SDL_EVENT_DID_ENTER_FOREGROUND)
            refresh_pads = true;
        // Clear input even when focus returns before this poll drains the queue.
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
            e.type == SDL_EVENT_DID_ENTER_BACKGROUND) {
            accepts_presses = false;
            clear_focus_input();
        }
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            // (A Mac's Cmd+Q comes as the quit event alone.)
#if defined(__APPLE__) && !defined(QILIN_IOS)
            d.closed_by_player = true;
#else
            d.closed_by_player = e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED;
#endif
            d.close_window_reads();
            return false;
        }
        const bool fullscreen_event = e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN;
        const bool display_event = e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED || e.type == SDL_EVENT_DISPLAY_ORIENTATION;
        if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
            e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED || e.type == SDL_EVENT_WINDOW_RESTORED || fullscreen_event ||
            (display_event && e.display.displayID == SDL_GetDisplayForWindow(d.window)))
            d.need_rebuild = true, d.suboptimal_rebuilds = 0;
        if (fullscreen_event && !steam_game_mode()) d.fullscreen_changed = true;  // (there it isn't the player's choice, to be kept)
        // Full screen, taken to another display (the system's own shortcut, a display unplugged): the mode is chosen
        // again for that one, which kept the one before's refresh.
        if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED && d.mode_display && fullscreen())
            if (const SDL_DisplayID now_on = SDL_GetDisplayForWindow(d.window); now_on && now_on != d.mode_display) d.fullscreen_on(true, now_on);
        if (e.type == SDL_EVENT_JOYSTICK_ADDED && d.options.wheels_as_pads) d.map_wheel(e.jdevice.which);  // (SDL then says it is a gamepad)
        if (e.type == SDL_EVENT_JOYSTICK_ADDED && !SDL_IsGamepad(e.jdevice.which)) list_controllers();  // say why it isn't used
        if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED || e.type == SDL_EVENT_DID_ENTER_FOREGROUND)
            accepts_presses = focused();
        if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMAPPED) {
            // Free stale identities before a reconnected controller gets its key.
            d.close_disconnected_pads();
            if (e.type == SDL_EVENT_GAMEPAD_REMAPPED) {
                for (Impl::Pad& pad : d.pads) {
                    if (pad.id != e.gdevice.which) continue;
                    // Buffered presses and hysteresis belong to the old mapping.
                    pad.consumed_buttons = pad.menu_tapped = 0;
                    pad.pressed = pad.trigger_tap_l = pad.trigger_tap_r = 0;
                    pad.analog_held = 0;
                    break;
                }
            }
            d.open_pad(e.gdevice.which);
        }
        if (e.type == SDL_EVENT_GAMEPAD_REMOVED) d.close_pad(e.gdevice.which);
        const bool local_key = (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) &&
            e.key.windowID == keyboard_window && e.key.scancode > SDL_SCANCODE_UNKNOWN && e.key.scancode < SDL_SCANCODE_COUNT;
        // A non-repeating down starts a new press even if focus changes hid
        // the preceding release. Repeats keep the original press's owner.
        if (local_key && (e.type == SDL_EVENT_KEY_UP || !e.key.repeat))
            d.consumed_keys[e.key.scancode] = false;
        // Full screen, whatever else is going on.
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
            (e.key.key == SDLK_F11 || ((e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) && (e.key.mod & SDL_KMOD_ALT)))) {
            if (local_key) d.consumed_keys[e.key.scancode] = true;
            set_fullscreen(!fullscreen());
            continue;
        }
        const SDL_MouseButtonFlags mouse_button = [&] {
            if ((e.type != SDL_EVENT_MOUSE_BUTTON_DOWN && e.type != SDL_EVENT_MOUSE_BUTTON_UP) ||
                e.button.windowID != keyboard_window) return SDL_MouseButtonFlags{0};
            switch (e.button.button) {
            case SDL_BUTTON_LEFT: return SDL_BUTTON_LMASK;
            case SDL_BUTTON_RIGHT: return SDL_BUTTON_RMASK;
            case SDL_BUTTON_MIDDLE: return SDL_BUTTON_MMASK;
            default: return SDL_MouseButtonFlags{0};
            }
        }();
        // A press starts fresh, and a release clears any menu ownership.
        d.consumed_mouse &= ~mouse_button;
        if (e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE && e.window.windowID == keyboard_window)
            d.menu_mouse_buttons = 0;
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && accepts_keys) d.menu_mouse_buttons |= mouse_button;
        const bool handled = d.hook && d.hook(&e);
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
            for (Impl::Pad& pad : d.pads) {
                if (pad.id != e.gbutton.which) continue;
                for (const auto& mapping : kGamepadButtons) {
                    if (mapping.sdl != e.gbutton.button) continue;
                    pad.consumed_buttons &= ~mapping.bit;
                    if (handled && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                        pad.consumed_buttons |= mapping.bit;
                        if (accepts_keys) pad.menu_tapped |= mapping.bit;
                    }
                }
                break;
            }
        }
        if (handled) {
            if (local_key && e.type == SDL_EVENT_KEY_DOWN) d.consumed_keys[e.key.scancode] = true;
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) d.consumed_mouse |= mouse_button;
            continue;
        }
        // SDL's held state is already up for a press and release in this poll.
        if (local_key && e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && accepts_keys)
            d.tapped_keys[e.key.scancode] = true;
        const bool button_down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const bool trigger_motion = e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
            (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        if (accepts_presses && (button_down || trigger_motion)) {
            const SDL_JoystickID id = button_down ? e.gbutton.which : e.gaxis.which;
            const auto pad = std::find_if(d.pads.begin(), d.pads.end(), [id](const Impl::Pad& item) { return item.id == id; });
            if (pad != d.pads.end()) {
                if (button_down) {
                    for (const auto& m : kGamepadButtons)
                        if (m.sdl == e.gbutton.button) pad->pressed |= m.bit;
                } else {
                    int& peak = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? pad->trigger_tap_l : pad->trigger_tap_r;
                    peak = std::max(peak, static_cast<int>(e.gaxis.value));
                }
            }
        }
        if (e.type == SDL_EVENT_MOUSE_MOTION) {
            const float density = SDL_GetWindowPixelDensity(d.window);
            const float x = e.motion.x * density, y = e.motion.y * density;
            if (std::isfinite(x) && std::isfinite(y)) {
                d.mouse_x = x, d.mouse_y = y;
                d.moved = true;
            }
            const float dx = d.mouse_dx + e.motion.xrel * density;
            const float dy = d.mouse_dy + e.motion.yrel * density;
            if (std::isfinite(dx)) d.mouse_dx = dx;
            if (std::isfinite(dy)) d.mouse_dy = dy;
        } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && accepts_presses &&
                   (e.button.button == SDL_BUTTON_LEFT || e.button.button == SDL_BUTTON_RIGHT)) {
            const float density = SDL_GetWindowPixelDensity(d.window);
            const float x = e.button.x * density, y = e.button.y * density;
            if (std::isfinite(x) && std::isfinite(y)) {
                d.mouse_x = x, d.mouse_y = y;
                d.moved = true;
            }
            mouse_pressed |= e.button.button == SDL_BUTTON_LEFT ? SDL_BUTTON_LMASK : SDL_BUTTON_RMASK;
        } else if (e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
            mouse_pressed = 0;
        }
    }
    d.update_idle_cursor();
    d.refresh_gamepads(refresh_pads);
    d.stick_x = d.stick_y = d.left_x = d.left_y = 0;
    d.left_trigger = d.right_trigger = 0;
    d.gyro[0] = d.gyro[1] = d.gyro[2] = 0;
    d.gyro_ready = false;
    d.read_device_tilt();
    for (Impl::Pad& pad : d.pads) {
        const bool excluded = d.pad_excluded && d.pad_excluded(static_cast<uint32_t>(pad.id));
        if (excluded == pad.excluded) continue;
        pad.excluded = excluded;
        // A wheel's previous press cannot claim a new port when it returns
        // to gamepad input. Existing port reservations still use the pad key.
        pad.join_order = 0;
        pad.awaiting_release = true;
        const char* name = SDL_GetGamepadName(pad.pad);
        say(excluded ? "controllers: \"%s\" is the game's own now (its wheel): not read as a pad"
                     : "controllers: \"%s\" is read as a pad again",
            name ? name : "the controller");
        pad.pressed = pad.trigger_tap_l = pad.trigger_tap_r = 0;
        pad.analog_held = 0;
    }
    // Another window has the keyboard: the game sees nothing held, and no pad rumbles.
    if (!focused()) {
        clear_focus_input();
        return true;
    }
    uint32_t b = 0, stick_dpad = 0, real_dpad = 0;
    for (Impl::Pad& pad : d.pads) {
        SDL_Gamepad* const p = pad.pad;
        if (pad.excluded) {
            // Retry a stop while the game owns this device as a wheel.
            d.rumble_pad(pad, 0.0f, 0.0f);
            pad.state = {};
            pad.buttons = pad.analog_held = 0;
            continue;
        }
        if (d.gyro_wanted && !pad.gyro_tried) {  // (turned on only once a game asks for it)
            pad.gyro_tried = true;
            pad.gyro = SDL_GamepadHasSensor(p, SDL_SENSOR_GYRO) && SDL_SetGamepadSensorEnabled(p, SDL_SENSOR_GYRO, true);
            if (pad.gyro) say("controllers: \"%s\" has a gyroscope (for aiming by motion)", SDL_GetGamepadName(p) ? SDL_GetGamepadName(p) : "it");
        }
        uint32_t held = 0;
        uint32_t physical_buttons = 0;
        for (const auto& m : kGamepadButtons)
            if (SDL_GetGamepadButton(p, m.sdl)) physical_buttons |= m.bit;
        pad.consumed_buttons &= physical_buttons;
        d.menu_pad_buttons |= pad.menu_tapped | pad.consumed_buttons;
        held |= physical_buttons & ~pad.consumed_buttons;
        const auto unit = [](int v) { return std::clamp(v / 32767.0f, -1.0f, 1.0f); };
        const int x = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTY);
        const int lt = sampled_trigger(p, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, pad.trigger_tap_l);
        const int rt = sampled_trigger(p, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, pad.trigger_tap_r);
        // SDL's held state may already be up again after a fast tap.
        held |= pad.pressed;
        Display::PadState& r = pad.state;
        r.connected = true;
        r.controller_instance = pad.id;
        r.wheel = std::find(d.mapped_wheels.begin(), d.mapped_wheels.end(), pad.id) != d.mapped_wheels.end();
        r.lx = unit(x), r.ly = unit(y);
        r.rx = unit(SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHTX));
        r.ry = unit(SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHTY));
        r.lt = std::max(0.0f, unit(lt)), r.rt = std::max(0.0f, unit(rt));
        r.buttons = held;
        d.read_pad_tilt(pad);
        pad.analog_held = analog_pad_buttons(x, y, lt, rt, d.options.stick_as_dpad, pad.analog_held);
        constexpr uint32_t kDpad = kPadUp | kPadDown | kPadLeft | kPadRight;
        stick_dpad |= pad.analog_held & kDpad, real_dpad |= r.buttons & kDpad;
        held |= pad.analog_held;
        pad.buttons = held;
        b |= held;
        if (!held) pad.awaiting_release = false;
        if (held && !pad.join_order && !pad.awaiting_release) pad.join_order = ++d.next_join_order;
        // Each stick through its dead zone (round: analog.hpp), y up; of the controllers', the one pushed furthest.
        const auto stick = [&](float sx, float sy, float& out_x, float& out_y) {
            stick_deadzone(sx, sy, d.deadzone);
            if (sx * sx + sy * sy > out_x * out_x + out_y * out_y) out_x = sx, out_y = -sy;
        };
        stick(r.rx, r.ry, d.stick_x, d.stick_y);
        stick(r.lx, r.ly, d.left_x, d.left_y);
        d.left_trigger = std::max(d.left_trigger, r.lt);
        d.right_trigger = std::max(d.right_trigger, r.rt);
        // Use the first controller with a readable, finite sample.
        if (pad.gyro && !d.gyro_ready) {
            float sample[3]{};
            if (SDL_GetGamepadSensorData(p, SDL_SENSOR_GYRO, sample, 3) &&
                std::all_of(std::begin(sample), std::end(sample), [](float axis) { return std::isfinite(axis); })) {
                std::copy_n(sample, 3, d.gyro);
                d.gyro_ready = true;
            }
        }
    }
    d.join_waiting_pads();
    // (The mouse's buttons only while it is over this window: a click in another window that covers it isn't the game's.)
    const bool mouse_focused = SDL_GetMouseFocus() == d.window;
    const SDL_MouseButtonFlags mouse_held = mouse_focused ? SDL_GetMouseState(nullptr, nullptr) : SDL_MouseButtonFlags{0};
    const SDL_MouseButtonFlags mouse = (mouse_held & ~d.consumed_mouse) | (mouse_focused ? mouse_pressed : 0);
    if (mouse & SDL_BUTTON_LMASK) b |= kPadClick;
    d.mouse_right = (mouse & SDL_BUTTON_RMASK) != 0;
    if (d.log_input && b != d.logged) say("input: buttons 0x%05x", b);
    d.logged = b;
    if (SDL_GetMouseFocus() == d.window)
        d.menu_mouse_buttons |= SDL_GetMouseState(nullptr, nullptr);
    else
        d.menu_mouse_buttons = 0;
    d.buttons = b;
    d.stick_only_dpad = stick_dpad & ~real_dpad;
    if (d.gameplay_release_pending) {
        int count = 0;
        const bool* keys = d.window ? SDL_GetKeyboardState(&count) : nullptr;
        const bool key_held = keys && std::any_of(keys, keys + count, [](bool down) { return down; });
        const auto moved = [](float x, float y) { return x * x + y * y > 0.10f * 0.10f; };
        const bool right_stick_moved = d.options.wait_for_right_stick_release && moved(d.stick_x, d.stick_y);
        const bool analog = moved(d.left_x, d.left_y) || right_stick_moved ||
                            d.left_trigger > 0.10f || d.right_trigger > 0.10f;
        const bool mouse_held_for_release = (mouse_held & (SDL_BUTTON_LMASK | SDL_BUTTON_RMASK)) != 0;
        if (!key_held && !b && !d.mouse_right && !mouse_held_for_release && !d.menu_pad_buttons && !analog) d.gameplay_release_pending = false;
        // A second and a half at most: a stick that hangs, a pedal that rests half way or a key that sticks held
        // everything back for good.
        if (!d.release_since) d.release_since = std::max<Uint64>(SDL_GetTicks(), 1);
        else if (SDL_GetTicks() - d.release_since > 1500) d.gameplay_release_pending = false;
    }
    return true;
}

uint32_t Display::buttons() const { return impl_->buttons; }
uint32_t Display::buttons_for_menu() const {
    uint32_t buttons = impl_->buttons | impl_->menu_pad_buttons;
    if (impl_->menu_mouse_buttons & SDL_BUTTON_LMASK) buttons |= kPadClick;
    return buttons;
}
uint32_t Display::buttons_for_binding() const { return buttons_for_menu() & ~impl_->stick_only_dpad; }
int Display::key_code(const char* name) const {
    const SDL_Scancode sc = SDL_GetScancodeFromName(name);
    return sc == SDL_SCANCODE_UNKNOWN ? -1 : static_cast<int>(sc);
}
bool Display::key_down(int code) const {
    if (impl_->window == nullptr || code <= SDL_SCANCODE_UNKNOWN || code >= SDL_SCANCODE_COUNT || !focused()) return false;
    int n = 0;
    const bool* k = SDL_GetKeyboardState(&n);
    return impl_->tapped_keys[code] || (k && code < n && k[code] && !impl_->consumed_keys[code]);
}
float Display::screen_aspect() const {
    if (!impl_->window) return float(impl_->options.width) / float(impl_->options.height);
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(impl_->window, &w, &h);
    return w > 0 && h > 0 ? float(w) / float(h) : 0.0f;
}
bool Display::resize_headless(uint32_t width, uint32_t height) {
    Impl& d = *impl_;
    if (d.window || !width || !height) return false;
    const auto& limits = d.gpu.properties.limits;
    if (width > std::min({limits.maxImageDimension2D, limits.maxFramebufferWidth, limits.maxViewportDimensions[0]}) ||
        height > std::min({limits.maxImageDimension2D, limits.maxFramebufferHeight, limits.maxViewportDimensions[1]}))
        return false;
    if (d.options.width == width && d.options.height == height) return true;
    d.wait_idle("vkDeviceWaitIdle");
    d.target.destroy(d.gpu);
    d.target = Image::create(d.gpu, width, height, kFrameFormat,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    d.options.width = width, d.options.height = height;
    d.headless_pixels_ready = false;
    d.counting = false;
    return true;
}
double Display::refresh_rate() const { return window_refresh(impl_->window); }

bool Display::focused() const { return impl_->has_focus(); }
bool Display::cursor_hidden() const { return impl_->cursor_idle_hidden || impl_->mouse_captured; }
void Display::wait_for_gameplay_release() {
    impl_->gameplay_release_pending = true, impl_->release_since = 0;
    rumble(false);
}
bool Display::gameplay_input_blocked() const { return impl_->gameplay_release_pending; }
bool Display::in_background() const { return impl_->front.away(); }
unsigned Display::surfaces_remade() const { return impl_->surfaces_remade; }
bool Display::take_low_memory() { return impl_->low_memory.exchange(false, std::memory_order_relaxed); }
void Display::set_background_step(std::function<void()> step) { impl_->on_background = std::move(step); }
Display::PadState Display::pad_state() const { return pad_state(0); }
Display::PadState Display::pad_state(unsigned player) const {
    const Impl::Pad* p = player < Impl::kPlaces ? impl_->at_place(player) : nullptr;
    return p ? p->state : PadState{};
}
std::string Display::player_controller(unsigned player) const {
    const Impl& d = *impl_;
    if (player >= d.joined.size()) return {};
    const Impl::Pad* p = d.at_place(player);
    if (!p) return "(unplugged: its place is kept)";
    const char* name = SDL_GetGamepadName(p->pad);
    return name ? name : "a controller";
}
unsigned Display::controllers_connected() const { return static_cast<unsigned>(impl_->pads.size()); }
Display::CardWait Display::wait_for_card(const std::function<bool(unsigned none_yet)>& step) {
    using clock = std::chrono::steady_clock;
    Impl& d = *impl_;
    d.live_step = {};  // (it presents)
    d.let_go_of_card();
    const auto from = clock::now();
    auto look = from + std::chrono::seconds(1);  // (a driver starting again needs a moment)
    for (unsigned none = 0;;) {
        if (!poll() || !step(none)) return CardWait::Closed;
        if (clock::now() >= look) {
            if (Gpu::offered()) return CardWait::Back;
            if (++none == 1 && d.window)
                SDL_SetWindowTitle(d.window, (std::string(SDL_GetWindowTitle(d.window)) + " (waiting for the graphics driver)").c_str());
            if (!d.window && clock::now() - from > std::chrono::seconds(90)) return CardWait::None;
            look = clock::now() + std::chrono::seconds(1);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
void Display::leave_pads() {
    Impl& d = *impl_;
    if (!d.window || d.pads_left) return;
    rumble(false);
    Impl::KeptPads kept;
    kept.pads = std::exchange(d.pads, {}), kept.joined = std::exchange(d.joined, {}), kept.last_paths = d.last_paths;
    kept.unopenable_pads = d.unopenable_pads, kept.mapped_wheels = d.mapped_wheels, kept.pad_excluded = d.pad_excluded;
    kept.next_join_order = d.next_join_order, kept.deadzone = d.deadzone;
    Impl::kept_pads() = std::move(kept);
    d.pads_left = true;
}
void Display::reset_player_order() {
    Impl& d = *impl_;
    rumble(false);
    d.joined.clear();
    d.next_join_order = 0;
    for (Impl::Pad& p : d.pads) {
        p.join_order = 0;
        p.awaiting_release = p.buttons != 0;
    }
}
void Display::set_pad_excluded(std::function<bool(uint32_t)> excluded) { impl_->pad_excluded = std::move(excluded); }
void Display::right_stick(float& x, float& y) const {
    x = impl_->stick_x;
    y = impl_->stick_y;
}
void Display::left_stick(float& x, float& y) const {
    x = impl_->left_x;
    y = impl_->left_y;
}
void Display::triggers(float& left, float& right) const {
    left = impl_->left_trigger;
    right = impl_->right_trigger;
}
void Display::set_stick_deadzone(unsigned percent) { impl_->deadzone = std::min(percent, 50u); }
bool Display::gyro(float& x, float& y, float& z) const {
    const Impl& d = *impl_;
    d.gyro_wanted = true;
    x = d.gyro[0], y = d.gyro[1], z = d.gyro[2];
    return d.gyro_ready;
}
void Display::read_tilt(bool wanted) { impl_->tilt_wanted = wanted; }
float Display::device_tilt() const { return focused() ? impl_->device_tilt : 0.0f; }
bool Display::has_gyro() const {
    const Impl& d = *impl_;
    d.gyro_wanted = true;
    return std::any_of(d.pads.begin(), d.pads.end(), [](const Impl::Pad& p) { return p.gyro && !p.excluded; });
}
bool Display::mouse_moved(float& x, float& y) const {
    const Impl& d = *impl_;
    if (!d.moved) return false;
    x = (d.mouse_x - d.pic_x) / d.pic_w * 2.0f - 1.0f;
    y = 1.0f - (d.mouse_y - d.pic_y) / d.pic_h * 2.0f;
    return true;
}
void Display::mouse_delta(float& dx, float& dy) const {
    dx = impl_->mouse_dx;
    dy = impl_->mouse_dy;
}
bool Display::mouse_right() const { return impl_->mouse_right; }
void Display::capture_mouse(bool on) {
    Impl& d = *impl_;
    if (!d.window || on == d.mouse_captured) return;
    if (SDL_SetWindowRelativeMouseMode(d.window, on)) d.mouse_captured = on;
}

void Display::rumble(bool on) { rumble(on ? 1.0f : 0.0f, on ? 1.0f : 0.0f); }
void Display::rumble(float low, float high) {
    for (Impl::Pad& p : impl_->pads) impl_->rumble_pad(p, low, high);
}
void Display::rumble(unsigned player, float strength) {
    Impl& d = *impl_;
    if (Impl::Pad* p = player < Impl::kPlaces ? d.at_place(player) : nullptr) d.rumble_pad(*p, strength, strength);
}

static void readback_to_host(VkCommandBuffer cmd) {
    VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &host;
    vkCmdPipelineBarrier2(cmd, &dep);
}

bool Display::Impl::show(Src main, const Src* second, const uint8_t* rgba, const uint8_t* rgba2, bool new_picture) {
    Impl& d = *this;
    if (d.window_closed) return false;
    if (second && inset_fraction <= 0) second = nullptr, rgba2 = nullptr;  // not wanted
    const auto valid_aspect = [](const Src& src) {
        return std::isfinite(src.aspect) && src.aspect > 0 ? src.aspect : float(src.w) / float(src.h);
    };
    main.aspect = valid_aspect(main);
    Src adjusted_second;
    if (second) {
        adjusted_second = *second;
        adjusted_second.aspect = valid_aspect(adjusted_second);
        second = &adjusted_second;
    }
    // (Before anything can fail: a drawn picture the caller has presented is the one present_again(true) shows.)
    last = main;
    last_had_second = second != nullptr;
    if (second) last_second = *second;
    shown_any = true;
    Submission& slot = d.submissions[d.next_submission];
    VkImage dst;
    VkImageView dst_view;
    VkExtent2D dst_size;
    uint32_t index = 0;
    VkResult acquired_result = VK_SUCCESS;
    // A drawn picture without effects can be recorded while the one before is in flight (the slot's own
    // fence only). An upload (one staging buffer) and the effects (one set of images) wait for both.
    const bool drawn_only = main.image && !rgba && (!second || (second->image && !rgba2));
    VkRect2D placed{};
    bool want_fsr = false;
    const auto place_picture = [&](VkExtent2D size) {
        placed = d.place(size, main.aspect, main.lines);
        want_fsr = d.picture.fsr && d.picture.scaling != Scaling::integer &&
                   d.post.fsr_upscales(main.w, main.h, placed.extent.width, placed.extent.height);
    };
    if (d.window) {
        const bool away = d.front.away();
        if (away || (SDL_GetWindowFlags(d.window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED))) {
            d.watch.idle();
            d.counting = false;  // the gap across a hidden window isn't a frame interval
            if (!away) d.wait_hidden();
            return false;
        }
        // Back in front: the window's images may have changed size, or be out of date.
        if (d.front.take_return()) d.need_rebuild = true, d.suboptimal_rebuilds = 0;
        // Its window is another one (Android, after each time away), and not every driver says that the old one's surface
        // is lost: some refuse new images for it again and again, and after ten seconds of that the game ended. (From
        // Captain Toad's; the window itself is asked, see SurfaceWindow.)
        if (d.surface_window.another(d.native_window())) d.recreate_surface(true);
        if (d.need_rebuild || d.vsync_built != d.picture.vsync ||
            (!d.picture.vsync && d.vrr_built != d.picture.variable_refresh) || d.low_latency_built != d.picture.low_latency || !d.swapchain ||
            (d.want_copyable && !d.built_for_copy)) {
            if (!d.build_swapchain()) {
                if (d.why_not) (void)d.not_shown(d.why_not);
                else d.watch.idle();
                d.wait_hidden();
                return false;
            }
        }
        const auto started = PresentClock::now();
        const auto deadline = started + d.present_budget;
        const auto record_wait = [&] {
            d.present_stats.wait_ms += std::chrono::duration<double, std::milli>(PresentClock::now() - started).count();
        };
        // Without present-wait, keep one submission in low-latency FIFO.
        place_picture(d.extent);
        const bool overlap = drawn_only && !d.picture.smaa && !want_fsr &&
                             (!d.vsync_built || !d.low_latency_built || d.gpu.present_wait);
        const VkResult fence = overlap ? vkWaitForFences(d.gpu.device, 1, &slot.done, VK_TRUE, remaining_ns(deadline))
                                       : d.wait_all(remaining_ns(deadline));
        if (fence == VK_TIMEOUT) {
            record_wait();
            ++d.present_stats.gpu_timeouts;
            // A GPU that has finished nothing for seconds on end (a hung driver): waited for in
            // earnest, which ends the game with the reason if it never does, not a frozen window.
            // (Counted as well as timed: the computer asleep is one timeout.)
            const auto now = PresentClock::now();
            if (d.gpu_timeouts_in_a_row++ == 0) d.first_gpu_timeout = now;
            else if (d.gpu_timeouts_in_a_row > 40 && now - d.first_gpu_timeout > std::chrono::seconds(5))
                wait_fence(d.gpu.device, slot.done, "a picture for the window"), d.gpu_timeouts_in_a_row = 0;
            return d.not_shown("the GPU hasn't finished the picture before");
        }
        d.gpu_timeouts_in_a_row = 0;
        check(fence, "vkWaitForFences");
        if (d.gpu.present_wait && d.vsync_built && d.low_latency_built && d.waitable_id) {
            const VkResult w = vkWaitForPresentKHR(d.gpu.device, d.swapchain, d.waitable_id, remaining_ns(deadline));
            if (w == VK_TIMEOUT) {
                record_wait();
                ++d.present_stats.present_timeouts;
                if (d.watch.remake(std::chrono::steady_clock::now())) d.need_rebuild = true;  // (as below)
                return d.not_shown("the display hasn't shown the picture before (asleep, or the window covered?)");
            }
            if (w != VK_SUBOPTIMAL_KHR && !d.surface_ready(w, "vkWaitForPresentKHR")) {
                record_wait();
                return d.not_shown(d.why_not);
            }
        }
        const VkResult r = vkAcquireNextImageKHR(d.gpu.device, d.swapchain, remaining_ns(deadline),
                                               slot.acquired, VK_NULL_HANDLE, &index);
        acquired_result = r;
        record_wait();
        if (r == VK_TIMEOUT || r == VK_NOT_READY) {  // (the semaphore wasn't signalled: nothing to undo)
            ++d.present_stats.acquire_timeouts;
            (void)d.not_shown("the display hands no image back to draw in (asleep, or the window covered?)");
            // (A display that never gives them back: new ones, now and then.)
            if (d.watch.remake(std::chrono::steady_clock::now())) d.need_rebuild = true;
            return false;
        }
        if (r != VK_SUBOPTIMAL_KHR && !d.surface_ready(r, "vkAcquireNextImageKHR")) return d.not_shown(d.why_not);
        dst = d.swap_images[index];
        dst_view = d.swap_views[index];
        dst_size = d.extent;
    } else {
        for (const Submission& s : d.submissions) wait_fence(d.gpu.device, s.done, "the last picture");
        dst = d.target.image;
        dst_view = d.target.view;
        dst_size = {d.target.width, d.target.height};
        place_picture(dst_size);
    }
    // From here the picture is drawn: the uploads into their staging buffers (no submission is reading them).
    if (rgba) {
        d.stage(d.staging, d.frame, main.w, main.h, rgba);
        ++d.upload_revision;
    }
    if (rgba2) d.stage(d.staging2, d.frame2, second->w, second->h, rgba2);
    if (!main.image) {
        d.last_upload = main;
        d.last_upload_had_second = second && !second->image;
        if (d.last_upload_had_second) d.last_upload_second = *second;
        d.uploaded_any = true;
    }
    // The main picture's SMAA and FSR (FSR where it is shown larger than it is, and not at whole multiples, where its
    // pixels are the point): what the look samples is their result, through the sampler the settings ask for (FSR's
    // smoothly: it is the size it's shown at). The second is always smooth: it is drawn smaller than it is. (The
    // fences were waited for: no set is in use.)
    // (One switched off a while ago gives its images' memory back: once, with both pictures done.)
    if (d.post.wants_release()) {
        for (const Submission& s : d.submissions) wait_fence(d.gpu.device, s.done, "the last picture");
        d.post.release();
    }
    const Post::Result fx = d.post.prepare(main.image ? main.view : d.frame.view, main.image ? main.revision : d.upload_revision, main.w,
                                           main.h, d.picture.smaa, want_fsr, placed.extent.width, placed.extent.height, d.picture.sharpness);
    const VkDescriptorImageInfo ii[2]{
        {d.picture.smooth || d.picture.look == Look::crt || fx.fsr ? d.linear : d.nearest, fx.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {d.linear, second && second->image ? second->view : d.frame2.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkWriteDescriptorSet wr[2]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    for (int i = 0; i < 2; ++i) {
        wr[i].dstSet = i ? slot.set2 : slot.set;
        wr[i].descriptorCount = 1;
        wr[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wr[i].pImageInfo = &ii[i];
    }
    vkUpdateDescriptorSets(d.gpu.device, second ? 2 : 1, wr, 0, nullptr);

    // read_window_next: the drawn image copied out before it is presented (where the swapchain allows it).
    const uint64_t read_epoch = d.window_read_epoch;
    std::vector<WindowReader> readers;
    Buffer read_buf;
    const bool bgra = d.swap_format == VK_FORMAT_B8G8R8A8_UNORM || d.swap_format == VK_FORMAT_B8G8R8A8_SRGB;
    if (d.window && !d.window_readers.empty()) {
        readers.swap(d.window_readers);
        const bool rgba_swap = d.swap_format == VK_FORMAT_R8G8B8A8_UNORM || d.swap_format == VK_FORMAT_R8G8B8A8_SRGB;
        if (d.swap_copyable && (bgra || rgba_swap))
            read_buf = Buffer::try_readback(d.gpu, VkDeviceSize{dst_size.width} * dst_size.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    }

    VkResult presented = VK_SUCCESS;
    uint64_t id = 0;
    VkRect2D picture_rect{};
    Rect inset_bounds{};
    {
        // (From here to the present, the queue is in use: the overlay's own submissions too, a font's upload.)
        const auto q = d.lock_queue();
        check(vkResetFences(d.gpu.device, 1, &slot.done), "vkResetFences");
        check(vkResetCommandBuffer(slot.cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(slot.cmd, &bi), "vkBeginCommandBuffer");
        picture_rect = d.record(slot, dst, dst_view, dst_size, d.window ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, main,
                 second, rgba != nullptr, rgba2 != nullptr, fx.reads_source, inset_bounds);
        if (read_buf.buffer && (read_epoch != d.window_read_epoch || d.window_closed)) read_buf.destroy(d.gpu);
        if (read_buf.buffer) {
            transition(slot.cmd, dst, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {dst_size.width, dst_size.height, 1};
            vkCmdCopyImageToBuffer(slot.cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, read_buf.buffer, 1, &region);
            readback_to_host(slot.cmd);
            transition(slot.cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        }
        check(vkEndCommandBuffer(slot.cmd), "vkEndCommandBuffer");

        VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cbi.commandBuffer = slot.cmd;
        VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        wait.semaphore = slot.acquired;
        // (The window's image is first touched as it is drawn into: what comes before, the copies and
        // the effects, needn't wait for the display to let it go. transition() depends on every stage.)
        wait.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &cbi;
        if (d.window) {
            signal.semaphore = d.rendered[index];
            signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            si.waitSemaphoreInfoCount = 1;
            si.pWaitSemaphoreInfos = &wait;
            si.signalSemaphoreInfoCount = 1;
            si.pSignalSemaphoreInfos = &signal;
        }
        queue_submit(d.gpu, si, slot.done);
        if (!d.window) d.headless_pixels_ready = true;
        if (d.window) {
            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &d.rendered[index];
            pi.swapchainCount = 1;
            pi.pSwapchains = &d.swapchain;
            pi.pImageIndices = &index;
            id = ++d.present_id;
            VkPresentIdKHR pid{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
            pid.swapchainCount = 1;
            pid.pPresentIds = &id;
            if (d.gpu.present_wait) pi.pNext = &pid;
            presented = vkQueuePresentKHR(d.gpu.queue, &pi);
        }
    }
    const auto accepted_at = std::chrono::steady_clock::now();
    d.next_submission ^= 1u;
    d.present_stats.uploads += uint32_t(rgba != nullptr) + uint32_t(rgba2 != nullptr);
    d.present_stats.smaa_passes += fx.smaa_pass ? 3u : 0u;
    d.present_stats.fsr_passes += uint32_t(fx.easu_pass) + uint32_t(fx.rcas_pass);
    const bool shown = presented == VK_SUCCESS || presented == VK_SUBOPTIMAL_KHR;
#if defined(__ANDROID__)
    if (d.window && shown) {
        // A selected driver has completed its first present. Leave the marker behind only if
        // the process never got this far. The launcher then stops repeating that startup.
        static const bool turnip_started = [] {
            if (const char* path = std::getenv("QILIN_TURNIP_STARTUP"); path && *path) {
                if (const char* ready = std::getenv("QILIN_TURNIP_READY"); ready && std::rename(path, ready) == 0)
                    return true;
                (void)std::remove(path);
            }
            return true;
        }();
        (void)turnip_started;
    }
#endif
    std::vector<uint8_t> pixels;
    if (read_buf.buffer) {
        wait_fence(d.gpu.device, slot.done, "a picture to be read back");
        if (shown) {
            read_buf.invalidate(d.gpu, 0, read_buf.size);
            const auto* p = static_cast<const uint8_t*>(read_buf.mapped);
            pixels.assign(p, p + read_buf.size);
            if (bgra)
                for (size_t i = 0; i + 3 < pixels.size(); i += 4) std::swap(pixels[i], pixels[i + 2]);
        }
        read_buf.destroy(d.gpu);
    }
    if (read_epoch != d.window_read_epoch) readers.clear();
    if (d.window_closed) {
        d.finish_window_reads(readers, read_epoch, {}, 0, 0);
        return false;
    }
    if (!shown && !readers.empty()) {
        // Preserve request order if the frame was rejected and the overlay queued another capture.
        d.window_readers.insert(d.window_readers.begin(), std::make_move_iterator(readers.begin()),
                                std::make_move_iterator(readers.end()));
        readers.clear();
    }
    if (d.window) {
        // (After the queue's lock is let go: a lost surface is made again, which takes it.)
        if (presented == VK_SUBOPTIMAL_KHR || (presented == VK_SUCCESS && acquired_result == VK_SUBOPTIMAL_KHR)) {
            if (d.suboptimal_rebuilds < 3) {
                ++d.suboptimal_rebuilds;
                d.need_rebuild = true;
            }
        }
        else {
            if (!d.surface_ready(presented, "vkQueuePresentKHR")) return d.not_shown(d.why_not);
            d.suboptimal_rebuilds = 0;
        }
        d.waitable_id = id;
        d.surfaces_lost = 0;
        if (const std::string said = d.watch.shown(std::chrono::steady_clock::now()); !said.empty()) say("display: %s", said.c_str());
        d.hidden_next = {};
        ++d.present_stats.presents;
    }
    d.pic_x = float(picture_rect.offset.x), d.pic_y = float(picture_rect.offset.y);
    d.pic_w = float(picture_rect.extent.width), d.pic_h = float(picture_rect.extent.height);
    d.inset = inset_bounds;
    if (new_picture) d.count_new(accepted_at);
    d.finish_window_reads(readers, read_epoch, std::move(pixels), dst_size.width, dst_size.height);
    return true;
}

void Display::present(uint32_t width, uint32_t height, const uint8_t* rgba, float aspect, uint32_t lines) {
    Impl& d = *impl_;
    const uint32_t most = d.gpu.properties.limits.maxImageDimension2D;
    if (!rgba || !width || !height || width > most || height > most) {
        d.counting = false;
        return;
    }
    if (!d.show({VK_NULL_HANDLE, VK_NULL_HANDLE, width, height, aspect, lines, 0}, nullptr, rgba, nullptr, true))
        d.counting = false;
}

bool Display::present_image(VkImage image, VkImageView view, uint32_t width, uint32_t height, float aspect, uint32_t lines,
                            bool new_picture, uint64_t source_revision) {
    Impl& d = *impl_;
    const auto limit = d.gpu.properties.limits.maxImageDimension2D;
    if (!image || !view || !width || !height || width > limit || height > limit) {
        d.counting = false;
        return false;
    }
    if (!new_picture) d.counting = false;  // a paused menu isn't a frame time
    const bool shown = d.show({image, view, width, height, aspect, lines, source_revision}, nullptr, nullptr, nullptr, new_picture);
    if (!shown) d.counting = false;
    return shown;
}

void Display::present_pair(const Frame& main, const Frame& second) {
    Impl& d = *impl_;
    const uint32_t most = d.gpu.properties.limits.maxImageDimension2D;
    const auto fits = [most](const Frame& f) { return f.rgba && f.width && f.height && f.width <= most && f.height <= most; };
    if (!fits(main)) {
        d.counting = false;
        return;
    }
    const Impl::Src b{VK_NULL_HANDLE, VK_NULL_HANDLE, second.width, second.height, second.aspect, second.lines, 0};
    const bool with_second = fits(second);
    if (!d.show({VK_NULL_HANDLE, VK_NULL_HANDLE, main.width, main.height, main.aspect, main.lines, 0}, with_second ? &b : nullptr,
               main.rgba, with_second ? second.rgba : nullptr, true))
        d.counting = false;
}

void Display::present_images(const Drawn& main, const Drawn& second) {
    Impl& d = *impl_;
    const auto limit = d.gpu.properties.limits.maxImageDimension2D;
    const auto fits = [limit](const Drawn& frame) {
        return frame.image && frame.view && frame.width && frame.height && frame.width <= limit && frame.height <= limit;
    };
    if (!fits(main)) {
        d.counting = false;
        return;
    }
    const Impl::Src b{second.image, second.view, second.width, second.height, second.aspect, second.lines, 0};
    if (!d.show({main.image, main.view, main.width, main.height, main.aspect, main.lines, 0}, fits(second) ? &b : nullptr, nullptr,
               nullptr, true))
        d.counting = false;
}

void Display::set_inset(float fraction) { impl_->inset_fraction = std::isfinite(fraction) ? fraction : 0.0f; }

bool Display::mouse_on_inset(float& u, float& v) const {
    const Impl& d = *impl_;
    return point_in(d.inset, d.mouse_x, d.mouse_y, u, v);
}

bool Display::mouse_on_picture(float& u, float& v) const {
    const Impl& d = *impl_;
    float a = 0, b = 0;
    if (!point_in({d.pic_x, d.pic_y, d.pic_w, d.pic_h}, d.mouse_x, d.mouse_y, a, b)) return false;
    float iu = 0, iv = 0;
    if (point_in(d.inset, d.mouse_x, d.mouse_y, iu, iv)) return false;  // the second picture is over it there
    u = a, v = b;
    return true;
}

Display::PresentStats Display::take_present_stats() {
    const PresentStats s = impl_->present_stats;
    impl_->present_stats = {};
    return s;
}
const FrameTimes& Display::frame_times() const { return impl_->times; }
void Display::set_queue_lock(std::mutex* lock) { impl_->queue_lock = lock; }

void Display::present_again(bool drawn_too) {
    Impl& d = *impl_;
    d.counting = false;  // the pause isn't a frame time
    if (drawn_too && d.shown_any && d.last.image) {
        const Impl::Src main = d.last, second = d.last_second;  // (copies: show() sets them again)
        d.show(main, d.last_had_second ? &second : nullptr, nullptr, nullptr);
    } else if (d.uploaded_any) {
        const Impl::Src main = d.last_upload, second = d.last_upload_second;
        d.show(main, d.last_upload_had_second ? &second : nullptr, nullptr, nullptr);
    } else {
        static const uint8_t black[4] = {0, 0, 0, 255};
        d.show({VK_NULL_HANDLE, VK_NULL_HANDLE, 1, 1, 16.0f / 9.0f, 0, 0}, nullptr, black, nullptr);
    }
}

void Display::set_pipeline_cache(VkPipelineCache cache) {
    impl_->pipeline_cache = cache;
    impl_->post.set_pipeline_cache(cache);
}

// The button printed B or Circle; the right one where the pad's letters aren't known.
static bool b_button_held(SDL_Gamepad* pad) {
    for (const SDL_GamepadButton button : {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH}) {
        const SDL_GamepadButtonLabel label = SDL_GetGamepadButtonLabel(pad, button);
        if (label == SDL_GAMEPAD_BUTTON_LABEL_B || label == SDL_GAMEPAD_BUTTON_LABEL_CIRCLE) return SDL_GetGamepadButton(pad, button);
    }
    return SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST);
}

std::vector<Display::Controller> Display::controllers() const {
    std::vector<Controller> all;
    const Impl& d = *impl_;
    for (const Impl::Pad& pad : d.pads) {
        Controller c;
        const char* const name = SDL_GetGamepadName(pad.pad);
        c.name = name ? name : "a controller";
        for (unsigned place = 0; place < Impl::kPlaces; ++place)
            if (d.at_place(place) == &pad) c.player = int(place);
        if (focused()) {
            for (const auto& m : kGamepadButtons)
                if (SDL_GetGamepadButton(pad.pad, m.sdl)) c.buttons |= m.bit;
            c.b_held = b_button_held(pad.pad);
            const auto axis = [&](SDL_GamepadAxis a) { return std::clamp(float(SDL_GetGamepadAxis(pad.pad, a)) / 32767.0f, -1.0f, 1.0f); };
            c.lx = axis(SDL_GAMEPAD_AXIS_LEFTX), c.ly = axis(SDL_GAMEPAD_AXIS_LEFTY);
            c.rx = axis(SDL_GAMEPAD_AXIS_RIGHTX), c.ry = axis(SDL_GAMEPAD_AXIS_RIGHTY);
            c.lt = std::max(axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), 0.0f), c.rt = std::max(axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), 0.0f);
        }
        int percent = -1;
        const SDL_PowerState power = SDL_GetGamepadPowerInfo(pad.pad, &percent);
        c.battery = power == SDL_POWERSTATE_ON_BATTERY || power == SDL_POWERSTATE_CHARGING || power == SDL_POWERSTATE_CHARGED ? percent : -1;
        c.charging = power == SDL_POWERSTATE_CHARGING;
        const SDL_PropertiesID can = SDL_GetGamepadProperties(pad.pad);
        c.rumbles = SDL_GetBooleanProperty(can, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
        all.push_back(std::move(c));
    }
    return all;
}

void Display::phone_rumble(float strength) {
    Impl& d = *impl_;
    if (!d.window || !focused() || !std::isfinite(strength)) strength = 0.0f;
    const auto level = Uint16(std::lround(std::clamp(strength, 0.0f, 1.0f) * 65535.0f));
    d.phone_motor.update(SDL_GetTicks(), level, level);
}

void Display::phone_tap() {
    if (impl_->window && focused()) impl_->phone_motor.tap(SDL_GetTicks());
}

void Display::pause_frame_times() { impl_->counting = false; }

Gpu& Display::gpu() { return impl_->gpu; }

std::vector<uint8_t> Display::read_back() {
    Impl& d = *impl_;
    if (d.window) die("read_back is for headless displays");
    if (!d.headless_pixels_ready) return {};
    for (const Impl::Submission& s : d.submissions) wait_fence(d.gpu.device, s.done, "the last picture");
    const Impl::Submission& slot = d.latest_submission();
    Buffer out = Buffer::readback(d.gpu, VkDeviceSize{d.target.width} * d.target.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    check(vkResetFences(d.gpu.device, 1, &slot.done), "vkResetFences");
    check(vkResetCommandBuffer(slot.cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    check(vkBeginCommandBuffer(slot.cmd, &bi), "vkBeginCommandBuffer");
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {d.target.width, d.target.height, 1};
    vkCmdCopyImageToBuffer(slot.cmd, d.target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buffer, 1, &region);
    readback_to_host(slot.cmd);
    check(vkEndCommandBuffer(slot.cmd), "vkEndCommandBuffer");
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = slot.cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    {
        const auto q = d.lock_queue();
        queue_submit(d.gpu, si, slot.done);
    }
    wait_fence(d.gpu.device, slot.done, "a picture to be read back");
    out.invalidate(d.gpu, 0, out.size);
    const auto* p = static_cast<const uint8_t*>(out.mapped);
    std::vector<uint8_t> pixels(p, p + out.size);
    out.destroy(d.gpu);
    return pixels;
}

void Display::read_window_next(std::function<void(std::vector<uint8_t> rgba, uint32_t width, uint32_t height)> done) {
    Impl& d = *impl_;
    if (!done) {
        ++d.window_read_epoch;
        d.window_readers.clear();
        if (!d.swapchain || !d.built_for_copy) d.want_copyable = false;
        return;
    }
    if (!d.window || d.window_closed) {
        done({}, 0, 0);
        return;
    }
    d.window_readers.push_back(std::move(done));
    d.want_copyable = true;  // (the swapchain is made again, copyable, at the next present if it isn't)
}

const std::string& Display::device_name() const { return impl_->gpu.label; }

void Display::set_picture(const Picture& p) {
    const Picture defaults;
    const auto strength = [](float value, float fallback) {
        return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
    };
    impl_->picture = p;
    impl_->picture.scanlines = strength(p.scanlines, defaults.scanlines);
    impl_->picture.mask = strength(p.mask, defaults.mask);
    impl_->picture.sharpness = strength(p.sharpness, defaults.sharpness);
    impl_->colours = colours_of(p);
}
VkPipelineCache Display::pipeline_cache() const { return impl_->pipeline_cache; }
const Picture& Display::picture() const { return impl_->picture; }
bool Display::fsr_available() const { return impl_->post.fsr_available(); }

#if defined(QILIN_IOS) || defined(__ANDROID__)
bool Display::fullscreen() const { return impl_->window != nullptr; }  // the whole screen, always
#else
bool Display::fullscreen() const { return impl_->window && (SDL_GetWindowFlags(impl_->window) & SDL_WINDOW_FULLSCREEN) != 0; }
#endif
// The fullscreen mode for even frames: the desktop's (borderless) when its
// refresh is a whole multiple of 60 Hz (or of 59.94) within 0.5%, or with
// variable refresh; else the highest mode at the same size that is, if any.
static const SDL_DisplayMode* even_mode(SDL_DisplayID id, const Picture& p, std::string& why) {
    const SDL_DisplayMode* desk = SDL_GetDesktopDisplayMode(id);
    if (!desk || p.variable_refresh || !p.match_refresh || !p.vsync) return nullptr;
    const auto even = [](const SDL_DisplayMode& m) {
        const double hz = display_refresh(m.refresh_rate_numerator, m.refresh_rate_denominator, m.refresh_rate).hz();
        for (int k = 1; k <= 8; ++k)
            if (std::fabs(hz / k - 60.0) <= 0.3 || std::fabs(hz / k - 59.94) <= 0.3) return true;
        return false;
    };
    if (even(*desk)) return nullptr;
    // A desktop whose refresh the system doesn't say (0: some Wayland compositors, remote
    // sessions) isn't known to be uneven: it is kept, rather than switched to another mode.
    if (!(display_refresh(desk->refresh_rate_numerator, desk->refresh_rate_denominator, desk->refresh_rate).hz() > 0)) return nullptr;
    int n = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(id, &n);
    const SDL_DisplayMode* best = nullptr;
    for (int i = 0; modes && i < n; ++i)
        // (At the desktop's pixel density too: a Retina desktop's 1x mode of the same size is a quarter of its pixels.)
        if (modes[i]->w == desk->w && modes[i]->h == desk->h && modes[i]->pixel_density == desk->pixel_density && even(*modes[i]) &&
            (!best || modes[i]->refresh_rate > best->refresh_rate))
            best = modes[i];
    char line[320];
    if (best)
        std::snprintf(line, sizeof line, "fullscreen at %dx%d %.2f Hz: the desktop's %.2f Hz isn't a multiple of 60 Hz (frames would be uneven)",
                      best->w, best->h, double(best->refresh_rate), double(desk->refresh_rate));
    else
        std::snprintf(line, sizeof line, "the desktop's %.2f Hz isn't a multiple of 60 Hz and the display has no mode at %dx%d that is: "
                      "frames are uneven (variable refresh, if the display has it, shows them evenly)",
                      double(desk->refresh_rate), desk->w, desk->h);
    why = line;
    static SDL_DisplayMode chosen;  // SDL keeps a pointer to the mode it's given only for the call
    if (best) chosen = *best;
    SDL_free(modes);
    return best ? &chosen : nullptr;
}

void Display::set_fullscreen(bool on) {
    if (!impl_->window) return;
    // (In Steam's game mode over the whole screen whatever is asked: a smaller window would be blurred up to it.)
    on = on || steam_game_mode();
    impl_->fullscreen_on(on, SDL_GetDisplayForWindow(impl_->window));
}
// A mode is its display's: SDL takes the window to the display of the mode it's given.
// (From Billy Hatcher's host.)
void Display::Impl::fullscreen_on(bool on, SDL_DisplayID display) {
#if defined(QILIN_IOS) || defined(__ANDROID__)
    return;  // the whole screen, always: no modes to choose
#endif
    std::string why;
    // (Steam's game mode has the screen itself and only pretends to change its mode.)
    const SDL_DisplayMode* mode = on && !steam_game_mode() ? even_mode(display, picture, why) : nullptr;
    mode_note = why;
    mode_display = on ? display : 0;
    // nullptr: borderless, at the desktop's mode. A refusal (no such mode
    // any more, a compositor's) leaves the window as it was: said, in the
    // log and under the menu's setting, rather than nothing happening.
    if (!SDL_SetWindowFullscreenMode(window, mode) || !SDL_SetWindowFullscreen(window, on)) {
        mode_note = std::string(on ? "Fullscreen" : "Leaving fullscreen") + " was refused: " + SDL_GetError();
        say("display: %s", mode_note.c_str());
    }
}
bool Display::take_fullscreen_changed() { return std::exchange(impl_->fullscreen_changed, false); }
bool Display::window_geometry(int& x, int& y, uint32_t& width, uint32_t& height, bool& maximized) const {
    SDL_Window* w = impl_->window;
    if (!w) return false;
    const SDL_WindowFlags flags = SDL_GetWindowFlags(w);
    if (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED)) return false;
    const bool max = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    int px = 0, py = 0, pw = 0, ph = 0;
    if (!SDL_GetWindowPosition(w, &px, &py) || !SDL_GetWindowSize(w, &pw, &ph) || pw <= 0 || ph <= 0) return false;
    maximized = max;
    if (!max) x = px, y = py, width = uint32_t(pw), height = uint32_t(ph);
    return true;
}
const std::string& Display::mode_note() const { return impl_->mode_note; }

std::vector<std::string> Display::monitors() const {
    std::vector<std::string> out;
    if (!impl_->window) return out;
    for (auto& [id, name] : named_displays()) out.push_back(std::move(name));
    return out;
}
void Display::move_to(const std::string& monitor) {
    SDL_Window* w = impl_->window;
    if (!w) return;
    const SDL_DisplayID id = display_named(monitor);
    const bool full = fullscreen();
    if (full) SDL_SetWindowFullscreen(w, false);
    // Made to fit the new display: a window brought from a large one to a small one was centred there
    // larger than it, its title bar out of reach.
    if (SDL_Rect free_area{}; !(SDL_GetWindowFlags(w) & SDL_WINDOW_MAXIMIZED) && SDL_GetDisplayUsableBounds(id, &free_area)) {
        int ww = 0, wh = 0;
        if (SDL_GetWindowSize(w, &ww, &wh)) {
            const int before_w = ww, before_h = wh;
            fit_window(ww, wh, free_area.w, free_area.h);
            if (ww != before_w || wh != before_h) SDL_SetWindowSize(w, ww, wh);
        }
    }
    const int at = int(SDL_WINDOWPOS_CENTERED_DISPLAY(id));
    std::string refused;
    if (!SDL_SetWindowPosition(w, at, at)) {
        refused = "The window couldn't be moved to " + (monitor.empty() ? std::string("the main display") : monitor) + ": " + SDL_GetError();
        say("display: %s", refused.c_str());
    }
    // (Not the mode chosen before: that is the old display's, and would take the window back there.)
    if (full) impl_->fullscreen_on(true, id);
    if (!refused.empty()) impl_->mode_note = refused;  // (shown under the menu's Display, as fullscreen's notes are)
}

void* Display::sdl_window() const { return impl_->window; }
VkFormat Display::swap_format() const { return impl_->window ? impl_->swap_format : VK_FORMAT_UNDEFINED; }
uint32_t Display::swap_image_count() const { return static_cast<uint32_t>(impl_->swap_images.size()); }
void Display::set_event_hook(std::function<bool(const void*)> hook) { impl_->hook = std::move(hook); }
void Display::set_overlay(std::function<void(VkCommandBuffer)> overlay) { impl_->overlay = std::move(overlay); }
// Windows runs a window's move and resize in a loop of its own, inside the message pump: poll's
// SDL_PollEvent doesn't return until the mouse is let go, and the game stood still for as long. SDL
// ticks that loop with an expose event marked as a live resize, which an event watch sees as it is
// sent: the step runs then. (From Punch-Out's.)
void Display::set_live_resize(std::function<void()> step) {
    Impl& d = *impl_;
    d.live_step = std::move(step);
    if (d.window && !d.live_watched) d.live_watched = SDL_AddEventWatch(Impl::live_watch, &d);
}
std::vector<std::string> Display::refused_controllers() const { return impl_->window ? refused_pads() : std::vector<std::string>{}; }

}  // namespace qilin::host
