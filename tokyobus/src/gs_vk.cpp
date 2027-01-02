// The GS on Vulkan 1.3 (docs/gs.md, "Vulkan renderer"). See gs_vk.hpp for the design in short.
//
// Every image stays in VK_IMAGE_LAYOUT_GENERAL (but the picture handed to the display), and work is ordered by a
// full memory barrier at each change of phase (before a rendering scope, around copies and uploads). That costs a
// little GPU time and keeps the synchronization obviously right.
#include "gs_vk.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

#include "gs_shaders.inc"
#include "texture_packs.hpp"
#include "qilin/host/file_writer.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/pipeline_cache.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus {

using namespace gs;
using qilin::host::Buffer;
using qilin::host::check;
using qilin::host::Gpu;
using qilin::host::Image;

namespace {

constexpr uint32_t bits(uint64_t v, unsigned lo, unsigned n) {
    return static_cast<uint32_t>((v >> lo) & ((uint64_t(1) << n) - 1));
}

constexpr VkFormat kColor = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kDepth = VK_FORMAT_D32_SFLOAT;
constexpr unsigned kSlots = 2;
constexpr VkDeviceSize kStaging = 32u << 20;
constexpr size_t kMaxTargets = 48, kMaxTextures = 512;
constexpr double kZScale = 1.0 / 4294967296.0;

struct GpuVertex {
    float x, y, z;
    uint8_t rgba[4];
    float s, t, q, fog;
};
static_assert(sizeof(GpuVertex) == 32);

// prim.vert/prim.frag's push constants (gs_shaders/common.glsl).
struct Push {
    float target[2];
    float scale, k;
    int32_t tex[4], region[4], misc[4], misc2[4];
};
static_assert(sizeof(Push) == 80);

struct ComposePush {
    int32_t c1[4], c2[4], mode[4], scale[4];
};

// The memory layout a format shares with others: CT24 is CT32's, Z24 is Z32's.
uint32_t layout_of(uint32_t psm) {
    if (psm == PSMCT24) return PSMCT32;
    if (psm == PSMZ24) return PSMZ32;
    return psm;
}

uint32_t rgba_word(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | g << 8 | b << 16 | a << 24; }

uint32_t expand16(uint32_t p, uint32_t ta0, uint32_t ta1, bool aem) {
    uint32_t r = (p & 0x1F) << 3, g = ((p >> 5) & 0x1F) << 3, b = ((p >> 10) & 0x1F) << 3;
    uint32_t a = (p & 0x8000) ? ta1 : ((aem && (p & 0x7FFF) == 0) ? 0 : ta0);
    return rgba_word(r, g, b, a);
}

// A 16-bit pixel as a target holds it: 5 bits shifted up, alpha 0x80 or 0.
uint32_t widen16(uint32_t p) { return expand16(p, 0, 0x80, false); }
uint32_t narrow16(uint32_t c) {
    return ((c >> 3) & 0x1F) | ((c >> 11) & 0x1F) << 5 | ((c >> 19) & 0x1F) << 10 | ((c >> 31) & 1) << 15;
}

void page_geometry(uint32_t psm, uint32_t& pw, uint32_t& ph, bool& wide) {
    wide = false;
    switch (psm_bits(psm)) {
    case 32: case 24: pw = 64; ph = 32; break;
    case 16: pw = 64; ph = 64; break;
    case 8: pw = 128; ph = 64; wide = psm == PSMT8; if (psm == PSMT8H) { pw = 64; ph = 32; } break;
    default: pw = 128; ph = 128; wide = psm == PSMT4; if (psm != PSMT4) { pw = 64; ph = 32; } break;
    }
}

struct Rect {
    int x0 = 0, y0 = 0, x1 = -1, y1 = -1;  // inclusive, 1x pixels
    bool empty() const { return x1 < x0 || y1 < y0; }
    bool overlaps(const Rect& o) const { return !empty() && !o.empty() && x0 <= o.x1 && o.x0 <= x1 && y0 <= o.y1 && o.y0 <= y1; }
    void unite(const Rect& o) {
        if (o.empty()) return;
        if (empty()) { *this = o; return; }
        x0 = std::min(x0, o.x0); y0 = std::min(y0, o.y0); x1 = std::max(x1, o.x1); y1 = std::max(y1, o.y1);
    }
};

}  // namespace

struct Target {
    uint32_t layout = 0, bp = 0, fbw = 1, w = 0, h = 0, pw = 64, ph = 32, cols = 1, rows = 1;
    bool depth = false;
    uint32_t zmask = 0xFFFFFFFFu;
    Image img, copy, stage;
    std::vector<uint64_t> synced;
    std::vector<uint8_t> newer, invalid;
    bool fresh = true, any_invalid = false;
    uint64_t checked = 0, last_use = 0;
    uint64_t drawn = 0, looked = 0;  // the vertical blank it was last drawn in, and read as a texture or shown in
    uint32_t count() const { return cols * rows; }
    uint32_t page(uint32_t i) const { return (bp / 32 + i) & 511; }
    // The page's index in this target, or count() when it isn't one of its pages.
    uint32_t index(uint32_t p) const {
        uint32_t i = (p - bp / 32) & 511;
        return i < count() ? i : count();
    }
    Rect page_rect(uint32_t i) const {
        Rect r;
        r.x0 = static_cast<int>((i % cols) * pw);
        r.y0 = static_cast<int>((i / cols) * ph);
        r.x1 = std::min(r.x0 + static_cast<int>(pw), static_cast<int>(w)) - 1;
        r.y1 = std::min(r.y0 + static_cast<int>(ph), static_cast<int>(h)) - 1;
        return r;
    }
};

struct Tex {
    // clut: the CLUT's contents' hash (not its generation: games load the same palette again every frame); data: the
    // hash of the pages the texture reads, so that a texture uploaded again unchanged isn't decoded again.
    uint64_t key = 0, texa = 0, clut = 0, data = 0, built = 0, last_use = 0;
    uint32_t w = 0, h = 0, page_first = 0, page_count = 0;
    bool redo = false;  // decoded again at its next use (texture packs: dumping turned on)
    uint32_t max_alpha = 0;  // the largest texel alpha decoded (blending: As above 0x80 can't be a blend factor)
    Image img;
    // Texture packs (texture_packs.hpp): the name the texture is known by ("" until asked with packs on), the packs'
    // generation it was looked up in, and its replacement once read (drawn instead, sampled by the hardware sampler).
    std::string pack;
    uint64_t pack_gen = 0;
    Image rep;
    uint32_t rep_max_alpha = 0;
};

uint64_t tex_index_key(uint64_t key, uint64_t texa, uint64_t clut) {
    uint64_t h = key * 0x9E3779B97F4A7C15ull;
    h ^= (texa + 0x632BE59BD9B4E019ull) * 0xC2B2AE3D27D4EB4Full;
    h ^= clut * 0x165667B19E3779F9ull;
    return h ^ (h >> 29);
}

// A fast 64-bit hash of words (four lanes, multiply-xorshift), for the texture cache's contents checks.
// Words are read with memcpy: the CLUT copy it hashes need not be 4-byte aligned.
uint64_t hash_words(const void* words, size_t n, uint64_t seed) {
    const auto* b = static_cast<const unsigned char*>(words);
    const auto w = [b](size_t i) { uint32_t v; std::memcpy(&v, b + i * 4, 4); return v; };
    constexpr uint64_t k = 0x9E3779B97F4A7C15ull;
    uint64_t h[4] = {seed ^ k, seed + k, seed * k + 1, ~seed};
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
        for (unsigned l = 0; l < 4; ++l) {
            const uint64_t v = uint64_t(w(i + 2 * l)) | uint64_t(w(i + 2 * l + 1)) << 32;
            h[l] = (h[l] ^ v) * k;
            h[l] ^= h[l] >> 29;
        }
    uint64_t r = h[0] ^ (h[1] * 3) ^ (h[2] * 5) ^ (h[3] * 7) ^ n;
    for (; i < n; ++i) r = (r ^ w(i)) * k;
    r ^= r >> 31;
    return r * k ^ (r >> 29);
}

struct Slot {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    Buffer staging;
    VkDeviceSize used = 0;
    bool submitted = false;
    std::vector<Image> dead_images;
    std::vector<VkSampler> dead_samplers;
};

// What a batch of primitives shares: drawn with one vkCmdDraw per pass. Compared bytewise.
struct BatchKey {
    Target* t;
    Target* z;
    VkPipeline pass[2];
    VkImageView tex, hw, dst;
    VkSampler hw_sampler;
    VkRect2D scissor;
    float blend_const;
    uint32_t copy;  // 0: none; 1: the batch's area into the target's copy; 2: all of it
    Push push;
};

struct TexBind {
    VkImageView view = VK_NULL_HANDLE, hw = VK_NULL_HANDLE;
    int kind = 0, scale = 1, ox = 0, oy = 0;
    bool feedback = false, use_hw = false;
    int max_alpha = -1;  // the texels' largest alpha (-1: not known: a render target's)
};

struct GsVk::Impl {
    Gpu& gpu;
    LocalMemory& mem;
    GsVk& self;
    unsigned scale = 1;
    // The render resolution asked for (0: none yet) and the most of it there was graphics memory for; asking for
    // another one tries again from the top.
    unsigned scale_asked = 0, scale_most = 4;
    bool short_said = false;  // "graphics memory is short", once a run
    uint64_t use_clock = 0, blanks = 0;

    VkDescriptorSetLayout prim_dsl = VK_NULL_HANDLE, comp_dsl = VK_NULL_HANDLE;
    VkPipelineLayout prim_layout = VK_NULL_HANDLE, comp_layout = VK_NULL_HANDLE;
    VkShaderModule prim_frag_dual = VK_NULL_HANDLE;  // prim.frag with -DDUAL (gpu.dual_source_blend)
    VkShaderModule prim_vert = VK_NULL_HANDLE, prim_frag = VK_NULL_HANDLE, full_vert = VK_NULL_HANDLE,
                   comp_frag = VK_NULL_HANDLE;
    VkPipeline comp_pipe = VK_NULL_HANDLE;
    VkSampler nearest = VK_NULL_HANDLE;
    VkSampler hw[4] = {};
    unsigned hw_aniso = 0;
    std::map<std::array<int32_t, 33>, VkPipeline> pipes;
    std::filesystem::path pipeline_file;
    std::unique_ptr<qilin::host::PipelineCache> pipeline_cache;  // (made in init, before the first pipeline)
    size_t cache_kept = 0;       // its size as last read or written (the file writer's thread once saves_posted)
    bool saves_posted = false;
    uint64_t pipelines_made = 0, pipeline_us = 0, pipeline_worst_us = 0;  // the whole run's (stats are reset)
    // Readbacks (write-backs, read_picture): host-cached memory where the device has it, as the CPU reads every byte
    // of it (uncached memory reads a load at a time). Each use is waited for before the next, so one is enough.
    Buffer readback;
    uint64_t clut_hashed_gen = 0, clut_hash = 0;  // the CLUT's hash, for its generation

    Slot slots[kSlots];
    unsigned cur = 0;
    bool recording = false;
    bool rendering = false;
    Target* r_t = nullptr;
    Target* r_z = nullptr;
    struct {  // the open batch's first primitive, if a sprite as wide as its target (GsVk::Stats)
        bool is = false, whole = false;
        std::array<int32_t, 4> edges{}, scissor{};
    } first_sprite;

    std::vector<std::unique_ptr<Target>> targets;
    std::vector<Target*> page_users[512];
    uint32_t page_newer[512] = {};
    std::vector<std::unique_ptr<Tex>> textures;
    // The textures by their registers (Tex::key, texa, clut mixed): a draw's lookup sees only its own candidates.
    std::unordered_multimap<uint64_t, Tex*> tex_index;
    // Each page's contents' hash, valid while the page's write stamp is page_hash_stamp's (texture lookups combine them).
    std::array<uint64_t, 512> page_hash{}, page_hash_stamp{};
    Image dummy, display_src[2], out[2];
    bool out_presented[2] = {};
    unsigned out_idx = 0;
    uint32_t shown_w = 0, shown_h = 0;  // the last picture's size (1x): black at it while both circuits are off
    bool dummy_ready = false;

    Tex* tex_kept = nullptr;  // the texture of the draw being set up

    BatchKey batch{};
    std::vector<GpuVertex> verts;
    TexturePacks* packs = nullptr;  // GsVk::set_texture_packs
    bool packs_limit_set = false;
    Rect area;  // the batch's pixels (1x)

    Impl(Gpu& g, LocalMemory& m, GsVk& s, std::filesystem::path file)
        : gpu(g), mem(m), self(s), pipeline_file(std::move(file)) {}

    // ---- Commands -------------------------------------------------------------------------------------------

    VkCommandBuffer cb() {
        Slot& s = slots[cur];
        if (!recording) {
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            check(vkBeginCommandBuffer(s.cb, &bi), "vkBeginCommandBuffer");
            recording = true;
        }
        return s.cb;
    }

