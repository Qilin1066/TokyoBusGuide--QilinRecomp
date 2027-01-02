// The GS drawn with Vulkan 1.3 (docs/gs.md, "Vulkan renderer"): the GPU path behind Gs::renderer.
//
// Render targets live on the GPU, cached by (FBP, FBW, layout) and scaled 1x-4x; textures are decoded from local
// memory (CLUTs included) and cached by F's page write stamps; a texture that is a render target is sampled from
// the target itself. Local memory is brought up to date (GPU -> local write-back) only for the pages the GS is about
// to read or partly overwrite (Gs calls sync_local: local->host and local->local transfers, host uploads, CLUT
// loads). The display circuits are merged on the GPU and handed to host::Display::present_image through on_present.
//
// The software path (gs_draw.cpp) is the reference: the tests (gs_vk_test) draw the same scenes both ways.
//
// Runtime code: no std::format.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "gs.hpp"
#include "qilin/host/vulkan.hpp"

namespace tokyobus {

class TexturePacks;

class GsVk final : public GsRenderer {
public:
    // `gpu`: the display's (host::Display::gpu()), or a headless one. `mem`: the GS's local memory.
    // `pipeline_file`: where the pipelines made are kept between runs (Vulkan's pipeline cache, host::PipelineCache:
    // read now, written by a thread of its own 2 s after the last new pipeline, and when this goes); by default
    // pipelines.bin in the game's data folder (qilin::host::user_folder(): tokyobus1 and tokyobus2 each their own);
    // an empty path: none kept.
    GsVk(qilin::host::Gpu& gpu, gs::LocalMemory& mem, std::optional<std::filesystem::path> pipeline_file = std::nullopt);
    ~GsVk() override;
    GsVk(const GsVk&) = delete;
    GsVk& operator=(const GsVk&) = delete;

    void draw(const Gs::DrawCall& call, const RendererOptions& options) override;
    void sync_local(uint32_t first_page, uint32_t count) override;
    bool vsync(const Gs::DisplayRegs& regs, const RendererOptions& options) override;
    // The graphics device was lost (the driver stopped or reset the GPU) in one of the calls above or below: each
    // then does nothing. The renderer is only good to be destroyed, before its device is (main.cpp's draw_again).
    // lost_call: the Vulkan call that said so, null while there is none. Any thread.
    bool lost() const override { return lost_call() != nullptr; }
    const char* lost_call() const { return lost_.load(std::memory_order_acquire); }
    // What only the graphics card holds just now, for the log: each picture drawn there and not in local memory, and
    // when it was last drawn (a picture drawn anew every frame comes back by itself after a lost device).
    std::string only_on_card() const;

    // The composed picture: in TRANSFER_SRC_OPTIMAL layout, sampled usage, its work already submitted (what
    // host::Display::present_image takes). Valid until the next vsync but one.
    struct Picture {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        uint32_t width = 0, height = 0;
        float aspect = 4.0f / 3.0f;
        uint32_t lines = 0;
    };
    std::function<void(const Picture&)> on_present;
    // Called before a picture image on_present handed out is destroyed (the output's size changed: the render
    // resolution): a caller that presents the pictures on another thread stops using the older ones before it returns.
    std::function<void()> on_picture_dropped;
    // The display's queue lock (host::Display::set_queue_lock), if it has one: held around each submit.
    std::mutex* queue_lock = nullptr;
    // For RendererOptions::resolution 0: the window's height in pixels.
    void set_window_height(uint32_t height) { window_height_ = height; }
    unsigned scale() const;
    // The render resolution the picture was lowered to for want of graphics memory since the last call; 0: it wasn't.
    // Any thread.
    unsigned take_lowered() { return lowered_.exchange(0, std::memory_order_relaxed); }
    // Texture packs (texture_packs.hpp; null: none): each texture decoded is named by its contents, saved to the
    // dump folder when dumping, and drawn from its replacement once that has been read. The packs are updated at
    // each vsync, on the thread that draws (theirs: "the renderer's thread"); configure()/reload() from any thread.
    void set_texture_packs(TexturePacks* packs);

    // What can be made again given back to the system: the textures, the texture packs' replacements, the targets' upload
    // stages. The next draws make them again. On the thread that draws, or under its lock.
    void release_unused();

    // Submit everything and wait for it (tests, shutdown).
    void finish();
    // Every page the GPU holds newer than local memory, written back (tests compare local memory).
    void write_back_all() { sync_local(0, 512); }
    // The last picture composed, as RGBA8 (screenshots, captures, tests); empty before there is one, and where the card
    // has no memory for the copy just now.
    std::vector<uint8_t> read_picture(uint32_t& width, uint32_t& height);

    struct Stats {
        uint64_t batches = 0, draws = 0, accurate_draws = 0, copies = 0, target_uploads = 0, writebacks = 0,
                 tex_uploads = 0, tex_reused = 0, pipelines = 0;
        // Microseconds spent making those pipelines (on the GS's thread: each one is a stall), and the longest one.
        uint64_t pipeline_us = 0, pipeline_worst_us = 0;
        // Of those, the still pictures' (a target drawn once and shown on: Impl::keep_still).
        uint64_t stills = 0;
        // Microseconds the write-backs took, the GPU's wait and the CPU's copy into local memory.
        uint64_t writeback_us = 0;
        // The passes into the GS's targets, and the pixels of theirs loaded (as many are stored): colour and depth.
        uint64_t passes = 0, color_pixels = 0, depth_pixels = 0;
        // Those whose first primitive is a sprite as wide as the target, and those of them where it writes every pixel
        // of colour and depth, whatever was there: they needn't load anything. The last such sprite: its edges in 1/16
        // pixels and the scissor's in pixels (x0, y0, x1, y1), the colour and depth targets' sizes.
        uint64_t wide_first = 0, wide_whole = 0;
        std::array<int32_t, 4> wide_edges{}, wide_scissor{};
        std::array<uint32_t, 4> wide_targets{};
    } stats;
    // The bytes of the pipeline cache given back from the file at the start (0: none: a first run, another GPU or
    // driver, a damaged file).
    size_t pipelines_loaded() const;
    // The cache those are made through, for what else draws with this device (the display's effects, the menu), so that
    // theirs are kept too. Gone with the renderer.
    VkPipelineCache pipeline_cache() const;
    // Written on the file writer's thread, if it grew: for when the game stands still (the menu open), so that play
    // isn't disturbed. Else it is written when the renderer goes.
    void save_pipelines_soon();
    // How long the GS's thread has waited for the graphics card, in microseconds, since the renderer was made. Any thread.
    uint64_t card_wait_us() const { return card_wait_us_.load(std::memory_order_relaxed); }
    // And how long it made shader pipelines.
    uint64_t pipelines_us() const { return pipelines_us_.load(std::memory_order_relaxed); }

    struct Impl;

private:
    std::unique_ptr<Impl> d_;
    uint32_t window_height_ = 0;
    std::atomic<unsigned> lowered_{0};
    template <class Work>
    void work(const Work& w);  // `w`, unless the device is lost, which it may find
    std::atomic<const char*> lost_{nullptr};
    std::atomic<uint64_t> card_wait_us_{0}, pipelines_us_{0};
};

}  // namespace tokyobus
