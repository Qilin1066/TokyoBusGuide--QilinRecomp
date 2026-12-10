// Vulkan's pipeline cache kept in a file (pipeline_cache.hpp).
#include "qilin/host/pipeline_cache.hpp"

#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>
#include <vector>

#include "qilin/host/cache_file.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#else
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace qilin::host {

namespace pipeline_cache {

namespace {

// The header: the magic, our version, the device's vendor, device and driver version, its pipelineCacheUUID, then the
// data's length and FNV-1a hash. Written field by field (native byte order: the same machine reads it back).
constexpr char kMagic[8] = {'Q', 'H', 'P', 'C', 'A', 'C', 'H', 'E'};
constexpr uint32_t kVersion = 1;

uint64_t fnv1a(std::span<const uint8_t> data) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const uint8_t b : data) h = (h ^ b) * 0x100000001b3ull;
    return h;
}

std::array<uint8_t, kHeaderBytes> header(const VkPhysicalDeviceProperties& p, std::span<const uint8_t> data) {
    std::array<uint8_t, kHeaderBytes> h{};
    size_t at = 0;
    const auto put = [&](const void* v, size_t n) {
        std::memcpy(h.data() + at, v, n);
        at += n;
    };
    const uint64_t bytes = data.size(), hash = fnv1a(data);
    put(kMagic, sizeof kMagic);
    put(&kVersion, 4);
    put(&p.vendorID, 4);
    put(&p.deviceID, 4);
    put(&p.driverVersion, 4);
    put(p.pipelineCacheUUID, VK_UUID_SIZE);
    put(&bytes, 8);
    put(&hash, 8);
    return h;
}
static_assert(sizeof kMagic + 4 * 4 + VK_UUID_SIZE + 8 + 8 == kHeaderBytes);

}  // namespace

std::string file_bytes(const VkPhysicalDeviceProperties& p, std::span<const uint8_t> data) {
    const auto h = header(p, data);
    std::string out;
    out.reserve(kHeaderBytes + data.size());
    out.append(reinterpret_cast<const char*>(h.data()), h.size());
    if (!data.empty()) out.append(reinterpret_cast<const char*>(data.data()), data.size());
    return out;
}

std::span<const uint8_t> payload(const VkPhysicalDeviceProperties& p, std::span<const uint8_t> file) {
    if (file.size() <= kHeaderBytes) return {};
    const std::span<const uint8_t> data = file.subspan(kHeaderBytes);
    const auto want = header(p, data);
    if (std::memcmp(file.data(), want.data(), kHeaderBytes) != 0) return {};
    return data;
}

}  // namespace pipeline_cache

namespace {

// The calling thread below the ones that pace frames: what it does only has to be done eventually. Best effort.
void lower_this_thread() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#else
    (void)setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);  // (per thread on Linux)
#endif
}

}  // namespace

PipelineCache::PipelineCache(const Gpu& gpu, std::filesystem::path file, std::chrono::milliseconds delay)
    : gpu_(gpu), file_(std::move(file)), delay_(delay) {
    VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    check(vkCreatePipelineCache(gpu_.device, &ci, nullptr, &cache_), "vkCreatePipelineCache");
    if (file_.empty()) return;
    std::vector<uint8_t> bytes;
    if (std::ifstream in{file_, std::ios::binary}) bytes.assign(std::istreambuf_iterator<char>(in), {});
    if (const std::span<const uint8_t> data = pipeline_cache::payload(gpu_.properties, bytes); !data.empty()) {
        VkPipelineCacheCreateInfo from_ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        from_ci.initialDataSize = data.size();
        from_ci.pInitialData = data.data();
        VkPipelineCache from = VK_NULL_HANDLE;
        // (A driver that refuses its own data, after an update that kept its version: nothing given, as with none.)
        if (vkCreatePipelineCache(gpu_.device, &from_ci, nullptr, &from) == VK_SUCCESS) {
            if (vkMergePipelineCaches(gpu_.device, cache_, 1, &from) == VK_SUCCESS) loaded_ = data.size();
            vkDestroyPipelineCache(gpu_.device, from, nullptr);
        }
    }
    saver_ = std::thread([this] { save_loop(); });
}

PipelineCache::~PipelineCache() {
    if (saver_.joinable()) {
        {
            const std::lock_guard lock(mutex_);
            quit_ = true;
        }
        wake_.notify_all();
        saver_.join();
    }
    save();
    vkDestroyPipelineCache(gpu_.device, cache_, nullptr);
}

void PipelineCache::created() {
    if (file_.empty()) return;
    {
        const std::lock_guard lock(mutex_);
        wanted_ = true;
        due_ = std::chrono::steady_clock::now() + delay_;
    }
    wake_.notify_one();
}

uint64_t PipelineCache::saves() const {
    const std::lock_guard lock(mutex_);
    return saves_;
}

void PipelineCache::save_loop() {
    lower_this_thread();  // never ahead of a frame
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [&] { return wanted_ || quit_; });
        // `delay` after the last new pipeline (or after a failed write): a new scene's come together, written once.
        while (!quit_ && std::chrono::steady_clock::now() < due_) wake_.wait_until(lock, due_);
        if (quit_) return;  // (the destructor writes it)
        lock.unlock();
        save();
        lock.lock();
    }
}

bool PipelineCache::save() {
    const std::lock_guard one(file_mutex_);
    {
        const std::lock_guard lock(mutex_);
        if (!wanted_ || file_.empty()) return true;
        wanted_ = false;  // (new pipelines made while this writes want another)
    }
    const bool ok = write();
    const std::lock_guard lock(mutex_);
    if (ok) {
        ++saves_;
        return true;
    }
    wanted_ = true;
    due_ = std::chrono::steady_clock::now() + delay_;
    wake_.notify_one();
    return false;
}

bool PipelineCache::write() {
    size_t size = 0;
    if (vkGetPipelineCacheData(gpu_.device, cache_, &size, nullptr) != VK_SUCCESS || size == 0) return false;
    std::vector<uint8_t> data(size);
    // (VK_INCOMPLETE: the cache grew in between; what fits is a whole cache too, the driver says so.)
    const VkResult r = vkGetPipelineCacheData(gpu_.device, cache_, &size, data.data());
    if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || size == 0) return false;
    data.resize(size);
    std::error_code ignored;
    if (file_.has_parent_path()) std::filesystem::create_directories(file_.parent_path(), ignored);
    return cache_file::write(file_, pipeline_cache::file_bytes(gpu_.properties, data));
}

}  // namespace qilin::host
