// Vulkan's pipeline cache kept in a file (pipeline_cache.hpp).
#include "qilin/host/pipeline_cache.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "qilin/host/cache_file.hpp"
#include "qilin/host/file_store.hpp"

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

constexpr size_t kIdentityBytes = kHeaderBytes - sizeof(uint64_t);

std::array<uint8_t, kHeaderBytes> header(const VkPhysicalDeviceProperties& p, uint64_t bytes, uint64_t hash) {
    std::array<uint8_t, kHeaderBytes> h{};
    size_t at = 0;
    const auto put = [&](const void* v, size_t n) {
        std::memcpy(h.data() + at, v, n);
        at += n;
    };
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
    const auto h = header(p, data.size(), fnv1a(data));
    std::string out;
    out.reserve(kHeaderBytes + data.size());
    out.append(reinterpret_cast<const char*>(h.data()), h.size());
    if (!data.empty()) out.append(reinterpret_cast<const char*>(data.data()), data.size());
    return out;
}

std::span<const uint8_t> payload(const VkPhysicalDeviceProperties& p, std::span<const uint8_t> file) {
    if (file.size() <= kHeaderBytes || file.size() - kHeaderBytes > kMaxPayloadBytes) return {};
    const std::span<const uint8_t> data = file.subspan(kHeaderBytes);
    const auto want = header(p, data.size(), 0);
    if (std::memcmp(file.data(), want.data(), kIdentityBytes) != 0) return {};
    uint64_t hash = 0;
    std::memcpy(&hash, file.data() + kIdentityBytes, sizeof hash);
    if (hash != fnv1a(data)) return {};
    return data;
}

std::filesystem::path own_file(const VkPhysicalDeviceProperties& p, const std::filesystem::path& file, std::string_view magic) {
    std::ifstream input(file, std::ios::binary);
    std::string head(magic.size() + 12, '\0');
    if (file.empty() || !input.read(head.data(), static_cast<std::streamsize>(head.size())) || !std::string_view(head).starts_with(magic)) return file;
    uint32_t there[3];  // version, vendor, device
    std::memcpy(there, head.data() + magic.size(), sizeof there);
    if (there[1] == p.vendorID && there[2] == p.deviceID) return file;
    char card[24];
    std::snprintf(card, sizeof card, "-%04x-%04x", static_cast<unsigned>(p.vendorID), static_cast<unsigned>(p.deviceID));
    auto name = file.stem();
    name += card;
    name += file.extension();
    return file.parent_path() / name;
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
    : gpu_(gpu), file_(std::move(file)), delay_(std::max(delay, std::chrono::milliseconds::zero())) {
    VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    check(vkCreatePipelineCache(gpu_.device, &ci, nullptr, &cache_), "vkCreatePipelineCache");
    if (file_.empty()) return;
    try {
        file_ = pipeline_cache::own_file(gpu_.properties, file_, {pipeline_cache::kMagic, sizeof pipeline_cache::kMagic});
        std::string bytes;
        (void)read_file(file_, bytes, nullptr, pipeline_cache::kHeaderBytes + pipeline_cache::kMaxPayloadBytes);
        const auto contents = std::span(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        if (const std::span<const uint8_t> data = pipeline_cache::payload(gpu_.properties, contents); !data.empty()) {
            VkPipelineCacheCreateInfo from_ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
            from_ci.initialDataSize = data.size();
            from_ci.pInitialData = data.data();
            VkPipelineCache from = VK_NULL_HANDLE;
            if (vkCreatePipelineCache(gpu_.device, &from_ci, nullptr, &from) == VK_SUCCESS) {
                if (vkMergePipelineCaches(gpu_.device, cache_, 1, &from) == VK_SUCCESS) loaded_ = data.size();
                vkDestroyPipelineCache(gpu_.device, from, nullptr);
            }
        }
    } catch (const std::exception&) {
        // The on-disk cache is optional.
    }
    try {
        saver_ = std::thread([this] { save_loop(); });
    } catch (const std::system_error&) {
        // Explicit saves and the final synchronous save can still succeed.
    }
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
        const auto now = std::chrono::steady_clock::now();
        if (!wanted_) latest_ = now + delay_ + std::min(delay_, std::chrono::milliseconds(5000));
        wanted_ = true;
        due_ = std::min(now + delay_, latest_);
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
        while (wanted_ && !quit_) {
            const auto next = std::max(due_, retry_after_);
            if (std::chrono::steady_clock::now() >= next) break;
            wake_.wait_until(lock, next);
        }
        if (quit_) return;  // (the destructor writes it)
        lock.unlock();
        save(true);
        lock.lock();
    }
}

bool PipelineCache::save() {
    return save(false);
}

bool PipelineCache::save(bool only_due) {
    const std::lock_guard one(file_mutex_);
    {
        const std::lock_guard lock(mutex_);
        if (!wanted_ || file_.empty()) return true;
        if (only_due && (quit_ || std::chrono::steady_clock::now() < std::max(due_, retry_after_))) return true;
        wanted_ = false;  // (new pipelines made while this writes want another)
    }
    bool ok = false;
    try {
        ok = write();
    } catch (const std::exception&) {
        // Treat resource or filesystem errors like an unsuccessful write.
    }
    const std::lock_guard lock(mutex_);
    if (ok) {
        retry_after_ = {};
        ++saves_;
        return true;
    }
    wanted_ = true;
    retry_after_ = std::chrono::steady_clock::now() + std::max(delay_, std::chrono::milliseconds(50));
    wake_.notify_one();
    return false;
}

bool PipelineCache::write() {
    size_t size = 0;
    if (vkGetPipelineCacheData(gpu_.device, cache_, &size, nullptr) != VK_SUCCESS) return false;
    // A driver that keeps nothing (an empty cache): nothing to write, not a failure that the saver
    // thread tried again after every delay for the rest of the run.
    if (size == 0) return true;
    size = std::min(size, pipeline_cache::kMaxPayloadBytes);
    std::vector<uint8_t> data(size);
    // (VK_INCOMPLETE: the cache grew in between; what fits is a whole cache too, the driver says so.)
    const VkResult r = vkGetPipelineCacheData(gpu_.device, cache_, &size, data.data());
    if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || size == 0 || size > data.size()) return false;
    data.resize(size);
    std::error_code ignored;
    if (file_.has_parent_path()) std::filesystem::create_directories(file_.parent_path(), ignored);
    const auto h = pipeline_cache::header(gpu_.properties, data.size(), pipeline_cache::fnv1a(data));
    return cache_file::write(file_, {reinterpret_cast<const char*>(h.data()), h.size()},
                             {reinterpret_cast<const char*>(data.data()), data.size()});
}

}  // namespace qilin::host
