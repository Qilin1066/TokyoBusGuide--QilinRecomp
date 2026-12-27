// What is done to the picture before it's shown through its look
// (display.cpp): SMAA 1x anti-aliasing at the picture's own size, then AMD
// FSR 1 up to the size it's shown at (EASU scales, RCAS sharpens). Both are
// off unless the settings ask (Picture::smaa, Picture::fsr); nothing is made
// until one is first used. A picture shown again unchanged (the same view,
// size and nonzero revision: a paused game under the menu) keeps what was
// done to it: only the passes whose inputs changed run again.
//
// The shaders are src/smaa/smaa.glsl and src/fsr/fsr.comp over the authors' own
// sources (MIT: host/THIRD_PARTY.md), compiled ahead into smaa_spirv.inc and
// fsr_spirv.inc (tools/smaa_spirv.sh, tools/fsr_spirv.sh).
#pragma once

#include <cstdint>
#include <span>

#include "qilin/host/vulkan.hpp"

namespace qilin::host {

class Post {
public:
    void create(const Gpu& gpu);
    void destroy();
    // FSR's passes are compute shaders: not on a device whose queue has none.
    bool fsr_available() const { return compute_; }
    // The driver's cache the effects' pipelines are made through (null: none), so a later run needn't compile them.
    void set_pipeline_cache(VkPipelineCache cache) { cache_ = cache; }
    // An effect that has been off for a while (30 pictures) still holds its images: release() gives their memory
    // back. With nothing of ours in flight on the GPU.
    bool wants_release() const { return (smaa_images_[0].image && smaa_idle_ >= 30) || (fsr_images_[0].image && fsr_idle_ >= 30); }
    void release();
    bool fsr_upscales(uint32_t w, uint32_t h, uint32_t out_w, uint32_t out_h) const;

    struct Result {
        VkImageView view;         // what the look samples
        uint32_t width, height;   // its size
        bool fsr;                 // scaled up by FSR (sample it smoothly: it's at the size it's shown at)
        bool reads_source;        // record() reads the source (it must be in SHADER_READ_ONLY_OPTIMAL then)
        bool smaa_pass, easu_pass, rcas_pass;  // what record() runs (stats)
    };
    // With nothing of ours in flight on the GPU: what the next record() will
    // do to `source` (a view of a `w` x `h` picture), and the view and size
    // the look then samples. `fsr`: up to `out_w` x `out_h` (where the device
    // can). `revision`: nonzero names the source's contents; shown again with
    // the same view, size and revision, the passes already done aren't done
    // again. 0: always done.
    Result prepare(VkImageView source, uint64_t revision, uint32_t w, uint32_t h, bool smaa, bool fsr, uint32_t out_w,
                   uint32_t out_h, float sharpness);
    // The passes prepare() chose, into `cmd`: the source in
    // SHADER_READ_ONLY_OPTIMAL layout if they read it; the results are left
    // in it.
    void record(VkCommandBuffer cmd);

private:
    void make_shared();
    void make_smaa();
    void make_fsr();
    struct Refused {
        uint32_t w = 0, h = 0;  // the size its images were refused at, or 0
    };
    bool resize(std::span<Image> images, const char* effect, Refused& refused, uint32_t w, uint32_t h, VkImageUsageFlags usage);

    const Gpu* gpu_ = nullptr;
    bool compute_ = false;
    VkPipelineCache cache_ = VK_NULL_HANDLE;
    unsigned smaa_idle_ = 0, fsr_idle_ = 0;  // the pictures since each was last asked for
    VkSampler linear_ = VK_NULL_HANDLE, nearest_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    // SMAA: edges, blending weights, the result.
    VkDescriptorSetLayout smaa_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout smaa_layout_ = VK_NULL_HANDLE;
    VkPipeline smaa_pipelines_[3] = {};
    VkDescriptorSet smaa_sets_[3] = {};
    Image smaa_images_[3];
    Image area_, search_;  // its lookup tables
    Buffer tables_;        // until they're uploaded (the first record)
    bool tables_uploaded_ = false;
    // FSR: EASU's output, RCAS's.
    VkDescriptorSetLayout fsr_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout fsr_layout_ = VK_NULL_HANDLE;
    VkPipeline fsr_pipelines_[2] = {};
    VkDescriptorSet fsr_sets_[2] = {};
    Image fsr_images_[2];
    Refused smaa_refused_, fsr_refused_;
    // What the images hold: the source they were made from, and whether each
    // result is still that source's (FSR's: of SMAA's result or not, at what sharpness).
    VkImageView source_ = VK_NULL_HANDLE;
    uint64_t revision_ = 0;
    uint32_t w_ = 0, h_ = 0;
    bool smaa_done_ = false, fsr_done_ = false, fsr_after_smaa_ = false;
    float rcas_sharpness_ = -1.0f;
    // The next record().
    bool run_smaa_ = false, run_easu_ = false, run_rcas_ = false;
    float sharpness_ = 0.8f;
};

}  // namespace qilin::host
