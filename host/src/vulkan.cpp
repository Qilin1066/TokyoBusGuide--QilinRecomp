// Vulkan 1.3 device setup (vulkan.hpp).
#include "qilin/host/vulkan.hpp"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#endif

namespace qilin::host {

namespace {
std::atomic<void (*)(const char*)> g_fatal{nullptr};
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

void check(VkResult r, const char* what) {
    if (r == VK_SUCCESS) return;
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
}  // namespace
void Gpu::prefer(const std::string& name) { g_preferred = name; }

Gpu Gpu::create(std::span<const char* const> instance_extensions, bool want_swapchain,
                VkSurfaceKHR (*make_surface)(VkInstance, void*), void* surface_arg, VkSurfaceKHR* surface_out) {
#if defined(QILIN_IOS)
    volkInitializeCustom(moltenvk_loader());  // linked in: nothing to look for
#else
    if (volkInitialize() != VK_SUCCESS)
        die("no Vulkan loader was found: install your GPU's Vulkan 1.3 driver (on macOS, MoltenVK)");
#endif
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3)
        die("the Vulkan loader is older than 1.3: update your GPU driver");

    Gpu g;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = QILIN_APP_TITLE " (Qilin recompilation)";
    app.apiVersion = VK_API_VERSION_1_3;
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
        surface = make_surface(g.instance, surface_arg);
        if (surface_out) *surface_out = surface;
    }

    // The first device with Vulkan 1.3, the required features, and one queue
    // for graphics, compute and window presentation. Prefer a discrete GPU.
    std::vector<VkPhysicalDevice> devices;
    check(detail::enumerate(devices, [&](uint32_t* count, VkPhysicalDevice* entries) {
        return vkEnumeratePhysicalDevices(g.instance, count, entries);
    }), "vkEnumeratePhysicalDevices");
    std::vector<VkExtensionProperties> selected_extensions;
    std::string rejected;
    int best_score = -1;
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
        g.usable.push_back(p.deviceName);
        const int score = !g_preferred.empty() && g_preferred == p.deviceName           ? 10
                          : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU   ? 3
                          : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                                                                                   : 1;
        if (score > best_score) {
            best_score = score;
            g.physical = pd;
            g.family = static_cast<uint32_t>(family);
            g.properties = p;
            selected_extensions.swap(candidate_extensions);
        }
    }
    if (!g.physical)
        die("no GPU here has what the renderer needs (Vulkan 1.3 with dynamic rendering and synchronization2)%s",
            rejected.empty() ? ": no Vulkan devices at all" : rejected.c_str());
    g.name = g.properties.deviceName;
    if (!want_swapchain) selected_extensions = device_extensions(g.physical);
    if (!g_preferred.empty() && g.name != g_preferred)
        std::fprintf(stderr, "the settings' graphics device \"%s\" isn't here: using %s\n", g_preferred.c_str(), g.name.c_str());
    vkGetPhysicalDeviceMemoryProperties(g.physical, &g.memory);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = g.family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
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
    if (has_extension(selected_extensions, "VK_KHR_portability_subset")) dext.push_back("VK_KHR_portability_subset");
#endif
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(dext.size());
    dci.ppEnabledExtensionNames = dext.data();
    check(vkCreateDevice(g.physical, &dci, nullptr, &g.device), "vkCreateDevice");
    volkLoadDevice(g.device);
    vkGetDeviceQueue(g.device, g.family, 0, &g.queue);
    return g;
}

void Gpu::destroy() {
    if (device) vkDestroyDevice(device, nullptr);
    if (instance) vkDestroyInstance(instance, nullptr);
    device = VK_NULL_HANDLE;
    instance = VK_NULL_HANDLE;
}

uint32_t Gpu::memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & want) == want) return i;
    die("Vulkan: no memory type with properties %#x among the allowed types (mask %#x)", static_cast<unsigned>(want), bits);
}

namespace {

// A buffer of `size` with its memory of the type `pick` chooses, bound and (if host visible) mapped whole.
Buffer make_buffer(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage,
                   uint32_t (*pick)(const Gpu&, uint32_t allowed, const void* arg), const void* arg) {
    Buffer b;
    b.size = size;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = usage;
    check(vkCreateBuffer(gpu.device, &bci, nullptr, &b.buffer), "vkCreateBuffer");
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(gpu.device, b.buffer, &req);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = pick(gpu, req.memoryTypeBits, arg);
    const VkMemoryPropertyFlags flags = gpu.memory.memoryTypes[mai.memoryTypeIndex].propertyFlags;
    b.allocated = req.size;
    b.coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    b.cached = (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
    check(vkAllocateMemory(gpu.device, &mai, nullptr, &b.memory), "vkAllocateMemory");
    check(vkBindBufferMemory(gpu.device, b.buffer, b.memory, 0), "vkBindBufferMemory");
    if (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
        check(vkMapMemory(gpu.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "vkMapMemory");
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

Buffer Buffer::readback(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage) {
    return make_buffer(gpu, size, usage, [](const Gpu& g, uint32_t allowed, const void*) {
        // Cached and coherent, else cached (invalidated by hand), else what any device has: coherent.
        constexpr VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                        cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                        coherent = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (const VkMemoryPropertyFlags want : {visible | cached | coherent, visible | cached})
            for (uint32_t i = 0; i < g.memory.memoryTypeCount; ++i)
                if ((allowed & (1u << i)) && (g.memory.memoryTypes[i].propertyFlags & want) == want) return i;
        return g.memory_type(allowed, visible | coherent);
    }, nullptr);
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

Image Image::create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, uint32_t levels,
                     uint32_t samples) {
    if (samples != 1 && (levels != 1 || !gpu.takes_samples(samples)))
        die("a multisampled image of %u samples and %u levels (the device takes counts %#x)", samples, levels, gpu.sample_counts);
    Image im;
    im.format = format;
    im.width = width;
    im.height = height;
    im.levels = levels;
    im.samples = samples;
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
    check(vkCreateImage(gpu.device, &ici, nullptr, &im.image), "vkCreateImage");
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(gpu.device, im.image, &req);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = gpu.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkAllocateMemory(gpu.device, &mai, nullptr, &im.memory), "vkAllocateMemory");
    check(vkBindImageMemory(gpu.device, im.image, im.memory, 0), "vkBindImageMemory");
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = im.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    const bool stencil = format == VK_FORMAT_D16_UNORM_S8_UINT || format == VK_FORMAT_D24_UNORM_S8_UINT ||
                         format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    vci.subresourceRange = {is_depth(format) ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0))
                                             : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                            0, levels, 0, 1};
    check(vkCreateImageView(gpu.device, &vci, nullptr, &im.view), "vkCreateImageView");
    return im;
}

void Image::destroy(const Gpu& gpu) {
    if (view) vkDestroyImageView(gpu.device, view, nullptr);
    if (image) vkDestroyImage(gpu.device, image, nullptr);
    if (memory) vkFreeMemory(gpu.device, memory, nullptr);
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
