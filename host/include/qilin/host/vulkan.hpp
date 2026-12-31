// Vulkan 1.3: the instance, the one device we draw with, and small helpers.
//
// The baseline (docs/roadmap-and-design-targets.md, "Vulkan baseline"): 1.3
// core, and of its optional features only what Mesa's v3dv driver gives a
// Raspberry Pi 4. Anything required is checked when the device is created, and
// a missing piece stops the program with its name: there are no fallbacks.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <volk.h>
#if defined(__APPLE__)
#include <vulkan/vulkan_beta.h>  // VK_KHR_portability_subset
#endif

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace qilin::host {

[[noreturn]] void die(const char* format, ...);
void check(VkResult r, const char* what);  // dies with the call's name and the error, by name
// The driver stopped or reset the GPU (VK_ERROR_DEVICE_LOST): thrown by check on a thread that asked
// for that with throw_lost(true): its caller makes the device again (video.cpp). On any other thread it
// ends the program, as every other error does. throw_lost gives back what was set before.
struct DeviceLost {
    const char* call;
};
bool throw_lost(bool on);
// Whether the device made last has been lost (as far as a call has met it).
bool device_lost();
// Tests: the answer to this thread's `after`th check from now (0: the next) is taken for a lost device.
// Below 0: none.
void lose_device_for_test(int after);
const char* result_name(VkResult r);       // "VK_ERROR_DEVICE_LOST", or "an unknown result"
// Waits for a fence as long as the GPU may reasonably take: said in the log after 5 s, and dies
// after 30 with what a player can do (a hung driver, or another program's overlay holding the GPU,
// was an endless wait: a frozen window). `what`: the work, "a frame".
void wait_fence(VkDevice device, VkFence fence, const char* what);
// One submission. Without the memory for it just now (on Windows a card another program has filled says
// so here), the work before is waited for, `make_room` gives back what it can, and it is tried again for
// three seconds, said in the log, before the program ends. The queue is the caller's meanwhile, as for
// vkQueueSubmit2 itself.
struct Gpu;
void queue_submit(const Gpu& gpu, const VkSubmitInfo2& info, VkFence fence, const std::function<void()>& make_room = {});
// Tests: the next `count` submissions' tries are refused for want of memory.
void refuse_submits_for_test(int count);
// Where die's message goes instead of only stderr: the program's own fatal
// path (its log), which doesn't return. Unset, die writes to stderr and exits.
void set_fatal_handler(void (*handler)(const char* message));

namespace detail {
// A driver's list can grow between counting and filling it. Discard partial
// results and give persistently changing lists a bounded failure path.
template <typename T, typename Query>
VkResult enumerate(std::vector<T>& entries, Query query) {
    std::vector<T> pending;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        uint32_t count = 0;
        const auto counted = query(&count, nullptr);
        if (counted != VK_SUCCESS) return counted;
        pending.resize(count);
        if (count != 0) {
            const auto result = query(&count, pending.data());
            if (result == VK_INCOMPLETE) continue;
            if (result != VK_SUCCESS) return result;
            if (count > pending.size()) return VK_ERROR_INITIALIZATION_FAILED;
            pending.resize(count);
        }
        entries.swap(pending);
        return VK_SUCCESS;
    }
    return VK_INCOMPLETE;
}
// VK_EXT_device_fault's answer in words, for the log.
std::string fault_text(const VkDeviceFaultInfoEXT& info, std::span<const VkDeviceFaultAddressInfoEXT> addresses,
                       std::span<const VkDeviceFaultVendorInfoEXT> vendor);
}  // namespace detail

struct Gpu {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;  // graphics, compute, transfer and (with a surface) present
    uint32_t family = 0;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memory{};
    std::string name;
    std::string label;   // the name it is chosen by, among `usable`
    std::string driver;  // "NVIDIA 566.36 (driver version 0x...), Vulkan 1.3.280, loader 1.3.296"
    std::vector<std::string> layers;  // the Vulkan layers offered here, other programs' overlays named as such (the log's)
    // Optional features, enabled where the device has them (the renderer
    // approximates without them, and says so once): logic ops, line
    // widths and its point sizes.
    bool logic_op = false, wide_lines = false, large_points = false;
    float max_line_width = 1.0f, max_point_size = 1.0f;
    // The depth bounds test (a game that uses it stops without it: it can't be
    // approximated, since it reads the depth already stored).
    bool depth_bounds = false;
    // Polygons drawn as lines or points (fillModeNonSolid): a game that draws them stops without it.
    bool fill_non_solid = false;
    // Clip distances written by shaders (shaderClipDistance), for user clip planes: likewise.
    bool clip_distance = false;
    // dualSrcBlend: blend factors from a second fragment output (SRC1_*); on where the device has it.
    bool dual_source_blend = false;
    // VK_KHR_present_id + VK_KHR_present_wait: the display can wait until a
    // frame is on screen, to keep at most one queued behind it (latency).
    bool present_wait = false;
    // VK_EXT_device_fault: the driver can say why the device was lost (the log's).
    bool device_fault = false;
    // VK_EXT_extended_dynamic_state3's blend enable, equation and write mask:
    // one pipeline serves every blend state, set per draw instead of compiled
    // in (no pipeline to build when the game uses a new one). dynamic_logic:
    // the logic op too (with VK_EXT_extended_dynamic_state2's). QILIN_NO_DYNAMIC_BLEND=1: off.
    bool dynamic_blend = false, dynamic_logic = false;
    // Anisotropic texture filtering: the most the device allows, or 1 without it.
    float max_anisotropy = 1.0f;
    // Whether a sampler's LOD bias has an effect. Metal's samplers have none (VK_KHR_portability_subset's
    // samplerMipLodBias): the shader adds it there.
    bool sampler_lod_bias = true;
    // Stores and atomics in fragment shaders (the renderer's per-pixel lists), where the device has them.
    bool fragment_atomics = false;
    // Optional: fragment coverage after early depth/stencil tests, for MSAA transparency lists.
    bool post_depth_coverage = false;
    // Vulkan through Metal (MoltenVK: a device of the portability subset). A render's area doesn't
    // limit its multisample resolve there, and an Apple GPU can run a fragment shader for each
    // sample unasked (the renderer's per-pixel lists). sample_shading: a shader may name its sample.
    bool portability = false, sample_shading = false;
    // Multisampling: the most samples a pixel the device renders colour,
    // depth and stencil with together (1, 2, 4, 8; every 1.3 device has 4).
    uint32_t max_samples = 1;
    // Every count it takes (VK_SAMPLE_COUNT_*_BIT): not every one below the most
    // (Mesa's lavapipe has 1 and 4, not 2).
    uint32_t sample_counts = 1;
    bool takes_samples(uint32_t n) const { return n == 1 || (n <= 64 && (sample_counts & n)); }
    // The most samples it takes, up to `n`.
    uint32_t samples_up_to(uint32_t n) const {
        uint32_t most = 1;
        for (uint32_t s = 2; s <= n && s <= 64; s *= 2)
            if (takes_samples(s)) most = s;
        return most;
    }
    // The processor draws (no graphics driver, a virtual machine): it works, slowly.
    bool software() const { return properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU; }
    // Every device here that could draw (the settings menu offers them), by what tells them apart: two
    // of one name are "X" and "X (2)" (card_choice.hpp).
    std::vector<std::string> usable;

