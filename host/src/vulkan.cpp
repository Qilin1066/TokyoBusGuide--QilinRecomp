// Vulkan 1.3 device setup (vulkan.hpp).
#include "qilin/host/vulkan.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "qilin/host/card_choice.hpp"

#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#elif defined(__ANDROID__)
#include <dlfcn.h>
#endif

namespace qilin::host {

namespace {
std::atomic<void (*)(const char*)> g_fatal{nullptr};
std::atomic<bool> g_software{false};  // the device in use is the processor (Gpu::software)
std::atomic<int> g_refuse_submits{0};  // (tests)
std::atomic<bool> g_device_lost{false};
thread_local bool tl_throw_lost = false;
thread_local int tl_lose_after = -1;  // (tests: lose_device_for_test)

// Most calls have no way to say that the device is lost (vkAllocateMemory, vkMapMemory): when one
// fails, the device is asked by the status of a fence that is never submitted.
struct Probe {
    std::mutex lock;
    VkDevice device = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool faults = false;  // (Gpu::device_fault)
} g_probe;
bool gone() {
    const std::lock_guard hold(g_probe.lock);
    return g_probe.fence && vkGetFenceStatus(g_probe.device, g_probe.fence) == VK_ERROR_DEVICE_LOST;
}

// What the driver knows of a device just lost, for the log: without it a report ends at the call that met it.
// (From Grabbed by the Ghoulies'.)
void say_fault() {
    const std::lock_guard hold(g_probe.lock);
    if (!g_probe.device) return;
    if (!g_probe.faults || !vkGetDeviceFaultInfoEXT) {
        std::fputs(QILIN_APP ": the graphics device is lost; this driver gives no reason (no VK_EXT_device_fault)\n", stderr);
        return;
    }
    VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
    VkResult got = vkGetDeviceFaultInfoEXT(g_probe.device, &counts, nullptr);
    std::vector<VkDeviceFaultAddressInfoEXT> addresses(std::min(counts.addressInfoCount, 4u));
    std::vector<VkDeviceFaultVendorInfoEXT> vendor(std::min(counts.vendorInfoCount, 4u));
    VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
    if (got == VK_SUCCESS) {
        counts.addressInfoCount = static_cast<uint32_t>(addresses.size()), counts.vendorInfoCount = static_cast<uint32_t>(vendor.size());
        counts.vendorBinarySize = 0;
        info.pAddressInfos = addresses.empty() ? nullptr : addresses.data();
        info.pVendorInfos = vendor.empty() ? nullptr : vendor.data();
        got = vkGetDeviceFaultInfoEXT(g_probe.device, &counts, &info);
    }
    if (got != VK_SUCCESS && got != VK_INCOMPLETE) {
        std::fprintf(stderr, QILIN_APP ": the graphics device is lost; the driver's reason can't be read (%s)\n", result_name(got));
        return;
    }
    addresses.resize(std::min<size_t>(addresses.size(), counts.addressInfoCount));
    vendor.resize(std::min<size_t>(vendor.size(), counts.vendorInfoCount));
    std::fprintf(stderr, QILIN_APP ": the graphics device is lost; the driver's reason: %s\n", detail::fault_text(info, addresses, vendor).c_str());
}

VkResult submit_once(const Gpu& gpu, const VkSubmitInfo2& info, VkFence fence) {
    if (g_refuse_submits.load(std::memory_order_relaxed) > 0) {
        g_refuse_submits.fetch_sub(1);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    return vkQueueSubmit2(gpu.queue, 1, &info, fence);
}
}  // namespace

void set_fatal_handler(void (*handler)(const char* message)) { g_fatal.store(handler, std::memory_order_release); }

#if defined(QILIN_IOS)
PFN_vkGetInstanceProcAddr moltenvk_loader();  // moltenvk.cpp
#endif

void die(const char* format, ...) {
    char text[2048];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    if (const auto handler = g_fatal.load(std::memory_order_acquire)) handler(text);  // (doesn't return)
    std::fprintf(stderr, QILIN_APP ": %s\n", text);
    std::fflush(nullptr);
#if defined(QILIN_IOS)
    ios::show_fatal(text);
#endif
    std::_Exit(70);
}

const char* result_name(VkResult r) {
    switch (r) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_INCOMPLETE: return "VK_INCOMPLETE";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_FRAGMENTED_POOL: return "VK_ERROR_FRAGMENTED_POOL";
    case VK_ERROR_OUT_OF_POOL_MEMORY: return "VK_ERROR_OUT_OF_POOL_MEMORY";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    case VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT: return "VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT";
    default: return "an unknown result";
    }
}

std::string detail::fault_text(const VkDeviceFaultInfoEXT& info, std::span<const VkDeviceFaultAddressInfoEXT> addresses,
                               std::span<const VkDeviceFaultVendorInfoEXT> vendor) {
    const auto text = [](const char (&t)[VK_MAX_DESCRIPTION_SIZE]) { return std::string(t, std::find(t, t + sizeof t, '\0')); };
    const auto kind = [](VkDeviceFaultAddressTypeEXT type) {
        switch (type) {
        case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT: return "read of";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT: return "write to";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT: return "execution of";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT:
        case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT:
        case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT: return "instruction at";
        default: return "address";
        }
    };
    std::string out = text(info.description);
    if (out.empty()) out = "(no words)";
    char line[96];
    for (const auto& a : addresses) {
        std::snprintf(line, sizeof line, "; %s 0x%llx (give or take 0x%llx)", kind(a.addressType),
                      static_cast<unsigned long long>(a.reportedAddress), static_cast<unsigned long long>(a.addressPrecision));
        out += line;
    }
    for (const auto& v : vendor) {
        std::snprintf(line, sizeof line, " (code 0x%llx, data 0x%llx)", static_cast<unsigned long long>(v.vendorFaultCode),
                      static_cast<unsigned long long>(v.vendorFaultData));
        out += "; " + text(v.description) + line;
    }
    return out;
}

bool throw_lost(bool on) { return std::exchange(tl_throw_lost, on); }
bool device_lost() { return g_device_lost.load(std::memory_order_relaxed); }
void lose_device_for_test(int after) { tl_lose_after = after; }

void check(VkResult r, const char* what) {
    const bool pretended = tl_lose_after >= 0 && tl_lose_after-- == 0;
    if (pretended) r = VK_ERROR_DEVICE_LOST;
    if (r == VK_SUCCESS) return;
    if (r != VK_ERROR_DEVICE_LOST && gone()) r = VK_ERROR_DEVICE_LOST;
    if (r == VK_ERROR_DEVICE_LOST) {
        // (Once a device. One that only a test calls lost may not be asked.)
        if (!g_device_lost.exchange(true) && !pretended) say_fault();
        if (tl_throw_lost) throw DeviceLost{what};
    }
    // What a player can do about the commonest: a driver that stopped is the driver's (or the
    // GPU's) failure, not something a restart of this program alone prevents next time.
    // (From Mario Kart: Double Dash!!'s host.)
    const char* hint = r == VK_ERROR_DEVICE_LOST
                           ? ": the graphics driver stopped or reset the GPU (a driver crash or timeout, the GPU removed, or "
                             "the PC woken from sleep with a driver that loses its devices). Start the game again; if it "
                             "happens again, update the graphics driver"
                       : r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY
                           ? ": out of memory (a lower render resolution in the settings, F1, needs less)"
                           : "";
    die("Vulkan: %s failed with %s (%d)%s", what, result_name(r), static_cast<int>(r), hint);
}

void refuse_submits_for_test(int count) { g_refuse_submits.store(count); }

// (From Grabbed by the Ghoulies'.)
void queue_submit(const Gpu& gpu, const VkSubmitInfo2& info, VkFence fence, const std::function<void()>& make_room) {
    constexpr int kTries = 60;
    const auto short_of_memory = [](VkResult r) { return r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY; };
    VkResult r = submit_once(gpu, info, fence);
    for (int k = 0; short_of_memory(r) && k < kTries; ++k) {
        if (k == 0) {
            // (It can be so at every frame for as long as the other program holds the memory.)
            static std::atomic<int64_t> said{0};
            const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            if (const int64_t before = said.load(); before == 0 || now - before >= 60) {
                said = now;
                std::fprintf(stderr, QILIN_APP ": Vulkan: %s has no memory for a frame's work just now: trying again for %d seconds (said once a minute)\n",
                             gpu.name.c_str(), kTries / 20);
            }
            (void)vkQueueWaitIdle(gpu.queue);
            if (make_room) make_room();
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        r = submit_once(gpu, info, fence);
    }
    check(r, "vkQueueSubmit2");
}

void wait_fence(VkDevice device, VkFence fence, const char* what) {
    // In one-second waits, counted (not the clock: a computer asleep part way through isn't the GPU's time).
    constexpr unsigned kSaid = 5, kGiveUp = 30;
    for (unsigned waited = 0;; ++waited) {
        const VkResult r = vkWaitForFences(device, 1, &fence, VK_TRUE, 1'000'000'000);
        if (r == VK_SUCCESS) {
            if (waited >= kSaid) std::fprintf(stderr, QILIN_APP ": Vulkan: the GPU finished %s after %u s\n", what, waited);
            return;
        }
        if (r != VK_TIMEOUT) check(r, what);
        if (waited + 1 == kSaid) std::fprintf(stderr, QILIN_APP ": Vulkan: the GPU hasn't finished %s in %u s (still waiting)\n", what, kSaid);
        // (Not on the processor: it is slow, not hung.)
        if (waited + 1 == kGiveUp && !g_software.load(std::memory_order_relaxed))
            die("Vulkan: the GPU hasn't finished %s in %u s: the graphics driver has hung, or a Vulkan layer of another "
                "program's (an overlay or recorder: Steam's, OBS's, RivaTuner's...; the log lists them) holds the GPU. "
                "Start the game again; if it happens again, close those programs or start the game with "
                "QILIN_VULKAN_LAYERS=off, and update the graphics driver",
                what, kGiveUp);
    }
}

namespace {

bool has_extension(std::span<const VkExtensionProperties> extensions, const char* name) {
    for (const auto& e : extensions)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

std::vector<VkExtensionProperties> device_extensions(VkPhysicalDevice device) {
    std::vector<VkExtensionProperties> extensions;
    check(detail::enumerate(extensions, [&](uint32_t* count, VkExtensionProperties* entries) {
        return vkEnumerateDeviceExtensionProperties(device, nullptr, count, entries);
    }), "vkEnumerateDeviceExtensionProperties");
    return extensions;
}

// Why a device below 1.3 can't be used, for the message: its version, and which of what the
// renderer takes from 1.3 the driver doesn't offer as an extension either.
std::string older_than_1_3(VkPhysicalDevice device, uint32_t version) {
    std::string why = "its driver has Vulkan " + std::to_string(VK_API_VERSION_MAJOR(version)) + "." +
                      std::to_string(VK_API_VERSION_MINOR(version)) + "." + std::to_string(VK_API_VERSION_PATCH(version)) +
                      ", older than 1.3";
    std::vector<VkExtensionProperties> extensions;
    if (detail::enumerate(extensions, [&](uint32_t* count, VkExtensionProperties* entries) {
            return vkEnumerateDeviceExtensionProperties(device, nullptr, count, entries);
        }) != VK_SUCCESS)
        return why;
    std::string missing;
    for (const char* name : {VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
                             VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME})
        if (!has_extension(extensions, name)) missing += (missing.empty() ? "" : ", ") + std::string(name);
    if (!missing.empty()) why += " and without " + missing;
    return why;
}

struct Candidate {  // a card the renderer can use, and how much it is preferred
    VkPhysicalDevice device;
    uint32_t family;
    VkPhysicalDeviceProperties properties;
    std::vector<VkExtensionProperties> extensions;
    int score;
    std::string label;
};
// What the renderer requires beyond 1.3's mandatory features: each is in
// v3dv's set on a Pi 4. Missing one names it.
struct Requirement {
    const char* name;
    VkBool32 VkPhysicalDeviceVulkan13Features::* f13;
};
constexpr Requirement kRequired13[] = {
    {"dynamicRendering", &VkPhysicalDeviceVulkan13Features::dynamicRendering},
    {"synchronization2", &VkPhysicalDeviceVulkan13Features::synchronization2},
};

}  // namespace

namespace {
std::string g_preferred;

// Other programs' implicit layers: overlays, recorders and shader caches that load into every Vulkan program (by their
// names' starts, any case), and the switches their makers give to keep them out of one (older loaders don't know
// VK_LOADER_LAYERS_DISABLE). Steam's are in by Steam, OBS's and RivaTuner's by their installers, and so on.
constexpr const char* kOverlayLayers[] = {
    "VK_LAYER_VALVE_steam_overlay", "VK_LAYER_VALVE_steam_fossilize", "VK_LAYER_OBS_HOOK",        "VK_LAYER_RTSS",
    "VK_LAYER_OW_OVERLAY",          "VK_LAYER_OW_OBS_HOOK",           "VK_LAYER_bandicam_helper", "VK_LAYER_reshade",
    "VK_LAYER_EOS_Overlay",         "VK_LAYER_MANGOHUD_overlay",
};
constexpr const char* kOverlaySwitches[] = {
    "DISABLE_VK_LAYER_VALVE_steam_overlay_1", "DISABLE_VK_LAYER_VALVE_steam_fossilize_1", "DISABLE_VULKAN_OBS_CAPTURE",
    "DISABLE_RTSS_LAYER", "DISABLE_MANGOHUD",
};
bool g_overlays_left_out = false;

void set_environment(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value);  // (the C library's copy and the process's, which the loader reads)
#else
    setenv(name, value, 1);
#endif
}

// The driver as its maker numbers it, the Vulkan it gives, and the loader's.
std::string driver_text(VkPhysicalDevice device, const VkPhysicalDeviceProperties& properties) {
    VkPhysicalDeviceDriverProperties d{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &d};
    vkGetPhysicalDeviceProperties2(device, &p);
    std::string text = d.driverName[0] ? d.driverName : "a driver";
    if (d.driverInfo[0]) text += std::string(" ") + d.driverInfo;
    const uint32_t api = properties.apiVersion, loader = volkGetInstanceVersion();
    char numbers[120];
    std::snprintf(numbers, sizeof numbers, " (driver version %#x), Vulkan %u.%u.%u, loader %u.%u.%u", static_cast<unsigned>(properties.driverVersion),
                  VK_API_VERSION_MAJOR(api), VK_API_VERSION_MINOR(api), VK_API_VERSION_PATCH(api), VK_API_VERSION_MAJOR(loader),
                  VK_API_VERSION_MINOR(loader), VK_API_VERSION_PATCH(loader));
    return text + numbers;
}
}  // namespace
void Gpu::prefer(const std::string& name) { g_preferred = name; }

bool Gpu::overlay_layer(const std::string& name) {
    for (const char* start : kOverlayLayers) {
        const size_t n = std::strlen(start);
        if (name.size() < n) continue;
        bool same = true;
        for (size_t i = 0; i < n && same; ++i)
            same = std::tolower(static_cast<unsigned char>(name[i])) == std::tolower(static_cast<unsigned char>(start[i]));
        if (same) return true;
    }
    return false;
}

void Gpu::leave_out_overlays() {
    // The loader's filter (1.3.234 and later): each name's start with a star after it, added to what is set already.
    std::string filter;
    if (const char* set = std::getenv("VK_LOADER_LAYERS_DISABLE"); set && *set) filter = set;
    for (const char* start : kOverlayLayers) {
        if (!filter.empty()) filter += ',';
        filter += std::string(start) + "*";
    }
    set_environment("VK_LOADER_LAYERS_DISABLE", filter.c_str());
    for (const char* name : kOverlaySwitches) set_environment(name, "1");
    g_overlays_left_out = true;
}
bool Gpu::overlays_left_out() { return g_overlays_left_out; }

namespace {
#if !defined(QILIN_IOS)
bool initialize_vulkan() {
#if defined(__ANDROID__)
    // GameActivity sets this only after validating the selected driver. SDL opens this same
    // library for its Android surface calls, including after a surface or device is lost.
    if (const char* path = std::getenv("QILIN_TURNIP_LOADER"); path && *path) {
        static const auto get = [path] {
            void* handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
            return handle ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(handle, "vkGetInstanceProcAddr")) : nullptr;
        }();
        if (!get) return false;
        volkInitializeCustom(get);
        return vkCreateInstance != nullptr;
    }
#endif
    return volkInitialize() == VK_SUCCESS;
}
#endif
}

namespace {
// The window's surface, and another while it is lost already: the screen can change its mode as the game starts, and
// then no card can show the window, which ended the start. Asked for again for ten seconds at most.
// QILIN_LOSE_FIRST_SURFACES=N (the tests): the first N are lost.
VkSurfaceKHR kept_surface(VkInstance instance, VkSurfaceKHR (*make_surface)(VkInstance, void*), void* arg) {
    std::vector<VkPhysicalDevice> cards;
    check(detail::enumerate(cards, [&](uint32_t* n, VkPhysicalDevice* out) { return vkEnumeratePhysicalDevices(instance, n, out); }),
          "vkEnumeratePhysicalDevices");
    const char* const e = std::getenv("QILIN_LOSE_FIRST_SURFACES");
    int lose = e ? std::atoi(e) : 0;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (bool told = false;;) {
        VkSurfaceKHR surface = make_surface(instance, arg);
        const bool lost = lose > 0 ? lose-- > 0 : std::any_of(cards.begin(), cards.end(), [&](VkPhysicalDevice card) {
            VkBool32 presents = VK_FALSE;
            return surface && vkGetPhysicalDeviceSurfaceSupportKHR(card, 0, surface, &presents) == VK_ERROR_SURFACE_LOST_KHR;
        });
        if (!lost || std::chrono::steady_clock::now() > until) return surface;
        if (!std::exchange(told, true)) std::fprintf(stderr, QILIN_APP ": the window's surface was lost before a graphics card was chosen: made again\n");
        vkDestroySurfaceKHR(instance, surface, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}
}  // namespace

Gpu Gpu::create(std::span<const char* const> instance_extensions, bool want_swapchain,
                VkSurfaceKHR (*make_surface)(VkInstance, void*), void* surface_arg, VkSurfaceKHR* surface_out) {
#if defined(QILIN_IOS)
    volkInitializeCustom(moltenvk_loader());  // linked in: nothing to look for
#else
    if (!initialize_vulkan())
        die("no Vulkan loader was found: install your GPU's Vulkan 1.3 driver (on macOS, MoltenVK)");
#endif
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3)
        die("the Vulkan loader is older than 1.3: update your GPU driver");

    Gpu g;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = QILIN_APP_TITLE " (Qilin recompilation)";
    app.apiVersion = VK_API_VERSION_1_3;
    {
        // The layers there are, for a report: an overlay's fault looks like the game's.
        std::vector<VkLayerProperties> layers;
        if (detail::enumerate(layers, [](uint32_t* count, VkLayerProperties* entries) {
                return vkEnumerateInstanceLayerProperties(count, entries);
            }) == VK_SUCCESS)
            for (const VkLayerProperties& l : layers)
                g.layers.push_back(std::string(l.layerName) + (overlay_layer(l.layerName) ? " (another program's overlay or recorder)" : ""));
    }
    std::vector<const char*> ext(instance_extensions.begin(), instance_extensions.end());
    // What the instance offers: a missing extension is named, not a bare
    // VK_ERROR_EXTENSION_NOT_PRESENT.
    std::vector<VkExtensionProperties> offered;
    check(detail::enumerate(offered, [](uint32_t* count, VkExtensionProperties* entries) {
        return vkEnumerateInstanceExtensionProperties(nullptr, count, entries);
    }), "vkEnumerateInstanceExtensionProperties");
    const auto offers = [&](const char* name) { return has_extension(offered, name); };
    for (const char* name : ext)
        if (!offers(name)) die("Vulkan: the instance has no %s, which the window needs", name);
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
#if defined(__APPLE__)
    // MoltenVK is a portability implementation: through the Vulkan loader
    // it's only listed if asked for. MoltenVK on its own (the macOS
    // download's app, which carries its dylib and no loader; iOS, where
    // it's linked in) may not offer the loader's extension: asked for only
    // if offered.
    if (offers(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        ext.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
#endif
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = static_cast<uint32_t>(ext.size());
    ici.ppEnabledExtensionNames = ext.data();
    check(vkCreateInstance(&ici, nullptr, &g.instance), "vkCreateInstance");
    volkLoadInstance(g.instance);

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (make_surface) {
        surface = kept_surface(g.instance, make_surface, surface_arg);
        if (surface_out) *surface_out = surface;
    }

    // The first device with Vulkan 1.3, the required features, and one queue
    // for graphics, compute and window presentation. Prefer a discrete GPU.
    std::vector<VkPhysicalDevice> devices;
    check(detail::enumerate(devices, [&](uint32_t* count, VkPhysicalDevice* entries) {
        return vkEnumeratePhysicalDevices(g.instance, count, entries);
    }), "vkEnumeratePhysicalDevices");
    std::string rejected;
    std::vector<Candidate> candidates;
    std::vector<Card> cards;  // the candidates' names
    for (VkPhysicalDevice pd : devices) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd, &p);
        auto reject = [&](const char* why) {
            rejected += std::string("\n  ") + p.deviceName + ": " + why;
        };
        if (p.apiVersion < VK_API_VERSION_1_3) {
            reject(older_than_1_3(pd, p.apiVersion).c_str());
            continue;
        }
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
        vkGetPhysicalDeviceFeatures2(pd, &f2);
        const Requirement* missing = nullptr;
        for (const auto& r : kRequired13)
            if (!(f13.*r.f13)) missing = &r;
        if (missing) {
            reject((std::string("no ") + missing->name).c_str());
            continue;
        }
        auto candidate_extensions = want_swapchain ? device_extensions(pd) : std::vector<VkExtensionProperties>{};
        if (want_swapchain && !has_extension(candidate_extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            reject("no swapchain");
            continue;
        }
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qs.data());
        constexpr VkQueueFlags required_queue = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        int family = -1;
        for (uint32_t i = 0; i < qn && family < 0; ++i) {
            if ((qs[i].queueFlags & required_queue) != required_queue) continue;
            // A family the query fails for (a lost surface, a driver's error) can't be shown to.
            VkBool32 present = surface ? VK_FALSE : VK_TRUE;
            if (surface && vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &present) != VK_SUCCESS) present = VK_FALSE;
            if (present) family = static_cast<int>(i);
        }
        if (family < 0) {
            reject(surface ? "no queue for graphics, compute and presentation" : "no queue for graphics and compute");
            continue;
        }
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        vkGetPhysicalDeviceProperties2(pd, &p2);
        Card card;
        card.name = p.deviceName;
        std::copy(std::begin(id.deviceUUID), std::end(id.deviceUUID), card.id.begin());
        cards.push_back(std::move(card));
        // (A software renderer, which draws on the processor, only where there is nothing else.)
        const int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 3
                          : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                          : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU            ? 0
                                                                                   : 1;
        if (!want_swapchain) candidate_extensions = device_extensions(pd);
        candidates.push_back({pd, static_cast<uint32_t>(family), p, std::move(candidate_extensions), score, {}});
    }
    // By name, two alike told apart (the first keeps the bare name, which older settings files have).
    label_cards(cards);
    for (size_t i = 0; i < candidates.size(); ++i) {
        Candidate& c = candidates[i];
        c.label = cards[i].label;
        if (!g_preferred.empty() && g_preferred == c.label) c.score += 10;
        if (std::find(g.usable.begin(), g.usable.end(), c.label) == g.usable.end()) g.usable.push_back(c.label);
    }
    if (candidates.empty())
        die("no GPU here has what the renderer needs (Vulkan 1.3 with dynamic rendering and synchronization2)%s",
            rejected.empty() ? ": no Vulkan devices at all" : rejected.c_str());
    // The best one whose driver starts: with a broken driver for one card (often after an update, or a
    // laptop's sleeping one), the game ended though another could draw it. (From Road Rage's.)
    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
    std::string refusals;
    for (const Candidate& candidate : candidates) {
        Gpu opened = g;
        opened.physical = candidate.device;
        opened.family = candidate.family;
        opened.properties = candidate.properties;
        opened.name = candidate.properties.deviceName;
        opened.label = candidate.label;
        const VkResult made = opened.open(candidate.extensions, want_swapchain);
        if (made == VK_SUCCESS) {
            g = std::move(opened);
            break;
        }
        std::fprintf(stderr, QILIN_APP ": Vulkan: %s can't be used: vkCreateDevice failed with %s\n", opened.name.c_str(), result_name(made));
        refusals += "\n  " + opened.label + ": " + result_name(made);
    }
    if (!g.device) die("the graphics driver didn't start: update or reinstall it%s", refusals.c_str());
    g_device_lost = false;
    {
        const std::lock_guard hold(g_probe.lock);
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        g_probe.device = g.device, g_probe.faults = g.device_fault;
        if (vkCreateFence(g.device, &fi, nullptr, &g_probe.fence) != VK_SUCCESS) g_probe.fence = VK_NULL_HANDLE;
    }
    g_software = g.software();
    if (g.software())
        std::fprintf(stderr, QILIN_APP ": Vulkan: %s draws on the processor, which is slow: there is no graphics card here with a working "
                             "driver (install your graphics card's driver)\n", g.name.c_str());
    if (!g_preferred.empty() && g.label != g_preferred)
        std::fprintf(stderr, "the settings' graphics device \"%s\" isn't %s: using %s\n", g_preferred.c_str(),
                     refusals.find("\n  " + g_preferred + ": ") == std::string::npos ? "here" : "working", g.name.c_str());
    return g;
}

// The device itself, on the card chosen (physical, family, properties): VK_SUCCESS, or why its
// driver won't make one.
VkResult Gpu::open(const std::vector<VkExtensionProperties>& selected_extensions, bool want_swapchain) {
    Gpu& g = *this;
    g.driver = driver_text(g.physical, g.properties);
    vkGetPhysicalDeviceMemoryProperties(g.physical, &g.memory);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = g.family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    // What `discard` becomes in shaders built for Vulkan 1.3. Every 1.3 device has it, but it has to
    // be asked for.
    f13.shaderTerminateInvocation = VK_TRUE;
    for (const auto& r : kRequired13) f13.*r.f13 = VK_TRUE;
    // Off unless enabled, though mandatory in 1.3: shaders built for 1.3
    // turn a fragment shader's discard into OpDemoteToHelperInvocation, and
    // a module declaring it without the feature is invalid
    // (VUID-VkShaderModuleCreateInfo-pCode-08740). Asked for only where the
    // device reports it, so a portability driver that doesn't is still used.
    {
        VkPhysicalDeviceVulkan13Features have13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &have13};
        vkGetPhysicalDeviceFeatures2(g.physical, &q);
        f13.shaderDemoteToHelperInvocation = have13.shaderDemoteToHelperInvocation;
    }
    // Optional features: on where the device has them.
    VkPhysicalDeviceFeatures have{};
    vkGetPhysicalDeviceFeatures(g.physical, &have);
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
    f2.features.logicOp = have.logicOp;
    f2.features.wideLines = have.wideLines;
    f2.features.largePoints = have.largePoints;
    f2.features.samplerAnisotropy = have.samplerAnisotropy;
    f2.features.fragmentStoresAndAtomics = have.fragmentStoresAndAtomics;
    g.fragment_atomics = have.fragmentStoresAndAtomics;
    f2.features.sampleRateShading = have.sampleRateShading;
    g.sample_shading = have.sampleRateShading;
    f2.features.depthBounds = have.depthBounds;
    g.depth_bounds = have.depthBounds;
    f2.features.fillModeNonSolid = have.fillModeNonSolid;
    g.fill_non_solid = have.fillModeNonSolid;
    f2.features.shaderClipDistance = have.shaderClipDistance;
    g.clip_distance = have.shaderClipDistance;
    f2.features.dualSrcBlend = have.dualSrcBlend;
    g.dual_source_blend = have.dualSrcBlend && g.properties.limits.maxFragmentDualSrcAttachments >= 1;
    if (have.samplerAnisotropy) g.max_anisotropy = g.properties.limits.maxSamplerAnisotropy;
    {
        const VkPhysicalDeviceLimits& limits = g.properties.limits;
        const VkSampleCountFlags counts =
            limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts & limits.framebufferStencilSampleCounts;
        g.sample_counts = (counts & (VK_SAMPLE_COUNT_2_BIT | VK_SAMPLE_COUNT_4_BIT | VK_SAMPLE_COUNT_8_BIT)) | VK_SAMPLE_COUNT_1_BIT;
        g.max_samples = g.samples_up_to(8);
    }
    g.logic_op = have.logicOp;
    g.wide_lines = have.wideLines;
    g.large_points = have.largePoints;
    if (g.wide_lines) g.max_line_width = g.properties.limits.lineWidthRange[1];
    if (g.large_points) g.max_point_size = g.properties.limits.pointSizeRange[1];
    std::vector<const char*> dext;
    if (want_swapchain) dext.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (g.fragment_atomics && has_extension(selected_extensions, VK_EXT_POST_DEPTH_COVERAGE_EXTENSION_NAME)) {
        g.post_depth_coverage = true;
        dext.push_back(VK_EXT_POST_DEPTH_COVERAGE_EXTENSION_NAME);
    }
    // Optional: waiting for a frame to reach the screen (see Gpu::present_wait).
    // QILIN_NO_PRESENT_WAIT=1 leaves it off (a driver that misbehaves with it).
    // Optional: blend state set per draw (see Gpu::dynamic_blend).
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT feds3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT feds2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
    {
        const char* off = std::getenv("QILIN_NO_DYNAMIC_BLEND");
        if (!(off && *off && *off != '0') && has_extension(selected_extensions, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME)) {
            const bool has2 = has_extension(selected_extensions, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
            feds3.pNext = has2 ? &feds2 : nullptr;
            VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &feds3};
            vkGetPhysicalDeviceFeatures2(g.physical, &q);
            if (feds3.extendedDynamicState3ColorBlendEnable && feds3.extendedDynamicState3ColorBlendEquation &&
                feds3.extendedDynamicState3ColorWriteMask) {
                g.dynamic_blend = true;
                g.dynamic_logic = g.logic_op && has2 && feds2.extendedDynamicState2LogicOp && feds3.extendedDynamicState3LogicOpEnable;
                // Enable only what's used.
                VkPhysicalDeviceExtendedDynamicState3FeaturesEXT on3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
                on3.extendedDynamicState3ColorBlendEnable = on3.extendedDynamicState3ColorBlendEquation =
                    on3.extendedDynamicState3ColorWriteMask = VK_TRUE;
                on3.extendedDynamicState3LogicOpEnable = g.dynamic_logic;
                feds3 = on3;
                dext.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
                if (g.dynamic_logic) {
                    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT on2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
                    on2.extendedDynamicState2LogicOp = VK_TRUE;
                    feds2 = on2;
                    feds2.pNext = f13.pNext;
                    feds3.pNext = &feds2;
                    dext.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
                } else {
                    feds3.pNext = f13.pNext;
                }
                f13.pNext = &feds3;
            }
        }
    }
    // Optional: why a device was lost, for the log (say_fault).
    VkPhysicalDeviceFaultFeaturesEXT ffault{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    if (has_extension(selected_extensions, VK_EXT_DEVICE_FAULT_EXTENSION_NAME)) {
        VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &ffault};
        vkGetPhysicalDeviceFeatures2(g.physical, &q);
        if (ffault.deviceFault) {
            g.device_fault = true;
            ffault.deviceFaultVendorBinary = VK_FALSE;  // (not read)
            dext.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
            ffault.pNext = f13.pNext;
            f13.pNext = &ffault;
        }
    }
    VkPhysicalDevicePresentIdFeaturesKHR fid{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    VkPhysicalDevicePresentWaitFeaturesKHR fwait{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    {
        const char* off = std::getenv("QILIN_NO_PRESENT_WAIT");
        if (want_swapchain && !(off && *off && *off != '0') && has_extension(selected_extensions, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
            has_extension(selected_extensions, VK_KHR_PRESENT_WAIT_EXTENSION_NAME)) {
            fid.pNext = &fwait;
            VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fid};
            vkGetPhysicalDeviceFeatures2(g.physical, &q);
            if (fid.presentId && fwait.presentWait) {
                g.present_wait = true;
                dext.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
                dext.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
                fwait.pNext = f13.pNext;
                f13.pNext = &fid;  // into the device's feature chain
            }
        }
    }
#if defined(__APPLE__)
    // (Its structure type's name is only there with every beta extension on, which changes volk's tables.)
    VkPhysicalDevicePortabilitySubsetFeaturesKHR fsubset{static_cast<VkStructureType>(1000163000)};
    if (has_extension(selected_extensions, "VK_KHR_portability_subset")) {
        g.portability = true;
        dext.push_back("VK_KHR_portability_subset");
        // What Metal has of it, all asked for: a feature left out counts as missing.
        VkPhysicalDeviceFeatures2 subset{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fsubset};
        vkGetPhysicalDeviceFeatures2(g.physical, &subset);
        g.sampler_lod_bias = fsubset.samplerMipLodBias == VK_TRUE;
        fsubset.pNext = f13.pNext;
        f13.pNext = &fsubset;
    }
#endif
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(dext.size());
    dci.ppEnabledExtensionNames = dext.data();
    if (const VkResult made = vkCreateDevice(g.physical, &dci, nullptr, &g.device); made != VK_SUCCESS) {
        g.device = VK_NULL_HANDLE;
        return made;
    }
    volkLoadDevice(g.device);
    vkGetDeviceQueue(g.device, g.family, 0, &g.queue);
    return VK_SUCCESS;
}

// ---- device memory for textures, in blocks
// Every image had a vkAllocateMemory of its own: about a millisecond of the driver's time each for a
// new scene's hundreds of textures, and drivers allow as few as 4,096 allocations at once. Images the
// caller lets share (`shared`) up to kPooledMost take ranges of blocks of kBlockSize (first fit,
// freed ranges joined); larger ones, those the driver wants alone, and render targets keep memory of
// their own. QILIN_NO_IMAGE_POOL=1: every image its own again. (From Wii Sports'.)
namespace {
constexpr VkDeviceSize kBlockSize = VkDeviceSize(32) << 20, kPooledMost = VkDeviceSize(4) << 20;
struct ImageBlock {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t type = 0;
    VkDeviceSize used = 0;
    std::map<VkDeviceSize, VkDeviceSize> free;  // offset -> length, none adjacent
};
struct ImagePool {
    std::mutex lock;
    std::vector<std::unique_ptr<ImageBlock>> blocks;
};
// (Never destroyed: a renderer thread may give an image back as the process exits.)
std::mutex& g_pools_lock = *new std::mutex;
std::map<VkDevice, std::unique_ptr<ImagePool>>& g_pools = *new std::map<VkDevice, std::unique_ptr<ImagePool>>;

bool pool_wanted() {
    static const bool on = [] {
        const char* v = std::getenv("QILIN_NO_IMAGE_POOL");
        return !(v && *v && std::strcmp(v, "0") != 0);
    }();
    return on;
}

ImagePool& pool_for(VkDevice device) {
    const std::lock_guard l(g_pools_lock);
    auto& p = g_pools[device];
    if (!p) p = std::make_unique<ImagePool>();
    return *p;
}

// `size` bytes at a multiple of `align` (a power of two, as Vulkan's are) from the block's free ranges.
bool take(ImageBlock& b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize& at) {
    for (auto it = b.free.begin(); it != b.free.end(); ++it) {
        const VkDeviceSize from = it->first, end = it->first + it->second;
        const VkDeviceSize start = (from + align - 1) & ~(align - 1);
        if (start < from || start > end || end - start < size) continue;
        b.free.erase(it);
        if (start > from) b.free.emplace(from, start - from);
        if (start + size < end) b.free.emplace(start + size, end - start - size);
        b.used += size;
        at = start;
        return true;
    }
    return false;
}

void give_back(ImageBlock& b, VkDeviceSize at, VkDeviceSize size) {
    VkDeviceSize start = at, end = at + size;
    auto next = b.free.lower_bound(at);
    if (next != b.free.begin()) {
        const auto prev = std::prev(next);
        if (prev->first + prev->second == start) {
            start = prev->first;
            b.free.erase(prev);
        }
    }
    if (next != b.free.end() && next->first == end) {
        end = next->first + next->second;
        b.free.erase(next);
    }
    b.free.emplace(start, end - start);
    b.used -= size;
}

// A range for the image in a block of its memory type; false: it is to have memory of its own.
bool take_shared(const Gpu& gpu, Image& im, const VkMemoryRequirements& req, uint32_t type) {
    ImagePool& pool = pool_for(gpu.device);
    const std::lock_guard l(pool.lock);
    ImageBlock* in = nullptr;
    VkDeviceSize at = 0;
    for (const auto& b : pool.blocks)
        if (b->type == type && take(*b, req.size, req.alignment, at)) {
            in = b.get();
            break;
        }
    if (!in) {
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = kBlockSize;
        mai.memoryTypeIndex = type;
        auto b = std::make_unique<ImageBlock>();
        b->type = type;
        // (A device short of memory for a whole block: the image gets its own.)
        if (vkAllocateMemory(gpu.device, &mai, nullptr, &b->memory) != VK_SUCCESS) return false;
        b->free.emplace(0, kBlockSize);
        if (take(*b, req.size, req.alignment, at)) in = b.get();
        pool.blocks.push_back(std::move(b));
        if (!in) return false;
    }
    im.memory = in->memory;
    im.pool_block = in;
    im.pool_offset = at;
    im.pool_size = req.size;
    return true;
}
}  // namespace

bool Gpu::offered() {
    static int refused = [] {
        const char* n = std::getenv("QILIN_TEST_NO_CARD");
        return n ? std::atoi(n) : 0;
    }();
    if (refused > 0) return --refused, false;
#if defined(QILIN_IOS)
    return true;  // (linked in)
#else
    if (!initialize_vulkan()) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
#if defined(__APPLE__)
    const char* const portability = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
    std::vector<VkExtensionProperties> known;
    (void)detail::enumerate(known, [](uint32_t* count, VkExtensionProperties* entries) {
        return vkEnumerateInstanceExtensionProperties(nullptr, count, entries);
    });
    if (has_extension(known, portability)) {
        ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        ici.enabledExtensionCount = 1;
        ici.ppEnabledExtensionNames = &portability;
    }
#endif
    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) return false;
    // (Asked of this instance: volk's functions are the one's that draws.)
    const auto list = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(vkGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices"));
    const auto about = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties"));
    const auto end = reinterpret_cast<PFN_vkDestroyInstance>(vkGetInstanceProcAddr(instance, "vkDestroyInstance"));
    bool found = false;
    std::vector<VkPhysicalDevice> devices;
    if (list && about && detail::enumerate(devices, [&](uint32_t* count, VkPhysicalDevice* entries) { return list(instance, count, entries); }) == VK_SUCCESS)
        for (VkPhysicalDevice pd : devices) {
            VkPhysicalDeviceProperties p;
            about(pd, &p);
            // (The processor only where it drew before: it is there while the card's driver isn't.)
            found |= p.apiVersion >= VK_API_VERSION_1_3 && (p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU || g_software.load());
        }
    if (end) end(instance, nullptr);
    return found;
#endif
}

// An instance done with. It stays until the next one is: NVIDIA's driver is unloaded with the last instance,
// also while a thread of its own is still busy with a device just ended, and the game crashed there.
static void let_go_of_instance(VkInstance instance) {
    static std::mutex lock;
    static VkInstance kept = VK_NULL_HANDLE;
    const std::lock_guard l(lock);
    if (const VkInstance before = std::exchange(kept, instance)) vkDestroyInstance(before, nullptr);
}

void Gpu::destroy() {
    if (device) {
        const std::lock_guard hold(g_probe.lock);
        if (g_probe.device == device) {
            if (g_probe.fence) vkDestroyFence(device, g_probe.fence, nullptr);
            g_probe.device = VK_NULL_HANDLE, g_probe.fence = VK_NULL_HANDLE, g_probe.faults = false;
        }
    }
    if (device) {
        std::unique_ptr<ImagePool> pool;
        {
            const std::lock_guard l(g_pools_lock);
            if (const auto it = g_pools.find(device); it != g_pools.end()) {
                pool = std::move(it->second);
                g_pools.erase(it);
            }
        }
        if (pool)
            for (const auto& b : pool->blocks) vkFreeMemory(device, b->memory, nullptr);
    }
    if (device) vkDestroyDevice(device, nullptr);
    if (instance) let_go_of_instance(instance);
    device = VK_NULL_HANDLE;
    instance = VK_NULL_HANDLE;
}

uint32_t Gpu::memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & want) == want) return i;
    die("Vulkan: no memory type with properties %#x among the allowed types (mask %#x)", static_cast<unsigned>(want), bits);
}

