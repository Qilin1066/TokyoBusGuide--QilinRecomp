// The pipeline cache's file (pipeline_cache.hpp): its header checked (another device's, a damaged or a cut-short file
// refused), then, on a Vulkan 1.3 device, written by its thread after the delay, given back to the same device, a
// failed write kept pending and done again, and what is pending written when the cache goes. The device part is
// skipped (exit 77) where there is none; QILIN_REQUIRE_GRAPHICS makes that a failure.
#include "qilin/host/pipeline_cache.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("pipeline_cache_test: FAIL: %s\n", what);
        ++failures;
    }
}

std::vector<uint8_t> read(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void write(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
std::span<const uint8_t> view(const std::string& s) { return {reinterpret_cast<const uint8_t*>(s.data()), s.size()}; }

void header_checks() {
    namespace pc = qilin::host::pipeline_cache;
    VkPhysicalDeviceProperties p{};
    p.vendorID = 0x10de;
    p.deviceID = 0x1b06;
    p.driverVersion = 12345;
    for (uint8_t i = 0; i < VK_UUID_SIZE; ++i) p.pipelineCacheUUID[i] = i;
    const std::vector<uint8_t> data = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    const std::string file = pc::file_bytes(p, data);
    expect(file.size() == pc::kHeaderBytes + data.size(), "the header, then the data");
    const auto got = pc::payload(p, view(file));
    expect(got.size() == data.size() && std::equal(got.begin(), got.end(), data.begin()), "the data given back");

    std::string damaged = file;
    damaged.back() ^= 1;
    expect(pc::payload(p, view(damaged)).empty(), "damaged data refused");
    expect(pc::payload(p, view(file.substr(0, file.size() - 1))).empty(), "a file cut short refused");
    expect(pc::payload(p, view(file.substr(0, pc::kHeaderBytes))).empty(), "a header alone refused");
    expect(pc::payload(p, {}).empty(), "no file refused");
    VkPhysicalDeviceProperties other = p;
    other.driverVersion = 12346;
    expect(pc::payload(other, view(file)).empty(), "another driver's refused");
    other = p;
    other.pipelineCacheUUID[5] ^= 0x80;
    expect(pc::payload(other, view(file)).empty(), "another cache UUID's refused");
    other = p;
    other.deviceID = 0x1b07;
    expect(pc::payload(other, view(file)).empty(), "another device's refused");

    // Two cards in one computer have a file each.
    namespace fs = std::filesystem;
    const fs::path at = fs::temp_directory_path() /
                        ("qilin-pipeline-file-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".bin");
    constexpr std::string_view magic = "QHPCACHE";
    expect(pc::own_file(p, at, magic) == at, "no file yet: the plain name");
    write(at, {file.begin(), file.end()});
    expect(pc::own_file(p, at, magic) == at, "this card's own: the plain name");
    char suffix[24];
    std::snprintf(suffix, sizeof suffix, "-%04x-1b07.bin", unsigned(p.vendorID));
    expect(pc::own_file(other, at, magic) == at.parent_path() / (at.stem().string() + suffix), "another card's: one of its own");
    write(at, {1, 2, 3});
    expect(pc::own_file(other, at, magic) == at, "a damaged one is written over");
    std::error_code ignored;
    fs::remove(at, ignored);
}

bool vulkan_13_device() {
    if (volkInitialize() != VK_SUCCESS || volkGetInstanceVersion() < VK_API_VERSION_1_3) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) return false;
    volkLoadInstance(inst);
    uint32_t n = 0;
    std::vector<VkPhysicalDevice> devs;
    if (vkEnumeratePhysicalDevices(inst, &n, nullptr) == VK_SUCCESS) {
        devs.resize(n);
        if (vkEnumeratePhysicalDevices(inst, &n, devs.data()) < VK_SUCCESS) n = 0;
        devs.resize(std::min<size_t>(n, devs.size()));
    }
    bool ok = false;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        ok |= p.apiVersion >= VK_API_VERSION_1_3;
    }
    vkDestroyInstance(inst, nullptr);
    return ok;
}

void device_checks(const qilin::host::Gpu& gpu, const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    using qilin::host::PipelineCache;
    using namespace std::chrono_literals;
    const fs::path file = root / "pipelines.bin";
    {
        fs::create_directory(file);
        PipelineCache cache(gpu, file, 1h);
        expect(cache.loaded() == 0 && fs::is_directory(file), "a directory at the cache path is ignored");
        fs::remove(file);
    }
    size_t payload = 0;
    {
        PipelineCache cache(gpu, file, 50ms);
        expect(cache.handle() != VK_NULL_HANDLE, "a cache made");
        expect(cache.loaded() == 0, "nothing to give back the first time");
        cache.created();
        const auto until = std::chrono::steady_clock::now() + 10s;
        while (cache.saves() == 0 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(5ms);
        expect(cache.saves() == 1, "written by its thread after the delay");
        const std::vector<uint8_t> bytes = read(file);
        expect(bytes.size() > qilin::host::pipeline_cache::kHeaderBytes, "the driver's data behind the header");
        payload = qilin::host::pipeline_cache::payload(gpu.properties, bytes).size();
        expect(payload > 0, "the file is this device's");
    }
    {
        PipelineCache cache(gpu, file, 1h);  // (the thread never writes: only the end does)
        expect(cache.loaded() == payload, "given back to the same device and driver");
        // A write that fails stays pending, and is done once it can be.
        fs::remove(file);
        fs::create_directory(file);
        cache.created();
        expect(!cache.save(), "a failed write says so");
        expect(fs::is_directory(file), "a failed write leaves the destination");
        fs::remove(file);
        expect(cache.save() && fs::is_regular_file(file), "the failed write done again");
        expect(cache.save(), "nothing pending: nothing to do");
        fs::remove(file);
        cache.created();
    }
    expect(fs::is_regular_file(file), "what is pending written when the cache goes");
    std::vector<uint8_t> bytes = read(file);
    bytes[bytes.size() / 2 + qilin::host::pipeline_cache::kHeaderBytes / 2] ^= 0x40;
    write(file, bytes);
    {
        PipelineCache cache(gpu, file, 1h);
        expect(cache.loaded() == 0, "a damaged file not given to the driver");
    }
    {
        PipelineCache cache(gpu, {}, 1ms);
        cache.created();
        expect(cache.save() && cache.saves() == 0, "no file: nothing kept");
    }
    {
        const auto busy = root / "continuous.bin";
        PipelineCache cache(gpu, busy, 250ms);
        // (The saver writes at the lowest thread priority: on a busy machine the
        // checkpoint, due within half a second, can take seconds. The test is that it comes at all.)
        const auto until = std::chrono::steady_clock::now() + 60s;
        while (cache.saves() == 0 && std::chrono::steady_clock::now() < until) {
            cache.created();
            std::this_thread::sleep_for(5ms);
        }
        expect(cache.saves() > 0, "continuous pipeline activity still gets a checkpoint");
        expect(fs::is_regular_file(busy), "the checkpoint was published before shutdown");
    }
}

}  // namespace

int main() {
    namespace fs = std::filesystem;
    header_checks();
    if (!vulkan_13_device()) {
        std::printf("pipeline_cache_test: %s; no Vulkan 1.3 device here: the rest skipped\n", failures ? "FAILED" : "header ok");
        if (failures) return 1;
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }
    const fs::path root = fs::temp_directory_path() /
                          ("qilin-pipeline-cache-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    qilin::host::Gpu gpu = qilin::host::Gpu::create({}, false);
    device_checks(gpu, root);
    gpu.destroy();
    std::error_code ignored;
    fs::remove_all(root, ignored);
    if (failures) {
        std::printf("pipeline_cache_test: %d failures\n", failures);
        return 1;
    }
    std::printf("pipeline_cache_test: ok (%s)\n", gpu.name.c_str());
    return 0;
}