    // `instance_extensions`: what the window system needs (none when headless).
    // `surface`: if given, the queue must be able to present to it.
    static Gpu create(std::span<const char* const> instance_extensions, bool want_swapchain,
                      VkSurfaceKHR (*make_surface)(VkInstance, void*) = nullptr, void* surface_arg = nullptr,
                      VkSurfaceKHR* surface_out = nullptr);
    void destroy();
    // Whether a driver offers a device to draw with at all just now: after a lost one, a driver being
    // updated or started again may take some seconds. Not while a Gpu is in use. QILIN_TEST_NO_CARD=<n>
    // (tests): the first n answers are no.
    static bool offered();

    // The device to use when it's there (by its label in `usable`; empty: the best one).
    // Set before create.
    static void prefer(const std::string& name);

    // Other programs' overlays, recorders and shader caches kept out of this one, for a start after
    // one that showed nothing (start_mark.hpp). Before create.
    static void leave_out_overlays();
    static bool overlays_left_out();
    // Whether a layer is one of those, by its name.
    static bool overlay_layer(const std::string& name);

    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) const;

private:
    VkResult open(const std::vector<VkExtensionProperties>& selected_extensions, bool want_swapchain);
};

// A buffer or image with its own memory (the renderer will pool these).
struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
    VkDeviceSize allocated = 0;  // the memory's size (at least `size`)
    // The memory's: writes and reads seen by both sides without flushes (false: invalidate before reading), and
    // cached for the CPU (reads at memory speed; uncached memory reads slowly, a load at a time).
    bool coherent = true, cached = false;
    // Mapped, coherent; of the types with `preferred` too where the device has one (HOST_CACHED_BIT: for the CPU
    // to read).
    static Buffer host_visible(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage,
                               VkMemoryPropertyFlags preferred = 0);
    // In the GPU's own memory (written by the GPU, or by copies), preferring `preferred` likewise. Mapped only if
    // the memory happens to be host visible (a device whose memory is all one, as integrated GPUs' often is).
    static Buffer device_local(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage,
                               VkMemoryPropertyFlags preferred = 0);
    // For the GPU to write and the CPU to read back: mapped, host-cached where the device has it (coherent if it can
    // be, else not: invalidate), else plain coherent memory.
    static Buffer readback(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // The same, for a picture the game can go on without (a screenshot's): an empty buffer where the device has no
    // memory for it.
    static Buffer try_readback(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // [offset, offset + bytes) made visible to the CPU after the GPU wrote it and the CPU waited for that (with a
    // HOST_READ barrier): nothing for coherent memory; whole nonCoherentAtomSize atoms otherwise.
    void invalidate(const Gpu& gpu, VkDeviceSize offset, VkDeviceSize bytes) const;
    void destroy(const Gpu& gpu);
};
struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0, height = 0, levels = 1;
    // Depth formats get a depth view (with the stencil, for a format that has
    // one); others a colour view of every level. `samples` > 1: a
    // multisampled image (one level), to render into and resolve.
    // `shared`: its memory may be a range of a block shared with other images (a texture's).
    static Image create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                        uint32_t levels = 1, uint32_t samples = 1, bool shared = false);
    // The same, for an image the program can do without (a larger resolution's, an effect's, a
    // replaced texture's): false, and `out` empty, where the device has no memory for it.
    static bool try_create(Image& out, const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                           uint32_t levels = 1, uint32_t samples = 1, bool shared = false);
    // Tests: the try_create `after` more successful ones from now, and the `count` - 1 after it, are refused.
    static void refuse_for_test(int after, int count = 1);
    uint32_t samples = 1;
    // Where its memory is part of a shared block (vulkan.cpp's image pool): the block and its range.
    void* pool_block = nullptr;
    VkDeviceSize pool_offset = 0, pool_size = 0;
    void destroy(const Gpu& gpu);
};

// One layout transition with synchronization2, for everything the image needs
// (and an execution and memory dependency on all earlier work on the queue).
void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT);
bool is_depth(VkFormat format);

}  // namespace qilin::host
