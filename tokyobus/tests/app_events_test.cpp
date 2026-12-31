// What a phone or tablet tells the app (out of the front, in front again, short of memory) reaches what main.cpp and the
// menu do about it. SDL never queues these events: it tells only its event watches. So each one is sent here as SDL's own
// Android and iOS code sends it, and followed through the display to the same calls the game uses.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>

#include "qilin/host/display.hpp"
#include "qilin/host/vulkan.hpp"

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL %s\n", what);
    ++g_failures;
}
bool vulkan_13_device() {
    if (volkInitialize() != VK_SUCCESS || volkGetInstanceVersion() < VK_API_VERSION_1_3) return false;
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    VkInstance inst;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) return false;
    volkLoadInstance(inst);
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(inst, &n, devs.data());
    bool ok = false;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        ok |= p.apiVersion >= VK_API_VERSION_1_3;
    }
    vkDestroyInstance(inst, nullptr);
    return ok;
}
bool headless_surface() {
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> all(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, all.data());
    for (const VkExtensionProperties& e : all)
        if (std::strcmp(e.extensionName, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME) == 0) return true;
    return false;
}
}  // namespace

int main() {
    // Nothing on somebody's desktop unless asked (padtest.cpp's rule): the offscreen driver, which needs a headless surface.
    const bool offscreen = !std::getenv("QILIN_WINDOW_TESTS") && !std::getenv("QILIN_REQUIRE_GRAPHICS");
    if (offscreen) SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "offscreen", SDL_HINT_OVERRIDE);
    if (!vulkan_13_device() || (offscreen && !headless_surface()) || !SDL_Init(SDL_INIT_VIDEO)) {
        std::puts("app_events_test: no Vulkan 1.3 device or no window here (QILIN_WINDOW_TESTS=1 uses a real one): skipped");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }
    // (On a computer in use: the window takes nobody's keyboard.)
    SDL_SetHintWithPriority(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0", SDL_HINT_OVERRIDE);
    {
        qilin::host::Display::Options o;
        o.width = 320, o.height = 180;
        qilin::host::Display display(o);
        // As main.cpp and Menu's constructor set them.
        int left = 0;
        bool away_known = false;
        std::vector<uint32_t> menu_saw;
        display.set_background_step([&] { ++left, away_known = display.in_background(); });
        display.set_event_hook([&](const void* e) { return menu_saw.push_back(static_cast<const SDL_Event*>(e)->type), false; });
        const auto saw = [&](uint32_t type) {
            int n = 0;
            for (const uint32_t t : menu_saw) n += t == type;
            return n;
        };
        check(display.poll() && !display.in_background() && !display.take_low_memory(), "a fresh window: in front, nothing asked for");

        SDL_OnApplicationWillEnterBackground();
        check(left == 1 && away_known, "leaving the front: the game's step has run before SDL's call returns");
        SDL_OnApplicationDidEnterBackground();
        check(display.poll() && display.in_background() && left == 1, "out of the front: the main loop waits, the step ran once");
        check(saw(SDL_EVENT_WILL_ENTER_BACKGROUND) == 1 && saw(SDL_EVENT_DID_ENTER_BACKGROUND) == 1, "the menu lets go of what is held: it sees both words once");

        SDL_OnApplicationWillEnterForeground();
        check(display.in_background(), "not in front yet: still waiting");
        SDL_OnApplicationDidEnterForeground();
        check(display.poll() && !display.in_background(), "in front again: the main loop goes on");

        SDL_OnApplicationDidReceiveMemoryWarning();
        check(display.take_low_memory(), "short of memory: the main loop's next question says so");
        check(!display.take_low_memory(), "and only once");
        display.set_event_hook(nullptr);
    }
    SDL_Quit();
    if (!g_failures) std::puts("app_events_test: all passed");
    return g_failures != 0;
}