namespace {

// A buffer of `size` with its memory of the type `pick` chooses, bound and (if host visible) mapped whole: VK_SUCCESS,
// or the first call that failed (`what`), with what was made before it given back.
VkResult make_buffer(Buffer& b, const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage,
                     uint32_t (*pick)(const Gpu&, uint32_t allowed, const void* arg), const void* arg, const char*& what) {
    b = {};
    b.size = size;
    const auto failed = [&](VkResult r, const char* call) {
        b.destroy(gpu);
        what = call;
        return r;
    };
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = usage;
    if (const VkResult r = vkCreateBuffer(gpu.device, &bci, nullptr, &b.buffer); r != VK_SUCCESS) {
        b.buffer = VK_NULL_HANDLE;
        return failed(r, "vkCreateBuffer");
    }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(gpu.device, b.buffer, &req);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = pick(gpu, req.memoryTypeBits, arg);
    const VkMemoryPropertyFlags flags = gpu.memory.memoryTypes[mai.memoryTypeIndex].propertyFlags;
    b.allocated = req.size;
    b.coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    b.cached = (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
    if (const VkResult r = vkAllocateMemory(gpu.device, &mai, nullptr, &b.memory); r != VK_SUCCESS) {
        b.memory = VK_NULL_HANDLE;
        return failed(r, "vkAllocateMemory");
    }
    if (const VkResult r = vkBindBufferMemory(gpu.device, b.buffer, b.memory, 0); r != VK_SUCCESS) return failed(r, "vkBindBufferMemory");
    if (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
        if (const VkResult r = vkMapMemory(gpu.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped); r != VK_SUCCESS)
            return failed(r, "vkMapMemory");
    return VK_SUCCESS;
}
Buffer make_buffer(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage,
                   uint32_t (*pick)(const Gpu&, uint32_t allowed, const void* arg), const void* arg) {
    Buffer b;
    const char* what = "";
    const VkResult made = make_buffer(b, gpu, size, usage, pick, arg, what);
    check(made, what);
    return b;
}

// The first allowed type with all of `required` and `preferred`, else the first with `required`.
uint32_t preferring(const Gpu& gpu, uint32_t allowed, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) {
    uint32_t preferred_types = 0;
    for (uint32_t i = 0; preferred && i < gpu.memory.memoryTypeCount; ++i)
        if ((gpu.memory.memoryTypes[i].propertyFlags & (required | preferred)) == (required | preferred)) preferred_types |= 1u << i;
    const uint32_t candidates = allowed & preferred_types;
    return gpu.memory_type(candidates ? candidates : allowed, required);
}

}  // namespace

Buffer Buffer::host_visible(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags preferred) {
    return make_buffer(gpu, size, usage, [](const Gpu& g, uint32_t allowed, const void* arg) {
        return preferring(g, allowed, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          *static_cast<const VkMemoryPropertyFlags*>(arg));
    }, &preferred);
}

Buffer Buffer::device_local(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags preferred) {
    return make_buffer(gpu, size, usage, [](const Gpu& g, uint32_t allowed, const void* arg) {
        return preferring(g, allowed, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, *static_cast<const VkMemoryPropertyFlags*>(arg));
    }, &preferred);
}

namespace {
uint32_t readback_type(const Gpu& g, uint32_t allowed, const void*) {
    // Cached and coherent, else cached (invalidated by hand), else what any device has: coherent.
    constexpr VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                    coherent = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (const VkMemoryPropertyFlags want : {visible | cached | coherent, visible | cached})
        for (uint32_t i = 0; i < g.memory.memoryTypeCount; ++i)
            if ((allowed & (1u << i)) && (g.memory.memoryTypes[i].propertyFlags & want) == want) return i;
    return g.memory_type(allowed, visible | coherent);
}
}  // namespace

Buffer Buffer::readback(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage) {
    return make_buffer(gpu, size, usage, readback_type, nullptr);
}

void Buffer::invalidate(const Gpu& gpu, VkDeviceSize offset, VkDeviceSize bytes) const {
    if (coherent || !mapped || !bytes || offset >= allocated) return;
    // Whole atoms (nonCoherentAtomSize), or to the end of the memory.
    const VkDeviceSize atom = std::max<VkDeviceSize>(gpu.properties.limits.nonCoherentAtomSize, 1);
    VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    r.memory = memory;
    r.offset = offset / atom * atom;
    const VkDeviceSize last = offset + std::min(bytes, allocated - offset) - 1;
    const VkDeviceSize last_atom = last / atom * atom;
    r.size = allocated - last_atom <= atom ? VK_WHOLE_SIZE : last_atom + atom - r.offset;
    check(vkInvalidateMappedMemoryRanges(gpu.device, 1, &r), "vkInvalidateMappedMemoryRanges");
}

void Buffer::destroy(const Gpu& gpu) {
    if (buffer) vkDestroyBuffer(gpu.device, buffer, nullptr);
    if (memory) vkFreeMemory(gpu.device, memory, nullptr);
    *this = {};
}

bool is_depth(VkFormat f) {
    return f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_X8_D24_UNORM_PACK32 || f == VK_FORMAT_D16_UNORM ||
           f == VK_FORMAT_D16_UNORM_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

namespace {
std::atomic<int> g_refuse_after{-1}, g_refuse_count{0};  // (tests: refuse_for_test)
bool refused_for_test() {
    if (g_refuse_after.load(std::memory_order_relaxed) < 0) return false;
    if (g_refuse_after.load() > 0) {
        g_refuse_after.fetch_sub(1);
        return false;
    }
    if (g_refuse_count.fetch_sub(1) > 1) return true;
    g_refuse_after.store(-1);
    return true;
}

// The image, its memory and its view: VK_SUCCESS, or the first call that failed (`what`) with
// everything made before it given back.
VkResult make_image(Image& im, const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, uint32_t levels,
                    uint32_t samples, bool shared, const char*& what) {
    if (samples != 1 && (levels != 1 || !gpu.takes_samples(samples)))
        die("a multisampled image of %u samples and %u levels (the device takes counts %#x)", samples, levels, gpu.sample_counts);
    im = {};
    im.format = format;
    im.width = width;
    im.height = height;
    im.levels = levels;
    im.samples = samples;
    const auto fail = [&](VkResult r, const char* call) {
        what = call;
        im.destroy(gpu);
        return r;
    };
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {width, height, 1};
    ici.mipLevels = levels;
    ici.arrayLayers = 1;
    ici.samples = static_cast<VkSampleCountFlagBits>(samples);
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (const VkResult r = vkCreateImage(gpu.device, &ici, nullptr, &im.image); r != VK_SUCCESS) {
        im.image = VK_NULL_HANDLE;
        return fail(r, "vkCreateImage");
    }
    VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 req2{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dedicated};
    VkImageMemoryRequirementsInfo2 rqi{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};
    rqi.image = im.image;
    vkGetImageMemoryRequirements2(gpu.device, &rqi, &req2);
    const VkMemoryRequirements& req = req2.memoryRequirements;
    const uint32_t type = gpu.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    const bool alone = dedicated.requiresDedicatedAllocation || dedicated.prefersDedicatedAllocation;
    if (!(shared && !alone && samples == 1 && pool_wanted() && req.size <= kPooledMost && std::has_single_bit(req.alignment) &&
          take_shared(gpu, im, req, type))) {
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        if (const VkResult r = vkAllocateMemory(gpu.device, &mai, nullptr, &im.memory); r != VK_SUCCESS) {
            im.memory = VK_NULL_HANDLE;
            return fail(r, "vkAllocateMemory");
        }
    }
    if (const VkResult r = vkBindImageMemory(gpu.device, im.image, im.memory, im.pool_offset); r != VK_SUCCESS)
        return fail(r, "vkBindImageMemory");
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = im.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    const bool stencil = format == VK_FORMAT_D16_UNORM_S8_UINT || format == VK_FORMAT_D24_UNORM_S8_UINT ||
                         format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    vci.subresourceRange = {is_depth(format) ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0))
                                             : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                            0, levels, 0, 1};
    if (const VkResult r = vkCreateImageView(gpu.device, &vci, nullptr, &im.view); r != VK_SUCCESS) {
        im.view = VK_NULL_HANDLE;
        return fail(r, "vkCreateImageView");
    }
    return VK_SUCCESS;
}
}  // namespace

Image Image::create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, uint32_t levels,
                    uint32_t samples, bool shared) {
    Image im;
    const char* what = "";
    const VkResult r = make_image(im, gpu, width, height, format, usage, levels, samples, shared, what);
    check(r, what);
    return im;
}

