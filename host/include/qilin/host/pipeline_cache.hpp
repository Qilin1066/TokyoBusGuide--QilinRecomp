// Vulkan's pipeline cache, kept in a file between runs (Toy Commander's renderer's, made a host helper).
//
// The file is a header of ours, then the driver's data. The header names the device and driver that wrote it (vendor,
// device, driver version, pipelineCacheUUID) and the data's length and hash: one another device or driver wrote, or a
// damaged one, is not given to the driver (drivers check their own header too, but not every driver checks it well).
// It is read when the cache is made and merged in (vkMergePipelineCaches). It is written by a thread of its own, below
// the threads that pace frames. After a short burst, writes are delayed; continuous pipeline creation gets periodic
// writes. Pending pipelines are also written when the cache goes. A failed write stays pending and is retried.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include "qilin/host/vulkan.hpp"

namespace qilin::host {

namespace pipeline_cache {
// The header's size: what a file holds before the driver's data.
inline constexpr size_t kHeaderBytes = 56;
inline constexpr size_t kMaxPayloadBytes = 256u << 20;
// The file's bytes for the driver's `data` on device `p`.
std::string file_bytes(const VkPhysicalDeviceProperties& p, std::span<const uint8_t> data);
// The driver's data in a file's bytes, if its header names device `p` and its driver and the data is whole; empty
// otherwise.
std::span<const uint8_t> payload(const VkPhysicalDeviceProperties& p, std::span<const uint8_t> file);
// The file to use for device `p`: `file`, or where the header there names another card (`magic`: what its
// format starts with, then a version, the vendor and the device), one beside it named for this card,
// "pipelines-10de-2684.bin". Two cards in one computer else threw each other's away at every change, and
// the first start's stutter came back. The same card's other driver writes over its own.
std::filesystem::path own_file(const VkPhysicalDeviceProperties& p, const std::filesystem::path& file, std::string_view magic);
}  // namespace pipeline_cache

class PipelineCache {
public:
    // A cache on `gpu`'s device, with what `file` holds for it merged in. `file` empty: nothing kept (no thread).
    PipelineCache(const Gpu& gpu, std::filesystem::path file, std::chrono::milliseconds delay = std::chrono::seconds(2));
    // Stops the thread, writes what is pending, destroys the cache (before the device goes).
    ~PipelineCache();
    PipelineCache(const PipelineCache&) = delete;
    PipelineCache& operator=(const PipelineCache&) = delete;

    // What vkCreate*Pipelines takes.
    VkPipelineCache handle() const { return cache_; }
    // The bytes of the driver's data given back from the file (0: none, or another device's, or damaged).
    size_t loaded() const { return loaded_; }
    const std::filesystem::path& file() const { return file_; }

    // After new pipelines were made (any thread; cheap).
    void created();
    // Written now on the calling thread, if anything is pending. False if the write failed: it stays pending (the
    // thread tries again `delay` later).
    bool save();
    // Files written so far (tests).
    uint64_t saves() const;

private:
    void save_loop();
    bool save(bool only_due);
    bool write();

    const Gpu& gpu_;
    VkPipelineCache cache_ = VK_NULL_HANDLE;
    std::filesystem::path file_;
    std::chrono::milliseconds delay_;
    size_t loaded_ = 0;
    std::thread saver_;
    mutable std::mutex mutex_;  // pending work, schedule, and count
    std::mutex file_mutex_;     // one write at a time
    std::condition_variable wake_;
    bool wanted_ = false, quit_ = false;
    std::chrono::steady_clock::time_point due_{}, latest_{}, retry_after_{};
    uint64_t saves_ = 0;
};

}  // namespace qilin::host
