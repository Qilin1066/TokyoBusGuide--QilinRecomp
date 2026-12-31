// Android only. The same loader is used by the compatibility probe and the game.
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>
#include <adrenotools/driver.h>
#include <dlfcn.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "vulkan_enumeration.hpp"

namespace {
using qilin::android::enumerate_vulkan;

template<class P>
P function(PFN_vkGetInstanceProcAddr get, VkInstance instance, const char* name) {
    return reinterpret_cast<P>(get(instance, name));
}

#if defined(QILIN_TURNIP_PROBE)
// Submit before accepting the pack. Some drivers enumerate a GPU and still fail to create
// a working logical device, command buffer or queue.
bool submit_probe(PFN_vkGetDeviceProcAddr get, VkDevice device, uint32_t family) {
    const auto create_pool = reinterpret_cast<PFN_vkCreateCommandPool>(get(device, "vkCreateCommandPool"));
    const auto destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(get(device, "vkDestroyCommandPool"));
    const auto allocate = reinterpret_cast<PFN_vkAllocateCommandBuffers>(get(device, "vkAllocateCommandBuffers"));
    const auto begin = reinterpret_cast<PFN_vkBeginCommandBuffer>(get(device, "vkBeginCommandBuffer"));
    const auto end = reinterpret_cast<PFN_vkEndCommandBuffer>(get(device, "vkEndCommandBuffer"));
    const auto begin_rendering = reinterpret_cast<PFN_vkCmdBeginRendering>(get(device, "vkCmdBeginRendering"));
    const auto end_rendering = reinterpret_cast<PFN_vkCmdEndRendering>(get(device, "vkCmdEndRendering"));
    const auto queue = reinterpret_cast<PFN_vkGetDeviceQueue>(get(device, "vkGetDeviceQueue"));
    const auto submit = reinterpret_cast<PFN_vkQueueSubmit2>(get(device, "vkQueueSubmit2"));
    const auto create_fence = reinterpret_cast<PFN_vkCreateFence>(get(device, "vkCreateFence"));
    const auto destroy_fence = reinterpret_cast<PFN_vkDestroyFence>(get(device, "vkDestroyFence"));
    const auto wait = reinterpret_cast<PFN_vkWaitForFences>(get(device, "vkWaitForFences"));
    if (!create_pool || !destroy_pool || !allocate || !begin || !end || !begin_rendering || !end_rendering ||
        !queue || !submit || !create_fence || !destroy_fence || !wait) return false;

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.queueFamilyIndex = family;
    VkCommandPool pool = VK_NULL_HANDLE;
    if (create_pool(device, &pool_info, nullptr, &pool) != VK_SUCCESS) return false;
    const bool submitted = [&] {
        VkCommandBufferAllocateInfo buffer_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        buffer_info.commandPool = pool;
        buffer_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        buffer_info.commandBufferCount = 1;
        VkCommandBuffer buffer = VK_NULL_HANDLE;
        if (allocate(device, &buffer_info, &buffer) != VK_SUCCESS) return false;
        VkCommandBufferBeginInfo start{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        start.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (begin(buffer, &start) != VK_SUCCESS) return false;
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea.extent = {1, 1};
        rendering.layerCount = 1;
        begin_rendering(buffer, &rendering);
        end_rendering(buffer);
        if (end(buffer) != VK_SUCCESS) return false;

        VkQueue graphics = VK_NULL_HANDLE;
        queue(device, family, 0, &graphics);
        if (!graphics) return false;
        VkFence fence = VK_NULL_HANDLE;
        const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (create_fence(device, &fence_info, nullptr, &fence) != VK_SUCCESS) return false;
        VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        command.commandBuffer = buffer;
        VkSubmitInfo2 request{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        request.commandBufferInfoCount = 1;
        request.pCommandBufferInfos = &command;
        const bool queued = submit(graphics, 1, &request, fence) == VK_SUCCESS;
        // This process is disposable. Never free resources still in use after a stalled queue.
        if (queued) {
            const VkResult result = wait(device, 1, &fence, VK_TRUE, 3'000'000'000ull);
            if (result != VK_SUCCESS) {
                std::fprintf(stderr, "Turnip probe: waiting for the graphics queue returned %d.\n", result);
                std::_Exit(1);
            }
        }
        destroy_fence(device, fence, nullptr);
        return queued;
    }();
    destroy_pool(device, pool, nullptr);
    return submitted;
}

bool working_device(PFN_vkGetInstanceProcAddr get, VkInstance instance, VkPhysicalDevice physical) {
    const auto queues = function<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(get, instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    const auto create = function<PFN_vkCreateDevice>(get, instance, "vkCreateDevice");
    const auto destroy = function<PFN_vkDestroyDevice>(get, instance, "vkDestroyDevice");
    const auto device_proc = function<PFN_vkGetDeviceProcAddr>(get, instance, "vkGetDeviceProcAddr");
    if (!queues || !create || !destroy || !device_proc) return false;
    std::vector<VkQueueFamilyProperties> families;
    const auto listed = enumerate_vulkan(families, [&](uint32_t* count, VkQueueFamilyProperties* entries) {
        queues(physical, count, entries);
        return VK_SUCCESS;
    });
    if (listed != VK_SUCCESS) {
        std::fprintf(stderr, "Turnip probe: could not enumerate queue families (Vulkan result %d).\n", listed);
        return false;
    }
    const auto count = static_cast<uint32_t>(families.size());
    constexpr VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    uint32_t graphics = 0;
    while (graphics < count && (!families[graphics].queueCount || (families[graphics].queueFlags & required) != required))
        ++graphics;
    if (graphics == count) {
        std::fputs("Turnip probe: no queue supports both graphics and compute.\n", stderr);
        return false;
    }
    constexpr float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = graphics;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    features.dynamicRendering = VK_TRUE;
    features.synchronization2 = VK_TRUE;
    features.shaderTerminateInvocation = VK_TRUE;
    const char* const swapchain = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo options{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features};
    options.queueCreateInfoCount = 1;
    options.pQueueCreateInfos = &queue;
    options.enabledExtensionCount = 1;
    options.ppEnabledExtensionNames = &swapchain;
    VkDevice device = VK_NULL_HANDLE;
    const VkResult result = create(physical, &options, nullptr, &device);
    if (result != VK_SUCCESS) {
        std::fprintf(stderr, "Turnip probe: vkCreateDevice returned %d.\n", result);
        return false;
    }
    const bool passed = submit_probe(device_proc, device, graphics);
    if (!passed) std::fputs("Turnip probe: could not record or submit the test command.\n", stderr);
    destroy(device, nullptr);
    return passed;
}
#endif

bool suitable_device(PFN_vkGetInstanceProcAddr get, VkInstance instance, VkPhysicalDevice device) {
    const auto about = function<PFN_vkGetPhysicalDeviceProperties2>(get, instance, "vkGetPhysicalDeviceProperties2");
    const auto supports = function<PFN_vkGetPhysicalDeviceFeatures2>(get, instance, "vkGetPhysicalDeviceFeatures2");
    if (!about || !supports) return false;
    VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver};
    about(device, &properties);
#if defined(QILIN_TURNIP_PROBE)
    std::fprintf(stderr, "Turnip probe: %s, %s (driver %u), Vulkan %u.%u.%u.\n",
        properties.properties.deviceName, driver.driverName, static_cast<unsigned>(driver.driverID),
        VK_API_VERSION_MAJOR(properties.properties.apiVersion), VK_API_VERSION_MINOR(properties.properties.apiVersion),
        VK_API_VERSION_PATCH(properties.properties.apiVersion));
#endif
    if (driver.driverID != VK_DRIVER_ID_MESA_TURNIP || properties.properties.apiVersion < VK_API_VERSION_1_3) {
#if defined(QILIN_TURNIP_PROBE)
        std::fputs(driver.driverID != VK_DRIVER_ID_MESA_TURNIP ? "Turnip probe: the loader did not select Mesa Turnip.\n"
            : "Turnip probe: the physical device does not advertise Vulkan 1.3.\n", stderr);
#endif
        return false;
    }
    VkPhysicalDeviceVulkan13Features features13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &features13};
    supports(device, &features);
    if (!features13.dynamicRendering || !features13.synchronization2 || !features13.shaderTerminateInvocation) {
#if defined(QILIN_TURNIP_PROBE)
        std::fprintf(stderr, "Turnip probe: required features: dynamicRendering=%u, synchronization2=%u, shaderTerminateInvocation=%u.\n",
            features13.dynamicRendering, features13.synchronization2, features13.shaderTerminateInvocation);
#endif
        return false;
    }
    const auto extensions = function<PFN_vkEnumerateDeviceExtensionProperties>(get, instance, "vkEnumerateDeviceExtensionProperties");
    std::vector<VkExtensionProperties> entries;
    const auto result = extensions ? enumerate_vulkan(entries, [&](uint32_t* count, VkExtensionProperties* properties) {
        return extensions(device, nullptr, count, properties);
    }) : VK_ERROR_INITIALIZATION_FAILED;
    if (result != VK_SUCCESS) {
        std::fprintf(stderr, "Turnip: could not enumerate device extensions (Vulkan result %d).\n", result);
        return false;
    }
    for (const auto& entry : entries) {
        if (std::strcmp(entry.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) != 0) continue;
#if defined(QILIN_TURNIP_PROBE)
        return working_device(get, instance, device);
#else
        return true;
#endif
    }
#if defined(QILIN_TURNIP_PROBE)
    std::fputs("Turnip probe: VK_KHR_swapchain is missing.\n", stderr);
#endif
    return false;
}

bool suitable_driver(PFN_vkGetInstanceProcAddr get) {
    auto version = function<PFN_vkEnumerateInstanceVersion>(get, VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    uint32_t api = 0;
    if (!version || version(&api) != VK_SUCCESS || api < VK_API_VERSION_1_3) {
#if defined(QILIN_TURNIP_PROBE)
        std::fprintf(stderr, "Turnip probe: Vulkan loader reported %u.%u.%u.\n",
            VK_API_VERSION_MAJOR(api), VK_API_VERSION_MINOR(api), VK_API_VERSION_PATCH(api));
#endif
        return false;
    }
    auto create = function<PFN_vkCreateInstance>(get, VK_NULL_HANDLE, "vkCreateInstance");
    if (!create) return false;
    const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo options{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    options.pApplicationInfo = &app;
    options.enabledExtensionCount = 2;
    options.ppEnabledExtensionNames = extensions;
    VkInstance instance = VK_NULL_HANDLE;
    const VkResult result = create(&options, nullptr, &instance);
    if (result != VK_SUCCESS) {
#if defined(QILIN_TURNIP_PROBE)
        std::fprintf(stderr, "Turnip probe: vkCreateInstance returned %d.\n", result);
#endif
        return false;
    }

    bool found = false;
    const auto list = function<PFN_vkEnumeratePhysicalDevices>(get, instance, "vkEnumeratePhysicalDevices");
    std::vector<VkPhysicalDevice> devices;
    const auto listed = list ? enumerate_vulkan(devices, [&](uint32_t* count, VkPhysicalDevice* entries) {
        return list(instance, count, entries);
    }) : VK_ERROR_INITIALIZATION_FAILED;
    if (listed == VK_SUCCESS) {
        for (const auto device : devices) {
            if (suitable_device(get, instance, device)) {
                found = true;
                break;
            }
        }
    } else {
        std::fprintf(stderr, "Turnip: could not enumerate graphics devices (Vulkan result %d).\n", listed);
    }
    const auto destroy = function<PFN_vkDestroyInstance>(get, instance, "vkDestroyInstance");
    if (destroy) destroy(instance, nullptr);
    return found && destroy;
}

PFN_vkGetInstanceProcAddr open_turnip(const char* hooks, const char* directory, const char* name) {
    if (!hooks || !directory || !name) return nullptr;
    void* loader = adrenotools_open_libvulkan(RTLD_NOW | RTLD_LOCAL, ADRENOTOOLS_DRIVER_CUSTOM,
                                            nullptr, hooks, directory, name, nullptr, nullptr);
    if (!loader) {
        std::fprintf(stderr, "Turnip: Android could not open the custom Vulkan loader for %s.\n", name);
        return nullptr;
    }
    auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
    if (!get) std::fputs("Turnip: the custom Vulkan loader did not export vkGetInstanceProcAddr.\n", stderr);
    // The loader can fall back to the system driver. Only report success for Mesa Turnip.
    // Keep a successful loader for the life of the process, just like the Vulkan loader itself.
    if (get && suitable_driver(get)) return get;
    dlclose(loader);
    return nullptr;
}
}

#if defined(QILIN_TURNIP_PROBE)
int main(int argc, char** argv) {
    if (argc == 4 && open_turnip(argv[1], argv[2], argv[3])) return 0;
    std::fputs("Turnip did not expose a compatible Vulkan 1.3 device.\n", stderr);
    return 1;
}
#else
// SDL loads this library for its WSI calls. Volk uses the same entry point.
extern "C" __attribute__((visibility("default"))) VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char* name) {
    // First use is on the game thread. The launcher's main thread never enters the driver.
    static const auto get = open_turnip(std::getenv("QILIN_TURNIP_HOOKS"),
        std::getenv("QILIN_TURNIP_DIRECTORY"), std::getenv("QILIN_TURNIP_LIBRARY"));
    return get ? get(instance, name) : nullptr;
}
#endif