    void barrier() {
        VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb(), &d);
    }

    void end_rendering() {
        if (!rendering) return;
        vkCmdEndRendering(cb());
        rendering = false;
        r_t = r_z = nullptr;
    }

    void retire_slot(Slot& s) {
        for (Image& i : s.dead_images) i.destroy(gpu);
        s.dead_images.clear();
        for (VkSampler x : s.dead_samplers) vkDestroySampler(gpu.device, x, nullptr);
        s.dead_samplers.clear();
    }

    // The slot's commands to the queue. On Windows a submission is where a card another program has filled says so: what
    // it draws with doesn't fit all at once. Nothing of it has run then, and it may go through once the work before it
    // is done, or in a moment: tried again for three seconds (the game ended at the first refusal).
    void queue_submit(Slot& s) {
        constexpr int kTries = 60;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &s.cb;
        const auto once = [&] {
            std::unique_lock<std::mutex> l;
            if (self.queue_lock) l = std::unique_lock(*self.queue_lock);
            return vkQueueSubmit(gpu.queue, 1, &si, s.fence);
        };
        VkResult r = once();
        for (int k = 0; (r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY) && k < kTries; ++k) {
            if (k == 0) {
                qilin::rt::log("GS (Vulkan): %s has no memory for this work just now: trying again for %d seconds",
                               gpu.name.c_str(), kTries / 20);
                for (Slot& o : slots)
                    if (&o != &s && o.submitted) {
                        qilin::host::wait_fence(gpu.device, o.fence, "the game's drawing");
                        retire_slot(o);  // (what only that work still used: its memory goes back)
                    }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            r = once();
        }
        check(r, "vkQueueSubmit");
    }

    // Wait for a slot's work, the time counted (card_wait_us).
    void wait_for_card(VkFence fence) {
        const auto from = std::chrono::steady_clock::now();
        qilin::host::wait_fence(gpu.device, fence, "the game's drawing");
        self.card_wait_us_.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - from).count()),
                                     std::memory_order_relaxed);
    }

    // The pipeline cache with what the display and the menu made through it: its size says that it grew.
    void save_pipelines() {
        size_t size = 0;
        if (vkGetPipelineCacheData(gpu.device, pipeline_cache->handle(), &size, nullptr) == VK_SUCCESS && size != cache_kept) pipeline_cache->created();
        if (pipeline_cache->save()) cache_kept = size;
    }

    // Submit what is recorded; `wait`: until it is done. Moves to the next slot (waiting for its last use).
    void submit(bool wait) {
        end_rendering();
        Slot& s = slots[cur];
        if (recording) {
            check(vkEndCommandBuffer(s.cb), "vkEndCommandBuffer");
            queue_submit(s);
            s.submitted = true;
            recording = false;
        }
        if (wait && s.submitted) wait_for_card(s.fence);
        cur = (cur + 1) % kSlots;
        Slot& n = slots[cur];
        if (n.submitted) {
            wait_for_card(n.fence);
            n.submitted = false;
        }
        check(vkResetFences(gpu.device, 1, &n.fence), "vkResetFences");
        check(vkResetCommandPool(gpu.device, n.pool, 0), "vkResetCommandPool");
        check(vkResetDescriptorPool(gpu.device, n.dpool, 0), "vkResetDescriptorPool");
        n.used = 0;
        retire_slot(n);
    }

    // Staging space in the current slot (host visible): vertices, uploads, readbacks.
    VkDeviceSize alloc(VkDeviceSize size) {
        size = (size + 15) & ~VkDeviceSize(15);
        if (slots[cur].used + size > slots[cur].staging.size) {
            submit(false);
            Slot& s = slots[cur];
            if (size > s.staging.size) {
                s.staging.destroy(gpu);
                s.staging = Buffer::host_visible(gpu, std::max(size, kStaging),
                                                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            }
        }
        VkDeviceSize off = slots[cur].used;
        slots[cur].used += size;
        return off;
    }
    uint8_t* staging_at(VkDeviceSize off) { return static_cast<uint8_t*>(slots[cur].staging.mapped) + off; }

    // The readback buffer with room for `size` bytes (its last use was waited for: it can be replaced).
    void readback_room(VkDeviceSize size) {
        if (readback.size >= size) return;
        readback.destroy(gpu);
        readback = Buffer::readback(gpu, std::max(size, VkDeviceSize(4) << 20), VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    }
    // After copies into the readback buffer: their writes made visible to the host once the fence is waited for.
    void readback_barrier() {
        VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        b.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb(), &d);
    }

    // An image in GENERAL, or none (Image::image null) where the graphics card has no memory for it even after what can
    // be spared went (free_spares): the caller does without it or asks for less (lower_scale). `shared`: its memory may be
    // a range of a block shared with other images (the textures', of which there are hundreds: a card allows only so
    // many allocations). `layout`: false leaves it UNDEFINED.
    Image new_image(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage, uint32_t levels = 1, bool shared = false,
                    bool layout = true) {
        flush();
        end_rendering();
        Image im;
        if (!Image::try_create(im, gpu, w, h, f, usage, levels, 1, shared)) {
            free_spares();
            if (!Image::try_create(im, gpu, w, h, f, usage, levels, 1, shared)) return {};
        }
        if (layout)
            qilin::host::transition(cb(), im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                                    f == kDepth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
        return im;
    }

    // What is dropped so far destroyed now, not when its slot comes round: everything recorded submitted and waited for.
    void destroy_dropped() {
        end_rendering();
        (void)cb();  // (so that there is a submission: its fence is behind the display's use of the pictures too)
        submit(true);   // to the other slot, whose own dropped images go,
        submit(false);  // and back to this one, whose go now
    }

    // Graphics memory is short: what can be made again goes (the textures not used by the draw being set up, the texture
    // packs' replacements, the targets' upload stages). The targets hold the picture and stay.
    void free_spares() {
        for (auto& t : textures) {
            if (t.get() == tex_kept) continue;
            if (!t->img.image && !t->rep.image) continue;
            forget(*t);
        }
        for (auto& t : targets) drop(t->stage);
        destroy_dropped();
    }

    // A texture's entry emptied: decoded again when the game next draws with it.
    void forget(Tex& t) {
        unindex(t);
        drop(t.img);
        drop(t.rep);
        t.key = ~uint64_t(0);
        t.pack.clear();
        t.pack_gen = 0;
        t.redo = false;
    }
    void unindex(Tex& t) {
        if (t.key == ~uint64_t(0)) return;
        const auto range = tex_index.equal_range(tex_index_key(t.key, t.texa, t.clut));
        for (auto it = range.first; it != range.second; ++it)
            if (it->second == &t) { tex_index.erase(it); break; }
    }

    // The render resolution asked for, or the most of it there was memory for since it was asked.
    void set_scale(unsigned want) {
        if (want != scale_asked) scale_asked = want, scale_most = 4;
        if (const unsigned s = std::min(want, scale_most); s != scale) rescale(s);
    }

    // No memory for something the picture needs, with every spare gone: every target at the next lower resolution, what
    // they hold kept (through local memory). At the game's own there is nothing left to give up: the game ends, said.
    void lower_scale() {
        if (scale <= 1) check(VK_ERROR_OUT_OF_DEVICE_MEMORY, "the game's picture at its own resolution");
        const unsigned next = scale - 1;
        qilin::rt::log("GS (Vulkan): %s has no memory for the picture at %ux: drawn at %ux from here (choose the render "
                       "resolution again in the settings, F1, to try the higher one)", gpu.name.c_str(), scale, next);
        if (!scale_asked) scale_asked = scale;
        scale_most = next;
        self.lowered_.store(next, std::memory_order_relaxed);
        rescale(next);
        destroy_dropped();
    }
    void drop(Image& im) {
        if (im.image) slots[cur].dead_images.push_back(im);
        im = {};
    }

    void begin_rendering(Target* t, Target* z) {
        if (rendering && r_t == t && r_z == z) return;
        end_rendering();
        barrier();
        VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca.imageView = t->img.view;
        ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingAttachmentInfo za = ca;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
        ri.renderArea.extent = {t->img.width, t->img.height};
        if (z) {
            za.imageView = z->img.view;
            ri.pDepthAttachment = &za;
            ri.renderArea.extent.width = std::min(ri.renderArea.extent.width, z->img.width);
            ri.renderArea.extent.height = std::min(ri.renderArea.extent.height, z->img.height);
        }
        ++self.stats.passes;
        const uint64_t pixels = uint64_t(ri.renderArea.extent.width) * ri.renderArea.extent.height;
        self.stats.color_pixels += pixels;
        if (z) self.stats.depth_pixels += pixels;
        vkCmdBeginRendering(cb(), &ri);
        rendering = true;
        r_t = t;
        r_z = z;
    }

    // ---- Set-up ---------------------------------------------------------------------------------------------

    VkShaderModule module(const uint32_t* code, size_t bytes) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = bytes;
        ci.pCode = code;
        VkShaderModule m;
        check(vkCreateShaderModule(gpu.device, &ci, nullptr, &m), "vkCreateShaderModule");
        return m;
    }

    VkDescriptorSetLayout set_layout(uint32_t n) {
        VkDescriptorSetLayoutBinding b[3] = {};
        for (uint32_t i = 0; i < n; ++i) {
            b[i].binding = i;
            b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            b[i].descriptorCount = 1;
            b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = n;
        ci.pBindings = b;
        VkDescriptorSetLayout l;
        check(vkCreateDescriptorSetLayout(gpu.device, &ci, nullptr, &l), "vkCreateDescriptorSetLayout");
        return l;
    }

    VkPipelineLayout pipe_layout(VkDescriptorSetLayout dsl, uint32_t push, VkShaderStageFlags stages) {
        VkPushConstantRange r{stages, 0, push};
        VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ci.setLayoutCount = 1;
        ci.pSetLayouts = &dsl;
        ci.pushConstantRangeCount = 1;
        ci.pPushConstantRanges = &r;
        VkPipelineLayout l;
        check(vkCreatePipelineLayout(gpu.device, &ci, nullptr, &l), "vkCreatePipelineLayout");
        return l;
    }

    void make_hw_samplers(unsigned aniso) {
        for (VkSampler& s : hw)
            if (s) { slots[cur].dead_samplers.push_back(s); s = VK_NULL_HANDLE; }
        float a = std::min(static_cast<float>(aniso), gpu.max_anisotropy);
        for (int i = 0; i < 4; ++i) {
            VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            ci.magFilter = ci.minFilter = VK_FILTER_LINEAR;
            // (Every level: a texture pack's replacement has its own; the GS's textures are one level.)
            ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
            ci.maxLod = VK_LOD_CLAMP_NONE;
            ci.addressModeU = (i & 1) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
            ci.addressModeV = (i & 2) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
            ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
            ci.anisotropyEnable = a > 1.0f ? VK_TRUE : VK_FALSE;
            ci.maxAnisotropy = std::max(a, 1.0f);
            check(vkCreateSampler(gpu.device, &ci, nullptr, &hw[i]), "vkCreateSampler");
        }
        hw_aniso = aniso;
    }

    void init() {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(gpu.physical, kDepth, &fp);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                          VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if ((fp.optimalTilingFeatures & need) != need)
            qilin::rt::fatal("GS (Vulkan): %s has no D32_SFLOAT depth attachment with transfers", gpu.name.c_str());
        for (Slot& s : slots) {
            VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
            pci.queueFamilyIndex = gpu.family;
            check(vkCreateCommandPool(gpu.device, &pci, nullptr, &s.pool), "vkCreateCommandPool");
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            ai.commandPool = s.pool;
            ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            ai.commandBufferCount = 1;
            check(vkAllocateCommandBuffers(gpu.device, &ai, &s.cb), "vkAllocateCommandBuffers");
            VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            check(vkCreateFence(gpu.device, &fci, nullptr, &s.fence), "vkCreateFence");
            VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * 2048};
            VkDescriptorPoolCreateInfo dci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            dci.maxSets = 2048;
            dci.poolSizeCount = 1;
            dci.pPoolSizes = &ps;
            check(vkCreateDescriptorPool(gpu.device, &dci, nullptr, &s.dpool), "vkCreateDescriptorPool");
            s.staging = Buffer::host_visible(gpu, kStaging, VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                                                VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                                                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        }
        // (Its own writes two seconds after new pipelines came in the middle of play: save_pipelines_soon instead, and the end.)
        pipeline_cache = std::make_unique<qilin::host::PipelineCache>(gpu, pipeline_file, std::chrono::hours(24));
        (void)vkGetPipelineCacheData(gpu.device, pipeline_cache->handle(), &cache_kept, nullptr);
        if (!pipeline_file.empty())
            qilin::rt::log("GS (Vulkan): pipeline cache %s: %zu bytes given back to the driver", qilin::utf8_path(pipeline_file).c_str(),
                           pipeline_cache->loaded());
        prim_dsl = set_layout(3);
        comp_dsl = set_layout(2);
        prim_layout = pipe_layout(prim_dsl, sizeof(Push), VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
        comp_layout = pipe_layout(comp_dsl, sizeof(ComposePush), VK_SHADER_STAGE_FRAGMENT_BIT);
        prim_vert = module(kGsPrimVert, sizeof(kGsPrimVert));
        prim_frag = module(kGsPrimFrag, sizeof(kGsPrimFrag));
        if (gpu.dual_source_blend) prim_frag_dual = module(kGsPrimFragDual, sizeof(kGsPrimFragDual));
        full_vert = module(kGsFullVert, sizeof(kGsFullVert));
        comp_frag = module(kGsComposeFrag, sizeof(kGsComposeFrag));
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &nearest), "vkCreateSampler");
        make_hw_samplers(1);
        comp_pipe = make_pipeline(full_vert, comp_frag, comp_layout, nullptr, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                                  false, VK_COMPARE_OP_ALWAYS, false, nullptr, 0xF, false);
        dummy = new_image(1, 1, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (!dummy.image) check(VK_ERROR_OUT_OF_DEVICE_MEMORY, "the renderer's first image");
        VkClearColorValue zero{};
        VkImageSubresourceRange rr{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb(), dummy.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rr);
    }

    void destroy() {
        const bool lost = self.lost();  // (nothing more is given to it, nor waited for)
        if (!lost) {
            flush();
            submit(true);
        }
        for (unsigned i = 0; i < kSlots && !lost; ++i) {
            Slot& s = slots[i];
            if (s.submitted) qilin::host::wait_fence(gpu.device, s.fence, "the game's last drawing");
        }
        vkDeviceWaitIdle(gpu.device);
        for (auto& t : targets) { t->img.destroy(gpu); t->copy.destroy(gpu); t->stage.destroy(gpu); }
        for (auto& t : textures) { t->img.destroy(gpu); t->rep.destroy(gpu); }
        dummy.destroy(gpu);
        for (Image& i : display_src) i.destroy(gpu);
        for (Image& i : out) i.destroy(gpu);
        for (auto& [k, p] : pipes) vkDestroyPipeline(gpu.device, p, nullptr);
        vkDestroyPipeline(gpu.device, comp_pipe, nullptr);
        if (!pipeline_file.empty())
            qilin::rt::log("GS (Vulkan): %llu pipelines made in %.1f ms in all, the slowest %.1f ms",
                           static_cast<unsigned long long>(pipelines_made), double(pipeline_us) / 1000.0,
                           double(pipeline_worst_us) / 1000.0);
        if (saves_posted) (void)qilin::host::file_writer().wait();
        save_pipelines();
        pipeline_cache.reset();
        readback.destroy(gpu);
        for (Slot& s : slots) {
            retire_slot(s);
            s.staging.destroy(gpu);
            vkDestroyDescriptorPool(gpu.device, s.dpool, nullptr);
            vkDestroyFence(gpu.device, s.fence, nullptr);
            vkDestroyCommandPool(gpu.device, s.pool, nullptr);
        }
        for (VkSampler s : hw) vkDestroySampler(gpu.device, s, nullptr);
        vkDestroySampler(gpu.device, nearest, nullptr);
        for (VkShaderModule m : {prim_vert, prim_frag, prim_frag_dual, full_vert, comp_frag})
            if (m) vkDestroyShaderModule(gpu.device, m, nullptr);
        vkDestroyPipelineLayout(gpu.device, prim_layout, nullptr);
        vkDestroyPipelineLayout(gpu.device, comp_layout, nullptr);
        vkDestroyDescriptorSetLayout(gpu.device, prim_dsl, nullptr);
        vkDestroyDescriptorSetLayout(gpu.device, comp_dsl, nullptr);
    }

    // A graphics pipeline. `spec`: prim.frag's constants 0-21 (null for compose); `point`: prim.vert's.
    VkPipeline make_pipeline(VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout, const int32_t* spec,
                             const int32_t* point, VkPrimitiveTopology topology, bool depth, VkCompareOp zop,
                             bool zwrite, const VkPipelineColorBlendAttachmentState* blend, uint32_t mask,
                             bool has_depth) {
        VkSpecializationMapEntry fe[22], ve{30, 0, 4};
        for (uint32_t i = 0; i < 22; ++i) fe[i] = {i, i * 4, 4};
        VkSpecializationInfo fsi{22, fe, 22 * 4, spec};
        VkSpecializationInfo vsi{1, &ve, 4, point};
        VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
        st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        st[0].module = vs;
        st[0].pName = "main";
        st[0].pSpecializationInfo = point ? &vsi : nullptr;
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        st[1].module = fs;
        st[1].pName = "main";
        st[1].pSpecializationInfo = spec ? &fsi : nullptr;

        VkVertexInputBindingDescription vb{0, sizeof(GpuVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription va[5] = {
            {0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
            {1, 0, VK_FORMAT_R32_SFLOAT, 8},
            {2, 0, VK_FORMAT_R8G8B8A8_UINT, 12},
            {3, 0, VK_FORMAT_R32G32B32_SFLOAT, 16},
            {4, 0, VK_FORMAT_R32_SFLOAT, 28},
        };
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        if (spec) {
            vi.vertexBindingDescriptionCount = 1;
            vi.pVertexBindingDescriptions = &vb;
            vi.vertexAttributeDescriptionCount = 5;
            vi.pVertexAttributeDescriptions = va;
        }
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = topology;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = depth ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = zwrite ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = zop;
        VkPipelineColorBlendAttachmentState none{};
        none.colorWriteMask = mask;
        VkPipelineColorBlendStateCreateInfo cb_{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb_.attachmentCount = 1;
        cb_.pAttachments = blend ? blend : &none;
        VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
        VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = 3;
        dy.pDynamicStates = dyn;
        VkFormat cf = kColor;
        VkPipelineRenderingCreateInfo rci{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rci.colorAttachmentCount = 1;
        rci.pColorAttachmentFormats = &cf;
        rci.depthAttachmentFormat = has_depth ? kDepth : VK_FORMAT_UNDEFINED;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.pNext = &rci;
        ci.stageCount = 2;
        ci.pStages = st;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &ds;
        ci.pColorBlendState = &cb_;
        ci.pDynamicState = &dy;
        ci.layout = layout;
        VkPipeline p;
        const auto start = std::chrono::steady_clock::now();
        check(vkCreateGraphicsPipelines(gpu.device, pipeline_cache->handle(), 1, &ci, nullptr, &p), "vkCreateGraphicsPipelines");
        const auto us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
        pipeline_cache->created();
        ++self.stats.pipelines;
        self.stats.pipeline_us += us;
        self.pipelines_us_.fetch_add(us, std::memory_order_relaxed);
        self.stats.pipeline_worst_us = std::max(self.stats.pipeline_worst_us, us);
        ++pipelines_made;
        pipeline_us += us;
        pipeline_worst_us = std::max(pipeline_worst_us, us);
        return p;
    }

    // The pipeline for a variant: k[0..21] prim.frag's constants, k[22] point, k[23] topology, k[24] has depth,
    // k[25] depth op, k[26] depth write, k[27] blend on, k[28..30] src factor, dst factor, op, k[31] write mask,
    // k[32] the blend factor from the shader's second output (prim_frag_dual).
    VkPipeline pipeline(const std::array<int32_t, 33>& k) {
        auto it = pipes.find(k);
        if (it != pipes.end()) return it->second;
        VkPipelineColorBlendAttachmentState b{};
        b.blendEnable = k[27] ? VK_TRUE : VK_FALSE;
        b.srcColorBlendFactor = static_cast<VkBlendFactor>(k[28]);
        b.dstColorBlendFactor = static_cast<VkBlendFactor>(k[29]);
        b.colorBlendOp = static_cast<VkBlendOp>(k[30]);
        b.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        b.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        b.alphaBlendOp = VK_BLEND_OP_ADD;
        b.colorWriteMask = static_cast<VkColorComponentFlags>(k[31]);
        VkPipeline p = make_pipeline(prim_vert, k[32] ? prim_frag_dual : prim_frag, prim_layout, k.data(), &k[22],
                                     static_cast<VkPrimitiveTopology>(k[23]), k[24] != 0,
                                     static_cast<VkCompareOp>(k[25]), k[26] != 0, &b, static_cast<uint32_t>(k[31]),
                                     k[24] != 0);
        pipes.emplace(k, p);
        return p;
    }

    // ---- Targets and local memory -------------------------------------------------------------------------

    void mark_newer(Target& t, const Rect& r) {
        if (r.empty()) return;
        uint32_t c0 = static_cast<uint32_t>(r.x0) / t.pw, c1 = std::min(static_cast<uint32_t>(r.x1) / t.pw, t.cols - 1);
        uint32_t r0 = static_cast<uint32_t>(r.y0) / t.ph, r1 = std::min(static_cast<uint32_t>(r.y1) / t.ph, t.rows - 1);
        for (uint32_t row = r0; row <= r1; ++row)
            for (uint32_t col = c0; col <= c1; ++col) {
                uint32_t i = row * t.cols + col;
                if (t.newer[i]) continue;
                t.newer[i] = 1;
                uint32_t p = t.page(i);
                ++page_newer[p];
                for (Target* o : page_users[p]) {  // what other targets hold of this page is now out of date
                    if (o == &t) continue;
                    uint32_t j = o->index(p);
                    if (j < o->count()) { o->invalid[j] = 1; o->any_invalid = true; }
                }
            }
    }

    void retire(Target* t) {
        flush();
        for (uint32_t i = 0; i < t->count(); ++i) {
            uint32_t p = t->page(i);
            auto& u = page_users[p];
            u.erase(std::remove(u.begin(), u.end(), t), u.end());
            if (t->newer[i]) --page_newer[p];
        }
        if (r_t == t || r_z == t) end_rendering();
        drop(t->img);
        drop(t->copy);
        drop(t->stage);
        targets.erase(std::remove_if(targets.begin(), targets.end(), [&](auto& p) { return p.get() == t; }),
                      targets.end());
    }

    // Write the GPU's newer pages in [first, first + count) back to local memory (but `except`'s).
    void ensure_local(uint32_t first, uint32_t count, const Target* except = nullptr) {
        std::vector<Target*> todo;
        for (uint32_t k = 0; k < count && k < 512; ++k) {
            uint32_t p = (first + k) & 511;
            if (!page_newer[p]) continue;
            for (Target* t : page_users[p])
                if (t != except && t->newer[t->index(p)] && std::find(todo.begin(), todo.end(), t) == todo.end())
                    todo.push_back(t);
        }
        for (Target* t : todo) {
            std::vector<uint32_t> pages;
            for (uint32_t k = 0; k < count && k < 512; ++k) {
                uint32_t i = t->index((first + k) & 511);
                if (i < t->count() && t->newer[i]) pages.push_back(i);
            }
            write_back(*t, pages);
        }
    }

    void write_back(Target& t, const std::vector<uint32_t>& pages) {
        if (pages.empty()) return;
        const auto start = std::chrono::steady_clock::now();
        flush();
        end_rendering();
        const uint32_t s = scale;
        VkDeviceSize total = 0;
        for (uint32_t i : pages) {
            Rect r = t.page_rect(i);
            total += VkDeviceSize(r.x1 - r.x0 + 1) * (r.y1 - r.y0 + 1) * s * s * 4;
        }
        readback_room(total);
        barrier();
        std::vector<VkBufferImageCopy> regions;
        VkDeviceSize off = 0;
        for (uint32_t i : pages) {
            Rect r = t.page_rect(i);
            VkBufferImageCopy c{};
            c.bufferOffset = off;
            c.imageSubresource = {t.depth ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)
                                          : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT), 0, 0, 1};
            c.imageOffset = {static_cast<int32_t>(r.x0 * s), static_cast<int32_t>(r.y0 * s), 0};
            c.imageExtent = {uint32_t(r.x1 - r.x0 + 1) * s, uint32_t(r.y1 - r.y0 + 1) * s, 1};
            regions.push_back(c);
            off += VkDeviceSize(c.imageExtent.width) * c.imageExtent.height * 4;
        }
        vkCmdCopyImageToBuffer(cb(), t.img.image, VK_IMAGE_LAYOUT_GENERAL, readback.buffer,
                               static_cast<uint32_t>(regions.size()), regions.data());
        readback_barrier();
        submit(true);
        readback.invalidate(gpu, 0, total);
        const uint8_t* data = static_cast<const uint8_t*>(readback.mapped);
        ++mem.stamp;
        for (size_t n = 0; n < pages.size(); ++n) {
            Rect r = t.page_rect(pages[n]);
            const uint8_t* src = data + regions[n].bufferOffset;
            uint32_t rw = regions[n].imageExtent.width;
            for (int y = r.y0; y <= r.y1; ++y)
                for (int x = r.x0; x <= r.x1; ++x) {
                    size_t at = (size_t(uint32_t(y - r.y0) * s) * rw + uint32_t(x - r.x0) * s) * 4;
                    uint32_t v;
                    std::memcpy(&v, src + at, 4);
                    uint32_t ux = static_cast<uint32_t>(x), uy = static_cast<uint32_t>(y);
                    if (t.depth) {
                        float f;
                        std::memcpy(&f, &v, 4);
                        double z = std::nearbyint(double(f) * 4294967296.0);
                        uint32_t zi = static_cast<uint32_t>(std::clamp(z, 0.0, double(t.zmask)));
                        mem.write(t.layout, t.bp, t.fbw, ux, uy, zi, t.zmask);
                    } else if (psm_bits(t.layout) == 16) {
                        mem.write(t.layout, t.bp, t.fbw, ux, uy, narrow16(v));
                    } else {
                        mem.write(t.layout, t.bp, t.fbw, ux, uy, v);
                    }
                }
            uint32_t p = t.page(pages[n]);
            t.synced[pages[n]] = mem.stamp;
            t.newer[pages[n]] = 0;
            --page_newer[p];
        }
        ++mem.stamp;
        ++self.stats.writebacks;
        self.stats.writeback_us += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
    }

    // Bring a target up to date with what was written to local memory since it last was.
    void refresh(Target& t) {
        t.last_use = ++use_clock;
        if (t.checked == mem.stamp && !t.any_invalid && !t.fresh) return;
        ensure_local(t.bp / 32, t.count(), &t);
        std::vector<uint32_t> stale;
        for (uint32_t i = 0; i < t.count(); ++i)
            if (t.fresh || t.invalid[i] || (!t.newer[i] && mem.page_stamp[t.page(i)] > t.synced[i])) stale.push_back(i);
        if (!stale.empty()) upload(t, stale);
        t.fresh = false;
        t.any_invalid = false;
        t.checked = mem.stamp;
    }

    void upload(Target& t, const std::vector<uint32_t>& pages) {
        flush();
        end_rendering();
        if (scale > 1 && !t.depth && !t.stage.image)
            // (Sampled too, though only blitted: every Image gets a view, and a view of a transfer-only image is
            // invalid, VUID-VkImageViewCreateInfo-image-04441.)
            t.stage = new_image(t.w, t.h, kColor,
                                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        // Colour is widened by a blit from the stage; depth, and colour where there was no memory for a stage, here.
        const bool blit = scale > 1 && !t.depth && t.stage.image;
        const uint32_t s = blit ? 1 : scale;
        VkDeviceSize total = 0;
        for (uint32_t i : pages) {
            Rect r = t.page_rect(i);
            total += VkDeviceSize(r.x1 - r.x0 + 1) * (r.y1 - r.y0 + 1) * s * s * 4;
        }
        VkDeviceSize base = alloc(total), off = base;
        std::vector<VkBufferImageCopy> regions;
        std::vector<VkImageBlit> blits;
        for (uint32_t i : pages) {
            Rect r = t.page_rect(i);
            uint32_t w = uint32_t(r.x1 - r.x0 + 1), h = uint32_t(r.y1 - r.y0 + 1);
            uint8_t* dst = staging_at(off);
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    uint32_t v = mem.read(t.layout, t.bp, t.fbw, uint32_t(r.x0) + x, uint32_t(r.y0) + y);
                    if (t.depth) {
                        const float f = static_cast<float>(double(v & t.zmask) * kZScale);
                        std::memcpy(&v, &f, 4);
                    } else if (psm_bits(t.layout) == 16) {
                        v = widen16(v);
                    }
                    for (uint32_t yy = 0; yy < s; ++yy)
                        for (uint32_t xx = 0; xx < s; ++xx)
                            std::memcpy(dst + ((size_t(y * s + yy) * w * s) + x * s + xx) * 4, &v, 4);
                }
            VkBufferImageCopy c{};
            c.bufferOffset = off;
            c.imageSubresource = {t.depth ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)
                                          : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT), 0, 0, 1};
            c.imageOffset = {r.x0 * static_cast<int32_t>(s), r.y0 * static_cast<int32_t>(s), 0};
            c.imageExtent = {w * s, h * s, 1};
            regions.push_back(c);
            off += VkDeviceSize(w) * h * s * s * 4;
            if (blit) {
                VkImageBlit b{};
                b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                b.dstSubresource = b.srcSubresource;
                b.srcOffsets[0] = {r.x0, r.y0, 0};
                b.srcOffsets[1] = {r.x1 + 1, r.y1 + 1, 1};
                int32_t sc = static_cast<int32_t>(scale);
                b.dstOffsets[0] = {r.x0 * sc, r.y0 * sc, 0};
                b.dstOffsets[1] = {(r.x1 + 1) * sc, (r.y1 + 1) * sc, 1};
                blits.push_back(b);
            }
            t.synced[i] = mem.stamp;
            t.invalid[i] = 0;
        }
        barrier();
        VkImage into = blit ? t.stage.image : t.img.image;
        vkCmdCopyBufferToImage(cb(), slots[cur].staging.buffer, into, VK_IMAGE_LAYOUT_GENERAL,
                               static_cast<uint32_t>(regions.size()), regions.data());
        if (!blits.empty()) {
            barrier();
            vkCmdBlitImage(cb(), t.stage.image, VK_IMAGE_LAYOUT_GENERAL, t.img.image, VK_IMAGE_LAYOUT_GENERAL,
                           static_cast<uint32_t>(blits.size()), blits.data(), VK_FILTER_NEAREST);
        }
        barrier();
        ++mem.stamp;
        ++self.stats.target_uploads;
    }

    // The target at `bp`, made if there is none; null: no memory for it at this resolution (lower_scale, then again).
    Target* get_target(uint32_t bp, uint32_t fbw, uint32_t psm, bool depth, uint32_t need_h) {
        uint32_t layout = layout_of(psm);
        fbw = std::max<uint32_t>(fbw, 1);
        for (auto& tp : targets) {
            Target& t = *tp;
            if (t.bp != bp || t.fbw != fbw || t.layout != layout || t.depth != depth) continue;
            if (t.h >= need_h) {
                if (depth) t.zmask = psm == PSMZ32 ? 0xFFFFFFFFu : psm == PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
                refresh(t);
                return &t;
            }
            ensure_local(t.bp / 32, t.count());  // grows: rebuilt from local memory below
            retire(&t);
            break;
        }
        if (targets.size() >= kMaxTargets) {
            Target* lru = targets.front().get();
            for (auto& t : targets)
                if (t->last_use < lru->last_use) lru = t.get();
            ensure_local(lru->bp / 32, lru->count());
            retire(lru);
        }
        auto t = std::make_unique<Target>();
        t->layout = layout;
        t->bp = bp;
        t->fbw = fbw;
        t->depth = depth;
        t->pw = 64;
        t->ph = psm_bits(layout) == 16 ? 64 : 32;
        t->cols = fbw;
        t->w = fbw * 64;
        t->rows = (std::min<uint32_t>(std::max<uint32_t>(need_h, 1), 2048) + t->ph - 1) / t->ph;
        t->h = t->rows * t->ph;
        t->zmask = psm == PSMZ32 ? 0xFFFFFFFFu : psm == PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
        t->synced.assign(t->count(), 0);
        t->newer.assign(t->count(), 0);
        t->invalid.assign(t->count(), 0);
        t->img = new_image(t->w * scale, t->h * scale, depth ? kDepth : kColor,
                           depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_DST_BIT
                                 : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (!t->img.image) return nullptr;
        Target* raw = t.get();
        for (uint32_t i = 0; i < raw->count(); ++i) page_users[raw->page(i)].push_back(raw);
        targets.push_back(std::move(t));
        refresh(*raw);
        return raw;
    }

    void rescale(unsigned s) {
        flush();
        ensure_local(0, 512);
        while (!targets.empty()) retire(targets.back().get());
        scale = s;
    }

    // ---- Textures -------------------------------------------------------------------------------------------

    // (A bind without a view: no memory for the texture, or for the copy a draw from its own target needs.)
    TexBind texture(const Gs::DrawCall& c, const RendererOptions& o, Target* draw_t, bool fst) {
        uint64_t tex0 = c.tex0;
        uint32_t tbp = bits(tex0, 0, 14), tbw = bits(tex0, 14, 6), psm = bits(tex0, 20, 6);
        uint32_t tw = bits(tex0, 26, 4), th = bits(tex0, 30, 4);
        uint32_t cpsm = bits(tex0, 51, 4), csa = bits(tex0, 56, 5);
        if (!psm_valid(psm)) qilin::rt::fatal("GS: texture in pixel format 0x%02x", psm);
        if (tw > 10 || th > 10) qilin::rt::fatal("GS: texture size 2^%u x 2^%u", tw, th);
        TexBind b;

        // A render target read as a texture: sampled where it is, at its scale.
        if ((psm == PSMCT32 || psm == PSMCT24 || psm == PSMCT16 || psm == PSMCT16S) && (tbp & 31) == 0 && tbw) {
            for (auto& tp : targets) {
                Target& t = *tp;
                if (t.depth || t.layout != layout_of(psm) || t.fbw != tbw) continue;
                uint32_t off = t.index(tbp / 32);
                if (off >= t.count()) continue;
                refresh(t);
                t.looked = blanks;
                b.kind = psm == PSMCT32 ? 1 : psm == PSMCT24 ? 2 : 3;
                b.scale = static_cast<int>(scale);
                b.ox = static_cast<int>((off % t.cols) * t.pw);
                b.oy = static_cast<int>((off / t.cols) * t.ph);
                b.feedback = &t == draw_t;
                if (b.feedback) {
                    if (!t.copy.image)  // (none: no memory for it, and no view below)
                        t.copy = new_image(t.img.width, t.img.height, kColor,
                                           VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
                    b.view = t.copy.view;
                } else {
                    b.view = t.img.view;
                }
                b.hw = dummy.view;
                return b;
            }
        }

        bool indexed = psm_bits(psm) <= 8;
        uint64_t key = tex0 & ((uint64_t(1) << 34) - 1);
        if (indexed) key |= (tex0 & (uint64_t(0x3FF) << 51));
        uint64_t texa = (psm_bits(psm) <= 24 && psm_bits(psm) != 8 && psm_bits(psm) != 4) || (indexed && cpsm != PSMCT32)
                            ? (c.texa & 0xFF000080FFull) : 0;
        uint64_t cg = 0;
        if (indexed) {
            if (c.clut_gen != clut_hashed_gen) {
                clut_hashed_gen = c.clut_gen;
                clut_hash = hash_words(c.clut, 256, 0x434C5554);
            }
            cg = clut_hash;
        }
        uint32_t w = 1u << tw, h = 1u << th;
        uint32_t pw, ph;
        bool wide;
        page_geometry(psm, pw, ph, wide);
        uint32_t ppr = wide ? std::max<uint32_t>(1, tbw >> 1) : std::max<uint32_t>(1, tbw);
        uint32_t rows = (h + ph - 1) / ph, cols = (w + pw - 1) / pw;
        uint32_t page_first = tbp / 32;
        uint32_t page_count = std::min<uint32_t>(512, (rows - 1) * ppr + std::max(cols, ppr) + 1);
        ensure_local(page_first, page_count);

        // The pages' contents, hashed once a lookup needs them (written since a texture was built: often the same
        // bytes uploaded again). Each page is hashed once per write.
        bool hashed = false;
        uint64_t data = 0;
        const auto data_hash = [&] {
            if (!hashed) {
                hashed = true;
                data = 0;
                for (uint32_t p = 0; p < page_count; ++p) {
                    const uint32_t pg = (page_first + p) & 511;
                    if (page_hash_stamp[pg] != mem.page_stamp[pg] || page_hash_stamp[pg] == 0) {
                        page_hash[pg] = hash_words(mem.words() + size_t(pg) * 2048, 2048, pg);
                        page_hash_stamp[pg] = mem.page_stamp[pg];
                    }
                    data = (data ^ page_hash[pg]) * 0x9E3779B97F4A7C15ull + p;
                }
            }
            return data;
        };
        const uint64_t ikey = tex_index_key(key, texa, cg);
        const auto candidates = tex_index.equal_range(ikey);
        // A texture decoded before from the same registers and the same bytes: the one whose pages weren't written
        // since, or else (games stream their textures through the same few addresses every frame) one with the same
        // contents. Older contents stay cached under their hash until they're the least recently used.
        Tex* hit = nullptr;
        Tex* redo = nullptr;  // an entry to decode again (texture packs' dumping turned on: decoded to be saved)
        for (auto it = candidates.first; it != candidates.second; ++it) {
            Tex* t = it->second;
            if (t->key != key || t->texa != texa || t->clut != cg) continue;
            if (t->redo) { redo = t; continue; }
            bool valid = true;
            for (uint32_t p = 0; p < t->page_count && valid; ++p)
                valid = mem.page_stamp[(t->page_first + p) & 511] <= t->built;
            if (valid) { hit = t; break; }
        }
        if (!hit)
            for (auto it = candidates.first; it != candidates.second; ++it) {
                Tex* t = it->second;
                if (t->key == key && t->texa == texa && t->clut == cg && t->page_first == page_first &&
                    t->page_count == page_count && !t->redo && t->data == data_hash()) {
                    t->built = mem.stamp;  // these bytes again
                    ++mem.stamp;
                    ++self.stats.tex_reused;
                    hit = t;
                    break;
                }
            }
        if (!hit) {
            Tex* slot = redo;
            for (auto& t : textures)
                if (!slot && t->key == ~uint64_t(0)) { slot = t.get(); break; }
            if (!slot && textures.size() >= kMaxTextures) {
                auto lru = std::min_element(textures.begin(), textures.end(),
                                            [](auto& a, auto& z) { return a->last_use < z->last_use; });
                slot = lru->get();
            }
            if (!slot) {
                textures.push_back(std::make_unique<Tex>());
                slot = textures.back().get();
            }
            Tex& t = *slot;
            tex_kept = &t;  // (free_spares leaves it alone)
            if (t.img.image && (t.w != w || t.h != h)) drop(t.img);
            drop(t.rep);  // (another texture's replacement, or this one's again from the packs)
            t.pack.clear();
            t.pack_gen = 0;
            t.redo = false;
            unindex(t);  // (a slot in use: out of the index under its old registers)
            t.key = ~uint64_t(0);
            if (!t.img.image) t.img = new_image(w, h, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 1, true);
            if (!t.img.image) return b;
            tex_index.emplace(ikey, &t);
            t.key = key;
            t.texa = texa;
            t.clut = cg;
            t.data = data_hash();
            t.w = w;
            t.h = h;
            t.page_first = page_first;
            t.page_count = page_count;
            t.built = mem.stamp;
            ++mem.stamp;
            flush();
            end_rendering();
            VkDeviceSize off = alloc(VkDeviceSize(w) * h * 4);
            uint8_t* dst = staging_at(off);
            uint32_t ta0 = bits(c.texa, 0, 8), ta1 = bits(c.texa, 32, 8);
            bool aem = bits(c.texa, 15, 1);
            const uint16_t* clut = c.clut;
            auto lut = [&](uint32_t i) -> uint32_t {
                if (cpsm == PSMCT32) {
                    uint32_t idx = psm_bits(psm) == 4 ? (csa * 16 + i) & 255 : i;
                    return clut[idx] | uint32_t(clut[256 + idx]) << 16;
                }
                return expand16(clut[(csa * 16 + i) & 511], ta0, ta1, aem);
            };
            // The commonest formats read straight from the words (mem.read's own addressing, without its dispatch); the
            // palettes expanded once.
            const uint32_t* mw = mem.words();
            bool done = false;
            uint32_t amax = 0;  // (the texels' largest alpha, for the blending's choice of path)
            // A block's width of texels at a time: the block's address once, each texel's place in it from a table.
            auto by_blocks = [&](auto&& address, auto&& texel) {
                const InnerTable& tab = inner_table(psm);
                for (uint32_t y = 0; y < h; ++y) {
                    const uint32_t yy = y & 2047, row = yy & (tab.h - 1);
                    for (uint32_t x = 0; x < w;) {
                        const uint32_t xx = x & 2047, in = xx & (tab.w - 1), span = std::min(w - x, tab.w - in);
                        const uint32_t base = address(xx, yy) - tab.at[row][in];
                        for (uint32_t j = 0; j < span; ++j) {
                            const uint32_t v = texel(base + tab.at[row][in + j]);
                            amax = std::max(amax, v >> 24);
                            std::memcpy(dst + (size_t(y) * w + x + j) * 4, &v, 4);
                        }
                        x += span;
                    }
                }
            };
            if (psm == PSMT8 || psm == PSMT4) {
                uint32_t pal[256];
                const uint32_t entries = psm == PSMT8 ? 256u : 16u;
                for (uint32_t i = 0; i < entries; ++i) pal[i] = lut(i);
                if (psm == PSMT8)
                    by_blocks([&](uint32_t x, uint32_t y) { return addr8(tbp, tbw, x, y); },
                         [&](uint32_t a) { return pal[(mw[a >> 2] >> ((a & 3) * 8)) & 255]; });
                else
                    by_blocks([&](uint32_t x, uint32_t y) { return addr4(tbp, tbw, x, y); },
                         [&](uint32_t a) { return pal[(mw[a >> 3] >> ((a & 7) * 4)) & 15]; });
                done = true;
            } else if (psm == PSMCT32) {
                by_blocks([&](uint32_t x, uint32_t y) { return addr32(tbp, tbw, x, y); }, [&](uint32_t a) { return mw[a]; });
                done = true;
            }
            for (uint32_t y = 0; y < h && !done; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    uint32_t p = mem.read(psm, tbp, tbw, x & 2047, y & 2047), v;
                    switch (psm) {
                    case PSMCT32: case PSMZ32: v = p; break;
                    case PSMCT24: case PSMZ24: v = p | ((aem && p == 0) ? 0 : ta0) << 24; break;
                    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: v = expand16(p, ta0, ta1, aem); break;
                    default: v = lut(p); break;
                    }
                    amax = std::max(amax, v >> 24);
                    std::memcpy(dst + (size_t(y) * w + x) * 4, &v, 4);
                }
            t.max_alpha = amax;
            if (packs_on()) {
                t.pack = pack_name_of(psm, tbp, tbw, w, h, cpsm, csa, c.clut);
                if (packs->want_dump(t.pack)) {
                    // Saved as a PNG's alpha (0x80, the GS's 1.0, as 255); a replacement's is halved back (upload_rep).
                    std::vector<uint32_t> rgba(size_t(w) * h);
                    std::memcpy(rgba.data(), dst, rgba.size() * 4);
                    for (uint32_t& v : rgba) v = (v & 0xFFFFFFu) | std::min<uint32_t>(255, (v >> 24) * 2) << 24;
                    packs->dump(t.pack, w, h, std::move(rgba));
                }
            }
            VkBufferImageCopy r{};
            r.bufferOffset = off;
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageExtent = {w, h, 1};
            barrier();
            vkCmdCopyBufferToImage(cb(), slots[cur].staging.buffer, t.img.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
            barrier();
            ++self.stats.tex_uploads;
            hit = &t;
        }
        hit->last_use = ++use_clock;
        tex_kept = hit;
        b.view = hit->img.view;
        b.hw = hit->img.view;
        b.max_alpha = static_cast<int>(hit->max_alpha);
        uint32_t wms = bits(c.clamp, 0, 2), wmt = bits(c.clamp, 2, 2);
        bool lin = o.bilinear && bits(c.tex1, 5, 1) && mmin_linear(c.tex1);
        b.use_hw = o.anisotropy > 1 && !fst && lin && wms < 2 && wmt < 2;
        // A texture pack's replacement: drawn by the hardware sampler (at its own size, every level, REPEAT/CLAMP; a
        // region-clamped or -repeated texture keeps the game's own).
        if (packs_on() && wms < 2 && wmt < 2) {
            Tex& ht = *hit;
            if (ht.pack.empty()) ht.pack = pack_name_of(psm, tbp, tbw, w, h, cpsm, csa, c.clut);
            if (ht.pack_gen != packs->generation()) {
                drop(ht.rep);
                ht.pack_gen = packs->generation();
            }
            if (!ht.rep.image && packs->has(ht.pack))
                if (const PackImage* r = packs->replacement(ht.pack, true)) upload_rep(ht, *r);
            if (ht.rep.image) {
                b.hw = ht.rep.view;
                b.use_hw = true;
                b.max_alpha = static_cast<int>(ht.rep_max_alpha);
            }
        }
        return b;
    }

    // ---- Texture packs (texture_packs.hpp) -----------------------------------------------------------------

    bool packs_on() const { return packs && packs->active(); }

    // The name a texture is known by in a pack: its size and a hash of its texels as the game stored them (indices for
    // a CLUT format; not where they are in local memory), its format and its CLUT's entries.
    std::string pack_name_of(uint32_t psm, uint32_t tbp, uint32_t tbw, uint32_t w, uint32_t h, uint32_t cpsm,
                             uint32_t csa, const uint16_t* clut) const {
        std::vector<uint32_t> raw(size_t(w) * h);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) raw[size_t(y) * w + x] = mem.read(psm, tbp, tbw, x & 2047, y & 2047);
        const uint64_t texels = hash_words(raw.data(), raw.size(), 0x5041434B);
        uint64_t entries = 0;
        if (psm_bits(psm) <= 8) {
            const uint32_t n = psm_bits(psm) == 4 ? 16u : 256u;
            std::vector<uint32_t> e(n);
            for (uint32_t i = 0; i < n; ++i) {
                if (cpsm == PSMCT32) {
                    const uint32_t idx = n == 16 ? (csa * 16 + i) & 255 : i;
                    e[i] = clut[idx] | uint32_t(clut[256 + idx]) << 16;
                } else {
                    e[i] = clut[(csa * 16 + i) & 511];
                }
            }
            entries = hash_words(e.data(), n, cpsm);
        }
        return pack_name(w, h, pack_key(texels, psm, entries));
    }

    // A replacement read: its image made with every level, the PNG's alpha (255) back to the GS's (0x80).
    void upload_rep(Tex& t, const PackImage& r) {
        const uint32_t levels = std::max<uint32_t>(r.levels, 1);
        size_t total = 0;
        for (uint32_t l = 0; l < levels; ++l) total += size_t(std::max(r.width >> l, 1u)) * std::max(r.height >> l, 1u);
        if (!r.width || !r.height || r.pixels.size() < total) return;
        // Where there is no memory for all of it: without its largest levels (half the size, a quarter), else the game's
        // own texture stays.
        uint32_t first = 0;
        size_t skipped = 0;
        for (;; ++first) {
            const uint32_t w = std::max(r.width >> first, 1u), h = std::max(r.height >> first, 1u);
            t.rep = new_image(w, h, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, levels - first, true);
            if (t.rep.image) break;
            if (!std::exchange(short_said, true))
                qilin::rt::log("GS (Vulkan): graphics memory is short: texture packs' pictures are drawn smaller, or left out");
            if (first == 2 || first + 1 >= levels) return;
            skipped += size_t(w) * h;
        }
        total -= skipped;
        const VkDeviceSize off = alloc(VkDeviceSize(total) * 4);
        uint8_t* dst = staging_at(off);
        uint32_t amax = 0;
        for (size_t i = 0; i < total; ++i) {
            const uint32_t from = r.pixels[skipped + i], a = ((from >> 24) + 1) / 2, v = (from & 0xFFFFFFu) | a << 24;
            amax = std::max(amax, a);
            std::memcpy(dst + i * 4, &v, 4);
        }
        std::vector<VkBufferImageCopy> regions;
        VkDeviceSize at = off;
        for (uint32_t l = first; l < levels; ++l) {
            VkBufferImageCopy c{};
            c.bufferOffset = at;
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l - first, 0, 1};
            c.imageExtent = {std::max(r.width >> l, 1u), std::max(r.height >> l, 1u), 1};
            regions.push_back(c);
            at += VkDeviceSize(c.imageExtent.width) * c.imageExtent.height * 4;
        }
        barrier();
        vkCmdCopyBufferToImage(cb(), slots[cur].staging.buffer, t.rep.image, VK_IMAGE_LAYOUT_GENERAL,
                               static_cast<uint32_t>(regions.size()), regions.data());
        barrier();
        t.rep_max_alpha = amax;
        ++self.stats.tex_uploads;
    }

    // Once a picture (the renderer's thread): the packs' changes taken up; replacements read since become usable.
    void update_packs() {
        if (!packs) return;
        if (!packs_limit_set) {
            packs->set_device_limit(gpu.properties.limits.maxImageDimension2D);
            packs_limit_set = true;
        }
        if (!packs->update()) return;
        // The folders changed (or Reload): every replacement looked up again, and with dumping on every texture
        // decoded again at its next use, so that the ones already cached are saved too.
        for (auto& t : textures) {
            drop(t->rep);
            t->pack_gen = 0;
            if (packs->dumping()) t->redo = true;
        }
    }

    // ---- Drawing --------------------------------------------------------------------------------------------

    void flush() {
        if (verts.empty()) return;
        std::vector<GpuVertex> v;
        v.swap(verts);
        BatchKey k = batch;
        Rect a = area;
        area = Rect{};
        VkDeviceSize vb = alloc(v.size() * sizeof(GpuVertex));
        std::memcpy(staging_at(vb), v.data(), v.size() * sizeof(GpuVertex));
        VkBuffer vbuf = slots[cur].staging.buffer;
        if (k.copy) {
            end_rendering();
            barrier();
            const uint32_t s = scale;
            VkImageCopy c{};
            c.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            c.dstSubresource = c.srcSubresource;
            if (k.copy == 2) {
                c.extent = {k.t->img.width, k.t->img.height, 1};
            } else {
                c.srcOffset = {a.x0 * static_cast<int32_t>(s), a.y0 * static_cast<int32_t>(s), 0};
                c.dstOffset = c.srcOffset;
                c.extent = {uint32_t(a.x1 - a.x0 + 1) * s, uint32_t(a.y1 - a.y0 + 1) * s, 1};
            }
            vkCmdCopyImage(cb(), k.t->img.image, VK_IMAGE_LAYOUT_GENERAL, k.t->copy.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
            ++self.stats.copies;
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &prim_dsl;
        VkDescriptorSet set;
        ai.descriptorPool = slots[cur].dpool;
        if (vkAllocateDescriptorSets(gpu.device, &ai, &set) != VK_SUCCESS) {
            // The pool is full: the vertices go into the next slot's staging with the set.
            submit(false);
            vb = alloc(v.size() * sizeof(GpuVertex));
            std::memcpy(staging_at(vb), v.data(), v.size() * sizeof(GpuVertex));
            vbuf = slots[cur].staging.buffer;
            ai.descriptorPool = slots[cur].dpool;
            check(vkAllocateDescriptorSets(gpu.device, &ai, &set), "vkAllocateDescriptorSets");
        }
        VkDescriptorImageInfo ii[3] = {{nearest, k.tex, VK_IMAGE_LAYOUT_GENERAL},
                                       {k.hw_sampler, k.hw, VK_IMAGE_LAYOUT_GENERAL},
                                       {nearest, k.dst, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet wr[3] = {};
        for (uint32_t i = 0; i < 3; ++i) {
            wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wr[i].dstSet = set;
            wr[i].dstBinding = i;
            wr[i].descriptorCount = 1;
            wr[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            wr[i].pImageInfo = &ii[i];
        }
        vkUpdateDescriptorSets(gpu.device, 3, wr, 0, nullptr);
        const uint64_t passes_before = self.stats.passes;
        begin_rendering(k.t, k.z);
        if (first_sprite.is && self.stats.passes != passes_before) {
            GsVk::Stats& st = self.stats;
            ++st.wide_first, st.wide_whole += first_sprite.whole;
            st.wide_edges = first_sprite.edges, st.wide_scissor = first_sprite.scissor;
            st.wide_targets = {k.t->w, k.t->h, k.z ? k.z->w : 0, k.z ? k.z->h : 0};
        }
        VkCommandBuffer c = cb();
        VkViewport vp{0, 0, float(k.t->img.width), float(k.t->img.height), 0.0f, 1.0f};
        vkCmdSetViewport(c, 0, 1, &vp);
        vkCmdSetScissor(c, 0, 1, &k.scissor);
        float bc[4] = {k.blend_const, k.blend_const, k.blend_const, k.blend_const};
        vkCmdSetBlendConstants(c, bc);
        vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, prim_layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(c, prim_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push),
                           &k.push);
        vkCmdBindVertexBuffers(c, 0, 1, &vbuf, &vb);
        for (VkPipeline p : k.pass) {
            if (!p) continue;
            vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
            vkCmdDraw(c, static_cast<uint32_t>(v.size()), 1, 0, 0);
            ++self.stats.draws;
        }
        ++self.stats.batches;
    }

    // One primitive; short of graphics memory, again at a lower resolution until it fits.
    void draw(const Gs::DrawCall& c, const RendererOptions& o) {
        while (!try_draw(c, o)) lower_scale();
    }

    // False: no memory for an image the draw needs. Nothing of it was drawn or marked then.
    bool try_draw(const Gs::DrawCall& c, const RendererOptions& o) {
        if (o.resolution) set_scale(std::min(o.resolution, 4u));
        if (o.anisotropy != hw_aniso) {
            flush();
            make_hw_samplers(o.anisotropy);
        }
        const uint64_t attr = c.attr;
        const unsigned type = c.prim & 7;
        const bool iip = bits(attr, 3, 1), tme = bits(attr, 4, 1), fge = bits(attr, 5, 1), abe = bits(attr, 6, 1),
                   fst = bits(attr, 8, 1);
        const uint32_t fbp = bits(c.frame, 0, 9) * 32, fbw = bits(c.frame, 16, 6), fpsm = bits(c.frame, 24, 6);
        const uint32_t fbmsk = bits(c.frame, 32, 32);
        if (!psm_valid(fpsm) || psm_bits(fpsm) < 16) qilin::rt::fatal("GS: frame buffer in pixel format 0x%02x", fpsm);
        const uint32_t zbp = bits(c.zbuf, 0, 9) * 32, zpsm = bits(c.zbuf, 24, 4) | 0x30;
        const bool zmsk = bits(c.zbuf, 32, 1);
        if (!psm_valid(zpsm)) qilin::rt::fatal("GS: Z buffer in pixel format 0x%02x", zpsm);
        const uint32_t zmax = zpsm == PSMZ32 ? 0xFFFFFFFFu : zpsm == PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
        const bool ate = bits(c.test, 0, 1), date = bits(c.test, 14, 1), datm = bits(c.test, 15, 1),
                   zte = bits(c.test, 16, 1);
        const uint32_t atst = bits(c.test, 1, 3), aref = bits(c.test, 4, 8), afail = bits(c.test, 12, 2),
                       ztst = bits(c.test, 17, 2);
        if (zte && ztst == 0) return true;
        const uint32_t sa = bits(c.alpha, 0, 2), sb = bits(c.alpha, 2, 2), sc = bits(c.alpha, 4, 2),
                       sd = bits(c.alpha, 6, 2), fix = bits(c.alpha, 32, 8);
        const int scx0 = static_cast<int>(bits(c.scissor, 0, 11)), scx1 = static_cast<int>(bits(c.scissor, 16, 11));
        const int scy0 = static_cast<int>(bits(c.scissor, 32, 11)), scy1 = static_cast<int>(bits(c.scissor, 48, 11));
        if (scx0 > scx1 || scy0 > scy1) return true;
        const unsigned fbits = psm_bits(fpsm);
        const bool colclamp = c.colclamp & 1, pabe = c.pabe & 1, fba = c.fba & 1;
        const bool dthe = (c.dthe & 1) && o.dither && fbits == 16;

        // Alpha test passes: {ATMODE, Z write, colour write mask}.
        uint32_t base_mask = fbits == 24 ? 0x7u : 0xFu;
        bool fbmsk_shader = false;
        if (fbits == 16) {
            fbmsk_shader = fbmsk != 0;
        } else {
            for (unsigned i = 0; i < 4; ++i) {
                uint32_t m = (fbmsk >> (i * 8)) & 255;
                if (m == 255) base_mask &= ~(1u << i);
                else if (m) fbmsk_shader = true;
            }
        }
        struct Pass {
            int atmode;
            bool zwrite;
            uint32_t mask;
        } passes[2] = {{0, !zmsk, base_mask}, {-1, false, 0}};
        if (ate && atst != 1) {
            if (atst == 0) {
                switch (afail) {
                case 0: return true;
                case 1: passes[0] = {0, false, base_mask}; break;
                case 2: passes[0] = {0, !zmsk, 0}; break;
                default: passes[0] = {0, false, base_mask & 7u}; break;
                }
            } else {
                passes[0].atmode = 1;
                if (afail == 1) passes[1] = {2, false, base_mask};
                else if (afail == 2) passes[1] = {2, !zmsk, 0};
                else if (afail == 3) passes[1] = {2, false, base_mask & 7u};
            }
        }

        // Targets: the Z buffer is as tall as the frame's.
        const bool need_z = (zte && ztst >= 2) || passes[0].zwrite || passes[1].zwrite;
        Target* t = get_target(fbp, fbw, fpsm, false, static_cast<uint32_t>(scy1) + 1);
        if (!t) return false;
        Target* z = need_z ? get_target(zbp, fbw, zpsm, true, t->h) : nullptr;
        if (need_z && !z) return false;
        if (z) refresh(*t);  // a Z target's write-back may have touched the frame's pages
        t->last_use = ++use_clock;

        TexBind tb;
        if (tme) tb = texture(c, o, t, fst);
        if (tme && !tb.view) return false;

        // Blending: fixed-function where Vulkan's equation expresses it, otherwise in the shader.
        bool accurate = (date && fbits != 24) || fbmsk_shader;
        VkBlendFactor sf = VK_BLEND_FACTOR_ONE, df = VK_BLEND_FACTOR_ZERO;
        VkBlendOp op = VK_BLEND_OP_ADD;
        bool fixed_blend = false, dual = false;
        float blend_const = 0;
        if (abe) {
            // Out = Cs * (cs0 + cs1 f) + Cd * (cd0 + cd1 f), f = C / 128.
            int cs0 = sd == 0, cs1 = int(sa == 0) - int(sb == 0), cd0 = sd == 1, cd1 = int(sa == 1) - int(sb == 1);
            bool uses_f = cs1 || cd1;
            // f: FIX/128 as the blend constant, or As/128 as the shader's second output (dual-source blending). As
            // above 0x80 (up to 2.0: a glow's Cs*2 + Cd) can't be a fixed-point blend factor, which is clamped to 1;
            // where As is the vertices' own (no texture, or TCC 0), a draw with one above 0x80 goes to the shader.
            // With the texture's alpha (TCC 1) As is TFX's: At * Af >> 7 (modulate), At (decal, highlight2) or At + Af
            // (highlight), from the decoded texels' largest alpha (a glow texture's 0xFF made the blend Cs + Cd
            // instead of 2 Cs + Cd). A render target's alpha isn't known: taken as at most 0x80.
            bool as_over_one = false;
            if (sc == 0) {
                uint32_t va = 0;
                for (unsigned i = 0; i < c.count && i < 3; ++i) va = std::max<uint32_t>(va, c.v[i].a);
                if (!tme || !bits(c.tex0, 34, 1)) {
                    as_over_one = va > 0x80;
                } else if (tb.max_alpha >= 0) {
                    const uint32_t ta = static_cast<uint32_t>(tb.max_alpha), tfx = bits(c.tex0, 35, 2);
                    as_over_one = (tfx == 0 ? (va * ta) >> 7 : tfx == 2 ? ta + va : ta) > 0x80;
                }
            }
            dual = uses_f && sc == 0 && prim_frag_dual && !as_over_one;
            const VkBlendFactor kf = dual ? VK_BLEND_FACTOR_SRC1_ALPHA : VK_BLEND_FACTOR_CONSTANT_COLOR;
            const VkBlendFactor kf1 = dual ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
            auto factor = [kf, kf1](int c0, int c1, VkBlendFactor& f, int& sign) {
                sign = 1;
                if (c0 == 0 && c1 == 0) { f = VK_BLEND_FACTOR_ZERO; return true; }
                if (c0 == 1 && c1 == 0) { f = VK_BLEND_FACTOR_ONE; return true; }
                if (c0 == 0 && c1 == 1) { f = kf; return true; }
                if (c0 == 1 && c1 == -1) { f = kf1; return true; }
                if (c0 == 0 && c1 == -1) { f = kf; sign = -1; return true; }
                return false;
            };
            int ss = 1, sdg = 1;
            bool ok = fbits != 16 && colclamp && !pabe && !dthe && (!uses_f || (sc == 2 && fix <= 128) || dual) &&
                      factor(cs0, cs1, sf, ss) && factor(cd0, cd1, df, sdg) && !(ss < 0 && sdg < 0);
            if (ok) {
                op = ss < 0 ? VK_BLEND_OP_REVERSE_SUBTRACT : sdg < 0 ? VK_BLEND_OP_SUBTRACT : VK_BLEND_OP_ADD;
                fixed_blend = !(sf == VK_BLEND_FACTOR_ONE && df == VK_BLEND_FACTOR_ZERO && op == VK_BLEND_OP_ADD);
                blend_const = float(fix) / 128.0f;
            } else {
                accurate = true;
            }
        }
        if (accurate) fixed_blend = false;
        if (!fixed_blend) dual = false;
        if (accurate && !t->copy.image)
            t->copy = new_image(t->img.width, t->img.height, kColor,
                                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (accurate && !t->copy.image) return false;

        // Vertices.
        GpuVertex gv[6];
        unsigned n = 0;
        VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        auto put = [&](const Gs::Vertex& v, float x, float y, const Gs::Vertex& colour, float s, float tt, float q) {
            GpuVertex& g = gv[n++];
            g.x = x;
            g.y = y;
            g.z = static_cast<float>(double(std::min(v.z, zmax)) * kZScale);
            g.rgba[0] = colour.r; g.rgba[1] = colour.g; g.rgba[2] = colour.b; g.rgba[3] = colour.a;
            g.s = s; g.t = tt; g.q = q;
            g.fog = float(v.f);
        };
        auto stq = [&](const Gs::Vertex& v, float& s, float& tt, float& q) {
            if (fst) { s = float(v.u) / 16.0f; tt = float(v.v) / 16.0f; q = 1.0f; }
            else { s = v.s; tt = v.t; q = v.q; }
        };
        auto px = [](int32_t x) { return float(x) / 16.0f; };
        Rect box;
        switch (type) {
        case 0: {
            const Gs::Vertex& v = c.v[0];
            float s, tt, q;
            stq(v, s, tt, q);
            int x = (v.x + 8) >> 4, y = (v.y + 8) >> 4;
            put(v, float(x), float(y), v, s, tt, q);
            topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
            box = {x, y, x, y};
            break;
        }
        case 1: case 2: {
            // A Vulkan line is one scaled pixel wide and steps by its own rule; a GS line is one GS pixel wide, the
            // pixel nearest it in each column or row. Drawn as a band one GS pixel wide around the line along its
            // minor axis, from the first pixel to the last, which the GS leaves out: two triangles. The band is moved
            // by a 64th of a pixel so that no sample falls on an edge (where Vulkan's rule would pick the other
            // pixel). A GS pixel is sampled at its corner, x.0 (prim.vert).
            const Gs::Vertex &v0 = c.v[0], &v1 = c.v[1];
            const float x0 = float((v0.x + 8) >> 4), y0 = float((v0.y + 8) >> 4);
            const float x1 = float((v1.x + 8) >> 4), y1 = float((v1.y + 8) >> 4);
            const float dx = x1 - x0, dy = y1 - y0;
            const bool x_major = std::abs(dx) >= std::abs(dy);
            const float major = std::max(std::abs(dx), std::abs(dy));
            if (major == 0) return true;  // (no pixel)
            constexpr float kNudge = 1.0f / 64;
            const float back = (-0.5f + kNudge) / major;  // along the line: the first pixel's half before it
            const float ax = x0 + dx * back, ay = y0 + dy * back, bx = x1 + dx * back, by = y1 + dy * back;
            // Across it: a half rounded away from the first pixel, as the software renderer's lround does.
            const float nudge = (x_major ? dy : dx) < 0 ? -kNudge : kNudge;
            const float lo = -0.5f + nudge, hi = 0.5f + nudge;
            const float mx = x_major ? 0.0f : 1.0f, my = x_major ? 1.0f : 0.0f;
            float s0, t0, q0, s1, t1, q1;
            stq(v0, s0, t0, q0);
            stq(v1, s1, t1, q1);
            const Gs::Vertex& c0 = iip ? v0 : v1;
            put(v0, ax + mx * lo, ay + my * lo, c0, s0, t0, q0);
            put(v1, bx + mx * lo, by + my * lo, v1, s1, t1, q1);
            put(v0, ax + mx * hi, ay + my * hi, c0, s0, t0, q0);
            put(v1, bx + mx * lo, by + my * lo, v1, s1, t1, q1);
            put(v1, bx + mx * hi, by + my * hi, v1, s1, t1, q1);
            put(v0, ax + mx * hi, ay + my * hi, c0, s0, t0, q0);
            break;
        }
        case 3: case 4: case 5: {
            for (int i = 0; i < 3; ++i) {
                const Gs::Vertex& v = c.v[i];
                float s, tt, q;
                stq(v, s, tt, q);
                put(v, px(v.x), px(v.y), iip ? v : c.v[2], s, tt, q);
            }
            break;
        }
        default: {  // sprite
            const Gs::Vertex &v0 = c.v[0], &v1 = c.v[1];
            const int32_t x0 = v0.x, x1 = v1.x;
            float s0, t0, q0, s1, t1, q1;
            stq(v0, s0, t0, q0);
            stq(v1, s1, t1, q1);
            float q = fst ? 1.0f : v1.q;
            put(v1, px(x0), px(v0.y), v1, s0, t0, q);
            put(v1, px(x1), px(v0.y), v1, s1, t0, q);
            put(v1, px(x0), px(v1.y), v1, s0, t1, q);
            put(v1, px(x1), px(v0.y), v1, s1, t0, q);
            put(v1, px(x1), px(v1.y), v1, s1, t1, q);
            put(v1, px(x0), px(v1.y), v1, s0, t1, q);
            break;
        }
        }
        if (type != 0) {
            float lx = gv[0].x, hx = gv[0].x, ly = gv[0].y, hy = gv[0].y;
            for (unsigned i = 1; i < n; ++i) {
                lx = std::min(lx, gv[i].x); hx = std::max(hx, gv[i].x);
                ly = std::min(ly, gv[i].y); hy = std::max(hy, gv[i].y);
            }
            box = {static_cast<int>(std::floor(lx)), static_cast<int>(std::floor(ly)), static_cast<int>(std::ceil(hx)),
                   static_cast<int>(std::ceil(hy))};
        }
        box.x0 = std::max(box.x0, scx0); box.y0 = std::max(box.y0, scy0);
        box.x1 = std::min({box.x1, scx1, static_cast<int>(t->w) - 1});
        box.y1 = std::min({box.y1, scy1, static_cast<int>(t->h) - 1});
        if (box.empty()) return true;

        // The variant.
        std::array<int32_t, 33> pk{};
        pk[0] = tme; pk[1] = static_cast<int32_t>(bits(c.tex0, 35, 2)); pk[2] = static_cast<int32_t>(bits(c.tex0, 34, 1));
        pk[3] = fge; pk[4] = static_cast<int32_t>(atst); pk[6] = accurate;
        pk[7] = static_cast<int32_t>(sa); pk[8] = static_cast<int32_t>(sb); pk[9] = static_cast<int32_t>(sc);
        pk[10] = static_cast<int32_t>(sd);
        pk[11] = colclamp; pk[12] = static_cast<int32_t>(fbits); pk[13] = (date && fbits != 24) ? (datm ? 2 : 1) : 0;
        pk[14] = fba; pk[15] = pabe; pk[16] = dthe; pk[17] = fst; pk[18] = tme ? tb.kind : 0;
        pk[19] = tme && tb.use_hw; pk[20] = abe && accurate; pk[21] = fbmsk_shader;
        pk[22] = type == 0;
        pk[23] = topo;
        pk[24] = z != nullptr;
        pk[25] = !z ? VK_COMPARE_OP_ALWAYS : !zte || ztst == 1 ? VK_COMPARE_OP_ALWAYS
                 : ztst == 2 ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_GREATER;
        pk[27] = fixed_blend;
        pk[28] = fixed_blend ? sf : VK_BLEND_FACTOR_ONE;
        pk[29] = fixed_blend ? df : VK_BLEND_FACTOR_ZERO;
        pk[30] = fixed_blend ? op : VK_BLEND_OP_ADD;
        pk[32] = dual;

        BatchKey k;
        std::memset(&k, 0, sizeof k);
        k.t = t;
        k.z = z;
        for (int i = 0; i < 2; ++i) {
            const Pass& p = passes[i];
            if (p.atmode < 0 || (!p.mask && !(p.zwrite && z))) continue;
            pk[5] = p.atmode;
            pk[26] = z && p.zwrite;
            pk[31] = static_cast<int32_t>(p.mask);
            k.pass[i] = pipeline(pk);
        }
        if (!k.pass[0] && !k.pass[1]) return true;
        k.tex = tme ? tb.view : dummy.view;
        k.hw = tme && tb.use_hw ? tb.hw : dummy.view;
        k.hw_sampler = hw[(bits(c.clamp, 0, 2) == 1 ? 1 : 0) | (bits(c.clamp, 2, 2) == 1 ? 2 : 0)];
        k.dst = accurate ? t->copy.view : dummy.view;
        k.copy = (tme && tb.feedback) ? 2 : accurate ? 1 : 0;
        const int s = static_cast<int>(scale);
        k.scissor.offset = {scx0 * s, scy0 * s};
        k.scissor.extent = {static_cast<uint32_t>((std::min(scx1 + 1, static_cast<int>(t->w)) - scx0) * s),
                            static_cast<uint32_t>((std::min(scy1 + 1, static_cast<int>(t->h)) - scy0) * s)};
        k.blend_const = blend_const;
        Push& pu = k.push;
        pu.target[0] = float(t->img.width);
        pu.target[1] = float(t->img.height);
        pu.scale = float(scale);
        int kk = static_cast<int>(bits(c.tex1, 32, 12));
        if (kk & 0x800) kk -= 0x1000;
        pu.k = float(kk) / 16.0f;
        if (tme) {
            pu.tex[0] = 1 << bits(c.tex0, 26, 4);
            pu.tex[1] = 1 << bits(c.tex0, 30, 4);
            pu.tex[2] = static_cast<int32_t>(bits(c.clamp, 0, 2) | bits(c.clamp, 2, 2) << 2 |
                                             (o.bilinear && bits(c.tex1, 5, 1)) << 4 |
                                             uint32_t(o.bilinear && mmin_linear(c.tex1)) << 5 | bits(c.tex1, 0, 1) << 6 |
                                             bits(c.tex1, 19, 2) << 8);
            pu.tex[3] = tb.ox | tb.oy << 16;
            pu.region[0] = static_cast<int32_t>(bits(c.clamp, 4, 10));
            pu.region[1] = static_cast<int32_t>(bits(c.clamp, 14, 10));
            pu.region[2] = static_cast<int32_t>(bits(c.clamp, 24, 10));
            pu.region[3] = static_cast<int32_t>(bits(c.clamp, 34, 10));
        }
        pu.misc[0] = static_cast<int32_t>(aref);
        pu.misc[1] = static_cast<int32_t>(fix);
        pu.misc[2] = static_cast<int32_t>(c.fogcol & 0xFFFFFF);
        pu.misc[3] = static_cast<int32_t>(bits(c.texa, 0, 8) | bits(c.texa, 32, 8) << 8 | bits(c.texa, 15, 1) << 16);
        pu.misc2[0] = static_cast<int32_t>(fbmsk);
        uint32_t dw[2] = {};
        for (uint32_t y = 0; y < 4; ++y)
            for (uint32_t x = 0; x < 4; ++x) {
                uint32_t i = y * 4 + x;
                dw[i / 8] |= bits(c.dimx, y * 16 + x * 4, 3) << ((i % 8) * 4);
            }
        pu.misc2[1] = static_cast<int32_t>(dw[0]);
        pu.misc2[2] = static_cast<int32_t>(dw[1]);
        pu.misc2[3] = static_cast<int32_t>((c.scanmsk & 3) | uint64_t(tme ? tb.scale : 1) << 8);

        // Batch: the same state, and (when the shader reads the target) no pixel drawn twice in one batch.
        // (An alpha test's second pass, the failing pixels, is drawn after the whole batch's first: two overlapping
        // primitives in one batch would leave the earlier one's failing pixels over the later one's passing ones.)
        const bool two_pass = k.pass[1] != VK_NULL_HANDLE;
        if (!verts.empty() &&
            (std::memcmp(&k, &batch, sizeof k) != 0 || ((k.copy == 1 || two_pass) && area.overlaps(box))))
            flush();
        if (verts.empty()) {
            batch = k;
            // For the stats: whether the batch's first primitive could stand for the pass's load.
            first_sprite = {};
            if (const Gs::Vertex &v0 = c.v[0], &v1 = c.v[1]; type == 6) {
                first_sprite.edges = {std::min(v0.x, v1.x), std::min(v0.y, v1.y), std::max(v0.x, v1.x), std::max(v0.y, v1.y)};
                first_sprite.scissor = {scx0, scy0, scx1, scy1};
                const int32_t w = static_cast<int32_t>(t->w), h = static_cast<int32_t>(t->h), step = 16 / s;  // (a scaled pixel, in 1/16)
                first_sprite.is = first_sprite.edges[0] <= 16 && first_sprite.edges[2] >= (w - 1) * 16;
                first_sprite.whole = first_sprite.edges[0] <= 0 && first_sprite.edges[1] <= 0 && first_sprite.edges[2] > w * 16 - step &&
                                     first_sprite.edges[3] > h * 16 - step &&
                                     scx0 == 0 && scy0 == 0 && scx1 >= w - 1 && scy1 >= h - 1 && !k.copy && !fixed_blend && !two_pass &&
                                     passes[0].atmode == 0 && passes[0].mask == 0xFu && (!z || (passes[0].zwrite && pk[25] == VK_COMPARE_OP_ALWAYS));
            }
        }
        verts.insert(verts.end(), gv, gv + n);
        area.unite(box);
        if (accurate) ++self.stats.accurate_draws;
        if (passes[0].mask || passes[1].mask) mark_newer(*t, box), t->drawn = blanks;
        if (z && (passes[0].zwrite || passes[1].zwrite)) mark_newer(*z, box), z->drawn = blanks;
        return true;
    }

    // ---- Display --------------------------------------------------------------------------------------------

    bool vsync(const Gs::DisplayRegs& r, const RendererOptions& o, uint32_t window_h) {
        flush();
        update_packs();
        while (!try_vsync(r, o, window_h)) lower_scale();
        keep_still();
        ++blanks;
        return true;
    }

    // A picture the game drew once and goes on showing (a title, a loading or still screen), or reading from, is on
    // the graphics card alone, and would be gone with a lost device until the game draws it again, if it does. Once
    // nothing has been drawn into it for a second it is written to local memory, where the next renderer finds it:
    // one a blank, once each, so that this costs a moving picture nothing. Depth isn't seen, and not kept.
    void keep_still() {
        constexpr uint64_t kStill = 60;
        for (auto& tp : targets) {
            Target& t = *tp;
            if (t.depth || blanks - t.drawn < kStill || t.looked + kStill < blanks) continue;
            std::vector<uint32_t> pages;
            for (uint32_t i = 0; i < t.count(); ++i)
                if (t.newer[i]) pages.push_back(i);
            if (pages.empty()) continue;
            write_back(t, pages);
            ++self.stats.stills;
            return;
        }
    }

    // False: no memory for the picture at this resolution (or for what is read from local memory).
    bool try_vsync(const Gs::DisplayRegs& r, const RendererOptions& o, uint32_t window_h) {
        bool en[2] = {bits(r.pmode, 0, 1) != 0, bits(r.pmode, 1, 1) != 0};
        bool field_mode = bits(r.smode2, 0, 1) && bits(r.smode2, 1, 1);
        struct Circ {
            uint32_t fbp, fbw, psm, dbx, dby, w, h;
        } c[2];
        uint32_t w = 0, h = 0;
        for (int i = 0; i < 2; ++i) {
            uint64_t fb = r.dispfb[i], d = r.display[i];
            uint32_t magh = bits(d, 23, 4) + 1, magv = bits(d, 27, 2) + 1, dh = bits(d, 44, 11) + 1;
            c[i] = {bits(fb, 0, 9) * 32, bits(fb, 9, 6), bits(fb, 15, 5), bits(fb, 32, 11), bits(fb, 43, 11),
                    (bits(d, 32, 12) + 1) / magh, dh / magv};
            if (field_mode) c[i].h /= 2;
            if (en[i]) { w = std::max(w, c[i].w); h = std::max(h, c[i].h); }
        }
        // Both circuits off (PMODE EN1 = EN2 = 0: a game blanking the screen): a black picture at the last one's size,
        // instead of the last picture left on screen. compose.frag gives black with neither enabled.
        if (!en[0] && !en[1]) w = shown_w, h = shown_h;
        if (!w || !h) return true;
        shown_w = w, shown_h = h;
        unsigned want = o.resolution ? std::min(o.resolution, 4u)
                                     : std::clamp<unsigned>(window_h ? (window_h + h / 2) / h : 1, 1, 4);
        set_scale(want);

        VkImageView src[2] = {dummy.view, dummy.view};
        ComposePush cp{};
        for (int i = 0; i < 2; ++i) {
            const Circ& k = c[i];
            int32_t* cc = i ? cp.c2 : cp.c1;
            cc[2] = static_cast<int32_t>(k.w);
            cc[3] = static_cast<int32_t>(k.h);
            cp.scale[i] = 1;
            if (!en[i]) continue;
            if (k.psm != PSMCT32 && k.psm != PSMCT24 && k.psm != PSMCT16 && k.psm != PSMCT16S)
                qilin::rt::fatal("GS: display circuit reads pixel format 0x%02x", k.psm);
            if (k.psm == PSMCT24) cp.mode[0] |= 16 << i;
            Target* hit = nullptr;
            for (auto& tp : targets)
                if (!tp->depth && tp->bp == k.fbp && tp->fbw == std::max<uint32_t>(k.fbw, 1) &&
                    tp->layout == layout_of(k.psm) && k.dbx + k.w <= tp->w && k.dby + k.h <= tp->h)
                    hit = tp.get();
            if (hit) {
                refresh(*hit);
                hit->looked = blanks;
                src[i] = hit->img.view;
                cc[0] = static_cast<int32_t>(k.dbx);
                cc[1] = static_cast<int32_t>(k.dby);
                cp.scale[i] = static_cast<int32_t>(scale);
                continue;
            }
            // Not drawn on the GPU: read from local memory.
            uint32_t rows = k.dby + k.h;
            uint32_t ph = psm_bits(k.psm) == 16 ? 64 : 32, ppr = std::max<uint32_t>(k.fbw, 1);
            ensure_local(k.fbp / 32, std::min<uint32_t>(512, ((rows + ph - 1) / ph) * ppr + 1));
            Image& im = display_src[i];
            if (im.image && (im.width != k.w || im.height != k.h)) drop(im);
            if (!im.image) im = new_image(k.w, k.h, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            if (!im.image) return false;
            flush();
            end_rendering();
            VkDeviceSize off = alloc(VkDeviceSize(k.w) * k.h * 4);
            uint8_t* dst = staging_at(off);
            for (uint32_t y = 0; y < k.h; ++y)
                for (uint32_t x = 0; x < k.w; ++x) {
                    uint32_t v = mem.read(k.psm, k.fbp, k.fbw, (k.dbx + x) & 2047, (k.dby + y) & 2047);
                    if (psm_bits(k.psm) == 16) v = widen16(v);
                    std::memcpy(dst + (size_t(y) * k.w + x) * 4, &v, 4);
                }
            VkBufferImageCopy bc{};
            bc.bufferOffset = off;
            bc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            bc.imageExtent = {k.w, k.h, 1};
            barrier();
            vkCmdCopyBufferToImage(cb(), slots[cur].staging.buffer, im.image, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
            src[i] = im.view;
        }
        cp.mode[0] |= (en[0] ? 1 : 0) | (en[1] ? 2 : 0) | static_cast<int32_t>(bits(r.pmode, 5, 1) << 2) |
                      static_cast<int32_t>(bits(r.pmode, 7, 1) << 3);
        cp.mode[1] = static_cast<int32_t>(bits(r.pmode, 8, 8));
        cp.mode[2] = static_cast<int32_t>(r.bgcolor & 0xFFFFFF);
        cp.mode[3] = static_cast<int32_t>(scale);

        out_idx ^= 1;
        Image& im = out[out_idx];
        const uint32_t ow = w * scale, oh = h * scale;
        if (im.image && (im.width != ow || im.height != oh)) {
            if (self.on_picture_dropped) self.on_picture_dropped();
            drop(im);
            out_presented[out_idx] = false;
        }
        if (!im.image) {
            im = new_image(ow, oh, kColor, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                               VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 1, false, false);
            out_presented[out_idx] = false;
            if (!im.image) {
                out_idx ^= 1;  // (the picture shown last stays the one it was)
                return false;
            }
        }
        end_rendering();
        qilin::host::transition(cb(), im.image,
                                out_presented[out_idx] ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                                VK_IMAGE_LAYOUT_GENERAL);
        barrier();
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = slots[cur].dpool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &comp_dsl;
        VkDescriptorSet set;
        if (vkAllocateDescriptorSets(gpu.device, &ai, &set) != VK_SUCCESS) {
            // The frame's draws used the slot's pool up: what is recorded goes now (in order, so the picture's
            // sources are ready before it), and the set comes from the next slot's.
            submit(false);
            ai.descriptorPool = slots[cur].dpool;
            check(vkAllocateDescriptorSets(gpu.device, &ai, &set), "vkAllocateDescriptorSets (the display)");
        }
        VkDescriptorImageInfo ii[2] = {{nearest, src[0], VK_IMAGE_LAYOUT_GENERAL},
                                       {nearest, src[1], VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet wr[2] = {};
        for (uint32_t i = 0; i < 2; ++i) {
            wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wr[i].dstSet = set;
            wr[i].dstBinding = i;
            wr[i].descriptorCount = 1;
            wr[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            wr[i].pImageInfo = &ii[i];
        }
        vkUpdateDescriptorSets(gpu.device, 2, wr, 0, nullptr);
        VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca.imageView = im.view;
        ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
        ri.renderArea.extent = {ow, oh};
        VkCommandBuffer b = cb();
        vkCmdBeginRendering(b, &ri);
        VkViewport vp{0, 0, float(ow), float(oh), 0, 1};
        VkRect2D sc{{0, 0}, {ow, oh}};
        vkCmdSetViewport(b, 0, 1, &vp);
        vkCmdSetScissor(b, 0, 1, &sc);
        vkCmdBindPipeline(b, VK_PIPELINE_BIND_POINT_GRAPHICS, comp_pipe);
        vkCmdBindDescriptorSets(b, VK_PIPELINE_BIND_POINT_GRAPHICS, comp_layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(b, comp_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof cp, &cp);
        vkCmdDraw(b, 3, 1, 0, 0);
        vkCmdEndRendering(b);
        qilin::host::transition(b, im.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        out_presented[out_idx] = true;
        submit(false);
        if (self.on_present) {
            Picture p;
            p.image = im.image;
            p.view = im.view;
            p.width = ow;
            p.height = oh;
            p.aspect = r.aspect;
            p.lines = h;
            self.on_present(p);
        }
        return true;
    }

    std::vector<uint8_t> read_picture(uint32_t& w, uint32_t& h) {
        Image& im = out[out_idx];
        w = im.width;
        h = im.height;
        std::vector<uint8_t> px;
        if (!im.image || !out_presented[out_idx]) { w = h = 0; return px; }
        flush();
        end_rendering();
        const VkDeviceSize bytes = VkDeviceSize(w) * h * 4;
        if (readback.size < bytes) {
            readback.destroy(gpu);
            readback = Buffer::try_readback(gpu, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            if (!readback.mapped) {  // (no memory for a copy just now: the picture is left out, the game goes on)
                w = h = 0;
                return px;
            }
        }
        VkBufferImageCopy c{};
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageExtent = {w, h, 1};
        barrier();
        vkCmdCopyImageToBuffer(cb(), im.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &c);
        readback_barrier();
        submit(true);
        readback.invalidate(gpu, 0, bytes);
        const uint8_t* src = static_cast<const uint8_t*>(readback.mapped);
        px.assign(src, src + size_t(w) * h * 4);
        return px;
    }
};

GsVk::GsVk(Gpu& gpu, LocalMemory& mem, std::optional<std::filesystem::path> pipeline_file)
    : d_(std::make_unique<Impl>(gpu, mem, *this,
                                pipeline_file ? std::move(*pipeline_file) : qilin::host::user_folder() / "pipelines.bin")) {
    d_->init();
}
template <class Work>
void GsVk::work(const Work& w) {
    if (lost()) return;
    const bool before = qilin::host::throw_lost(true);
    const char* call = nullptr;
    try {
        w();
    } catch (const qilin::host::DeviceLost& device) {
        call = device.call;
    }
    qilin::host::throw_lost(before);
    if (call) lost_.store(call, std::memory_order_release);
}
std::string GsVk::only_on_card() const {
    std::string all;
    for (const auto& t : d_->targets) {
        const auto pages = std::count(t->newer.begin(), t->newer.end(), uint8_t{1});
        if (!pages) continue;
        char line[160];
        std::snprintf(line, sizeof line, "%s%s at page %u, %ux%u: %u of %u pages, drawn %llu and used %llu blanks ago", all.empty() ? "" : "; ",
                      t->depth ? "depth" : "picture", t->bp / 32, t->w, t->h, static_cast<unsigned>(pages), t->count(),
                      static_cast<unsigned long long>(d_->blanks - t->drawn), static_cast<unsigned long long>(d_->blanks - t->looked));
        all += line;
    }
    return all.empty() ? "nothing" : all;
}
size_t GsVk::pipelines_loaded() const { return d_->pipeline_cache->loaded(); }
VkPipelineCache GsVk::pipeline_cache() const { return d_->pipeline_cache->handle(); }
void GsVk::save_pipelines_soon() {
    if (d_->pipeline_file.empty()) return;
    d_->saves_posted = true;  // (the renderer's end waits for it)
    qilin::host::file_writer().post([d = d_.get()] { d->save_pipelines(); });
}
GsVk::~GsVk() { d_->destroy(); }

void GsVk::draw(const Gs::DrawCall& call, const RendererOptions& options) {
    work([&] { d_->draw(call, options); });
}
void GsVk::sync_local(uint32_t first_page, uint32_t count) {
    work([&] { d_->ensure_local(first_page, count); });
}
bool GsVk::vsync(const Gs::DisplayRegs& regs, const RendererOptions& options) {
    work([&] { d_->vsync(regs, options, window_height_); });
    return true;  // (lost: the last picture stays)
}
unsigned GsVk::scale() const { return d_->scale; }
void GsVk::set_texture_packs(TexturePacks* packs) { d_->packs = packs; }
void GsVk::release_unused() {
    work([&] {
        d_->flush();  // (what is queued draws with them)
        d_->tex_kept = nullptr;
        d_->free_spares();
        if (d_->packs) d_->packs->let_go();
    });
}
void GsVk::finish() {
    work([&] {
        d_->flush();
        d_->submit(true);
    });
}
std::vector<uint8_t> GsVk::read_picture(uint32_t& width, uint32_t& height) {
    std::vector<uint8_t> picture;
    width = height = 0;
    work([&] { picture = d_->read_picture(width, height); });
    return picture;
}

}  // namespace tokyobus