bool Image::try_create(Image& out, const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                       uint32_t levels, uint32_t samples, bool shared) {
    const char* what = "";
    out = {};
    const VkResult r = refused_for_test() ? VK_ERROR_OUT_OF_DEVICE_MEMORY
                                          : make_image(out, gpu, width, height, format, usage, levels, samples, shared, what);
    // (Not a smaller picture for want of memory where it is the device that is gone.)
    if ((r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_TOO_MANY_OBJECTS) && !gone()) return false;
    check(r, what);
    return true;
}

Buffer Buffer::try_readback(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage) {
    Buffer b;
    const char* what = "";
    const VkResult r = refused_for_test() ? VK_ERROR_OUT_OF_DEVICE_MEMORY : make_buffer(b, gpu, size, usage, readback_type, nullptr, what);
    if ((r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_TOO_MANY_OBJECTS ||
         r == VK_ERROR_MEMORY_MAP_FAILED) && !gone()) return {};
    check(r, what);
    return b;
}

void Image::refuse_for_test(int after, int count) {
    g_refuse_count.store(count);
    g_refuse_after.store(count > 0 ? after : -1);
}

void Image::destroy(const Gpu& gpu) {
    if (view) vkDestroyImageView(gpu.device, view, nullptr);
    if (image) vkDestroyImage(gpu.device, image, nullptr);
    if (pool_block) {
        // Its range given back; a block left empty is freed while another empty one is kept.
        ImagePool& pool = pool_for(gpu.device);
        const std::lock_guard l(pool.lock);
        auto* const block = static_cast<ImageBlock*>(pool_block);
        give_back(*block, pool_offset, pool_size);
        const bool another_empty = block->used == 0 && std::any_of(pool.blocks.begin(), pool.blocks.end(), [block](const auto& b) {
            return b.get() != block && b->used == 0 && b->type == block->type;
        });
        if (another_empty) {
            vkFreeMemory(gpu.device, block->memory, nullptr);
            std::erase_if(pool.blocks, [block](const auto& b) { return b.get() == block; });
        }
    } else if (memory) {
        vkFreeMemory(gpu.device, memory, nullptr);
    }
    *this = {};
}

void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

}  // namespace qilin::host
