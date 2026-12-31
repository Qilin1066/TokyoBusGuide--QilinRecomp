// The host Vulkan layer, headless: a frame presented into a 64x36 target at a
// 2:1 aspect must land letterboxed, with black bars above and below.
// Then the look, the scaling, the second picture, SMAA and FSR 1, and what a
// paused picture keeps. Exit 77 (skipped) where there's no Vulkan 1.3 device;
// with QILIN_REQUIRE_GRAPHICS set (CI under Xvfb and Mesa) that is a failure.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "qilin/host/display.hpp"
#include "qilin/host/image.hpp"
#include "qilin/host/vulkan.hpp"

namespace {
bool png_file() {
    namespace fs = std::filesystem;
    const auto directory = fs::temp_directory_path() /
        ("qilin-png-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(directory)) return false;
    const auto path = directory / fs::path(u8"capture-\u4fdd\u5b58.png");
    const uint32_t pixels[] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff};
    std::vector<uint32_t> decoded;
    std::string error;
    uint32_t w = 0, h = 0;
    bool passed = qilin::host::save_png(path, 2, 2, pixels, error) &&
                  qilin::host::load_png(path, w, h, decoded, error) &&
                  w == 2 && h == 2 && decoded == std::vector<uint32_t>(pixels, pixels + 4);
    const auto blocked = directory / "occupied.png";
    passed &= fs::create_directory(blocked) && !qilin::host::save_png(blocked, 2, 2, pixels, error) &&
              fs::is_directory(blocked) && !error.empty();
    passed &= !qilin::host::load_png(blocked, w, h, decoded, error) && error.find("Cannot read PNG") != std::string::npos;
    const auto oversized = directory / "oversized.png";
    const unsigned char header[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R',
                                    0xff, 0xff, 0xff, 0xff, 0, 0, 0, 1};
    {
        std::ofstream output(oversized, std::ios::binary);
        output.write(reinterpret_cast<const char*>(header), sizeof header);
    }
    passed &= !qilin::host::load_png(oversized, w, h, decoded, error, std::numeric_limits<uint32_t>::max()) &&
              error == "PNG dimensions exceed the pixel buffer limits" &&
              w == 2 && h == 2 && decoded == std::vector<uint32_t>(pixels, pixels + 4);
#if defined(_WIN32)
    // A folder with half a UTF-16 pair in its name, which Windows allows and UTF-8 can't spell: SDL can't
    // open what is in it, the runtime's own reader can. One that is missing is refused in words.
    const auto odd = directory / fs::path(L"half-\xD83D");
    passed &= fs::create_directory(odd) && fs::copy_file(path, odd / "picture.png") &&
              qilin::host::load_png(odd / "picture.png", w, h, decoded, error) && decoded == std::vector<uint32_t>(pixels, pixels + 4) &&
              !qilin::host::load_png(odd / "none.png", w, h, decoded, error) &&
              error.find("half-\xEF\xBF\xBD") != std::string::npos && w == 2 && h == 2;
    std::error_code gone;
    fs::remove_all(odd, gone);
#endif
    for (const auto& entry : fs::directory_iterator(directory))
        passed &= entry.path() == path || entry.path() == blocked || entry.path() == oversized;
    std::error_code ignored;
    fs::remove(oversized, ignored);
    fs::remove(blocked, ignored);
    fs::remove(path, ignored);
    fs::remove(directory, ignored);
    return passed;
}

bool fault_words() {
    VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
    using qilin::host::detail::fault_text;
    if (fault_text(info, {}, {}) != "(no words)") return false;
    std::fill(std::begin(info.description), std::end(info.description), 'x');  // (a driver that ends it nowhere)
    if (fault_text(info, {}, {}).size() != sizeof info.description) return false;
    info.description[4] = '\0';
    VkDeviceFaultAddressInfoEXT address{};
    address.addressType = VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT, address.reportedAddress = 0x1000, address.addressPrecision = 0x10;
    VkDeviceFaultVendorInfoEXT vendor{};
    vendor.description[0] = 'h', vendor.vendorFaultCode = 7, vendor.vendorFaultData = 9;
    return fault_text(info, std::span(&address, 1), std::span(&vendor, 1)) ==
           "xxxx; read of 0x1000 (give or take 0x10); h (code 0x7, data 0x9)";
}

bool vulkan_enumeration() {
    using qilin::host::detail::enumerate;
    std::vector<uint32_t> entries{99};
    unsigned counts = 0, fills = 0;
    const auto grows = [&](uint32_t* count, uint32_t* values) {
        if (!values) {
            *count = ++counts;
            return VK_SUCCESS;
        }
        ++fills;
        values[0] = 10;
        if (*count < 2) return VK_INCOMPLETE;
        values[1] = 20;
        return VK_SUCCESS;
    };
    if (enumerate(entries, grows) != VK_SUCCESS || entries != std::vector<uint32_t>{10, 20} ||
        counts != 2 || fills != 2)
        return false;
    fills = 0;
    const auto unstable = [&](uint32_t* count, uint32_t* values) {
        if (!values) {
            *count = 1;
            return VK_SUCCESS;
        }
        ++fills;
        return VK_INCOMPLETE;
    };
    if (enumerate(entries, unstable) != VK_INCOMPLETE || fills == 0 || fills > 8 ||
        entries != std::vector<uint32_t>{10, 20})
        return false;
    const auto failed = [](uint32_t* count, uint32_t* values) {
        *count = 1;
        return values ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
    };
    if (enumerate(entries, failed) != VK_ERROR_OUT_OF_HOST_MEMORY || entries != std::vector<uint32_t>{10, 20})
        return false;
    const auto shrinks = [](uint32_t* count, uint32_t* values) {
        *count = values ? 1 : 2;
        if (values) *values = 7;
        return VK_SUCCESS;
    };
    return enumerate(entries, shrinks) == VK_SUCCESS && entries == std::vector<uint32_t>{7};
}

VkMappedMemoryRange last_invalidation{};
unsigned invalidations = 0;
VKAPI_ATTR VkResult VKAPI_CALL capture_invalidation(VkDevice, uint32_t count, const VkMappedMemoryRange* ranges) {
    if (count != 1) return VK_ERROR_UNKNOWN;
    last_invalidation = ranges[0];
    ++invalidations;
    return VK_SUCCESS;
}

bool readback_range() {
    qilin::host::Gpu gpu{};
    gpu.properties.limits.nonCoherentAtomSize = 64;
    qilin::host::Buffer buffer{};
    char mapped{};
    buffer.mapped = &mapped;
    buffer.allocated = 250;
    buffer.coherent = false;
    const auto saved = vkInvalidateMappedMemoryRanges;
    vkInvalidateMappedMemoryRanges = capture_invalidation;
    buffer.invalidate(gpu, 65, 64);
    bool ok = invalidations == 1 && last_invalidation.offset == 64 && last_invalidation.size == 128;
    buffer.invalidate(gpu, 65, VK_WHOLE_SIZE);
    ok &= invalidations == 2 && last_invalidation.offset == 64 && last_invalidation.size == VK_WHOLE_SIZE;
    buffer.invalidate(gpu, 250, 1);
    vkInvalidateMappedMemoryRanges = saved;
    return ok && invalidations == 2;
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
    vkEnumeratePhysicalDevices(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(inst, &n, devs.data());
    bool ok = false;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        ok |= p.apiVersion >= VK_API_VERSION_1_3;
    }
    vkDestroyInstance(inst, nullptr);
    return ok;
}
// A failed call's message reaches the program's handler, names the result and
// says what to do about a lost device (no device needed for this).
bool fatal_message_names_the_result() {
    struct Told {
        std::string text;
    };
    qilin::host::set_fatal_handler([](const char* message) { throw Told{message}; });
    bool ok = false;
    try {
        qilin::host::check(VK_ERROR_DEVICE_LOST, "vkQueueSubmit");
    } catch (const Told& told) {
        ok = told.text.find("vkQueueSubmit failed with VK_ERROR_DEVICE_LOST (-4)") != std::string::npos &&
             told.text.find("update the graphics driver") != std::string::npos;
        if (!ok) std::printf("vktest: a lost device's message was: %s%c", told.text.c_str(), 10);
    }
    qilin::host::set_fatal_handler(nullptr);
    return ok;
}
}  // namespace

int main() {
    if (!fault_words()) {
        std::fputs("vktest: FAILED: a lost device's reason in words\n", stderr);
        return 1;
    }
    if (!vulkan_enumeration()) {
        std::fputs("Vulkan enumeration fixture failed\n", stderr);
        return 1;
    }
    if (!png_file()) {
        std::puts("vktest: FAILED: native-path PNG publication");
        return 1;
    }
    if (!qilin::host::is_depth(VK_FORMAT_D16_UNORM_S8_UINT) || !readback_range()) {
        std::puts("vktest: FAILED: depth/stencil classification or mapped readback range");
        return 1;
    }
    if (!fatal_message_names_the_result()) {
        std::puts("vktest: FAILED: a failed Vulkan call's message");
        return 1;
    }
    if (!vulkan_13_device()) {
        std::puts("vktest: no Vulkan 1.3 device here: skipped");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;  // CI under Xvfb and Mesa: a skip is a failure
    }
    qilin::host::Display::Options o;
    o.headless = true;
    o.width = 64;
    o.height = 36;
    qilin::host::Display d(o);
    std::vector<uint8_t> frame(8 * 4 * 4);
    for (size_t i = 0; i < frame.size(); i += 4) frame[i] = 255, frame[i + 1] = 0, frame[i + 2] = 0, frame[i + 3] = 255;  // red
    d.present(8, 4, frame.data(), 2.0f, 4);  // 64x32 inside 64x36: bars of 2 rows
    const std::vector<uint8_t> px = d.read_back();
    auto at = [&](int x, int y) { return &px[static_cast<size_t>(y * 64 + x) * 4]; };
    int failures = 0;
    const qilin::host::Picture defaults;
    auto invalid = defaults;
    invalid.scanlines = std::numeric_limits<float>::infinity();
    invalid.mask = -0.25f;
    invalid.sharpness = std::numeric_limits<float>::quiet_NaN();
    d.set_picture(invalid);
    if (d.picture().scanlines != defaults.scanlines || d.picture().mask != 0 || d.picture().sharpness != defaults.sharpness) {
        std::puts("vktest: picture controls must reach shaders as finite values in range");
        ++failures;
    }
    d.set_picture(defaults);
    auto expect = [&](int x, int y, uint8_t r, const char* what) {
        if (at(x, y)[0] != r || at(x, y)[1] != 0 || at(x, y)[2] != 0) {
            std::printf("vktest: %s at (%d,%d) is %u,%u,%u\n", what, x, y, at(x, y)[0], at(x, y)[1], at(x, y)[2]);
            ++failures;
        }
    };
    expect(32, 0, 0, "the top bar");
    expect(32, 35, 0, "the bottom bar");
    expect(32, 18, 255, "the frame");
    expect(0, 2, 255, "the frame's corner");

    // Fill the window: no bars.
    qilin::host::Picture pic;
    pic.scaling = qilin::host::Scaling::stretch;
    d.set_picture(pic);
    d.present(8, 4, frame.data(), 2.0f, 4);
    {
        const std::vector<uint8_t> s = d.read_back();
        if (s[0] != 255 || s[(35 * 64 + 32) * 4] != 255) {
            std::puts("vktest: stretched, the picture doesn't reach the corners");
            ++failures;
        }
    }
    // Whole multiples: a 4-line, 2:1 picture is 8x4; 64x36 holds it 8 times (64x32), so it's
    // 64x32 again; with 6 lines (12x6), 5 times: 60x30, from (2,3).
    pic.scaling = qilin::host::Scaling::integer;
    d.set_picture(pic);
    d.present(8, 4, frame.data(), 2.0f, 6);
    {
        const std::vector<uint8_t> s = d.read_back();
        auto red = [&](int x, int y) { return s[static_cast<size_t>(y * 64 + x) * 4] == 255; };
        if (red(1, 18) || !red(2, 18) || !red(61, 18) || red(62, 18) || red(32, 2) || !red(32, 3) || !red(32, 32) || red(32, 33)) {
            std::puts("vktest: whole multiples: the picture isn't at 60x30 from (2,3)");
            ++failures;
        }
    }
    // A CRT: mid grey on 4 raster lines into 36 rows (9 a line, enough for the
    // gaps to show): a line's centre is bright, the gap between two dark.
    // (Bright lines spread to nearly fill their gaps, as a tube's do.)
    pic.scaling = qilin::host::Scaling::stretch;
    pic.look = qilin::host::Look::crt;
    pic.scanlines = 1.0f;
    pic.mask = 0.0f;
    d.set_picture(pic);
    std::vector<uint8_t> grey(8 * 4 * 4, 128);
    d.present(8, 4, grey.data(), 2.0f, 4);
    {
        const std::vector<uint8_t> s = d.read_back();
        auto g = [&](int y) { return int(s[static_cast<size_t>(y * 64 + 32) * 4 + 1]); };
        // 36 rows, 9 a line: centres at 4.5, 13.5 ...; the gap at 9.
        // crt.frag's beams worked out by hand for grey 128: 148 at a centre, 103 in the gap.
        if (std::abs(g(4) - 148) > 3 || std::abs(g(13) - 148) > 3 || std::abs(g(9) - 103) > 3) {
            std::printf("vktest: CRT: line centre %d, gap %d, next centre %d\n", g(4), g(9), g(13));
            ++failures;
        }
    }
    // Two pictures: red stretched over the window, green (the second,
    // 854:480) half its width in the bottom-right corner: 32x18 at (31,17),
    // the margin rounded away. Not drawn while the inset is 0.
    pic = {};
    pic.scaling = qilin::host::Scaling::stretch;
    d.set_picture(pic);
    {
        std::vector<uint8_t> green(4 * 4 * 4);
        for (size_t i = 0; i < green.size(); i += 4) green[i] = 0, green[i + 1] = 255, green[i + 2] = 0, green[i + 3] = 255;
        const qilin::host::Display::Frame tv{8, 4, frame.data(), 2.0f, 4}, pad{4, 4, green.data(), 854.0f / 480.0f, 480};
        d.set_inset(0.5f);
        d.present_pair(tv, pad);
        for (int pass = 0; pass < 2; ++pass) {  // presented, then shown again (present_again)
            const std::vector<uint8_t> s = d.read_back();
            auto px2 = [&](int x, int y) { return &s[static_cast<size_t>(y * 64 + x) * 4]; };
            auto is = [&](int x, int y, uint8_t r, uint8_t g) { return px2(x, y)[0] == r && px2(x, y)[1] == g; };
            if (!is(10, 10, 255, 0) || !is(30, 30, 255, 0) || !is(31, 16, 255, 0) || !is(32, 18, 0, 255) || !is(62, 34, 0, 255)) {
                std::printf("vktest: the inset (pass %d): (10,10) %u,%u (30,30) %u,%u (31,16) %u,%u (32,18) %u,%u (62,34) %u,%u\n",
                            pass, px2(10, 10)[0], px2(10, 10)[1], px2(30, 30)[0], px2(30, 30)[1], px2(31, 16)[0], px2(31, 16)[1],
                            px2(32, 18)[0], px2(32, 18)[1], px2(62, 34)[0], px2(62, 34)[1]);
                ++failures;
            }
            d.present_again();
        }
        d.set_inset(0);
        d.present_pair(tv, pad);
        if (d.read_back()[(30 * 64 + 50) * 4 + 1] != 0) {
            std::puts("vktest: the inset is drawn while it's set to 0");
            ++failures;
        }
    }
    // SMAA: a hard diagonal edge (white below it, black above), shown with nearest sampling, is
    // only black and white without it; with it, the edge's pixels are blended.
    {
        constexpr int kSide = 32;
        std::vector<uint8_t> edge(kSide * kSide * 4);
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x) {
                const uint8_t v = 2 * x < y ? 255 : 0;  // a shallow slope: long steps, SMAA's case
                uint8_t* p = &edge[size_t(y * kSide + x) * 4];
                p[0] = p[1] = p[2] = v, p[3] = 255;
            }
        qilin::host::Picture plain;
        plain.scaling = qilin::host::Scaling::stretch;
        plain.smooth = false;
        const auto blended = [&](const qilin::host::Picture& p) {
            d.set_picture(p);
            d.present(kSide, kSide, edge.data(), 64.0f / 36.0f, kSide);
            const std::vector<uint8_t> s = d.read_back();
            int n = 0;
            for (size_t i = 0; i < s.size(); i += 4) n += s[i] > 24 && s[i] < 231;
            return n;
        };
        const int without = blended(plain);
        qilin::host::Picture smaa = plain;
        smaa.smaa = true;
        const int with = blended(smaa);
        if (without != 0 || with == 0) {
            std::printf("vktest: SMAA: %d blended pixels without it, %d with\n", without, with);
            ++failures;
        }
    }
    // FSR 1: a flat red picture scaled up (fit, not whole multiples) stays flat red inside the
    // same bars: EASU and RCAS ran, at the shown size, and wrote every pixel of it.
    {
        qilin::host::Picture fsr;
        fsr.fsr = true;
        fsr.sharpness = 1.0f;
        d.set_picture(fsr);
        d.present(8, 4, frame.data(), 2.0f, 4);
        const std::vector<uint8_t> s = d.read_back();
        auto px2 = [&](int x, int y) { return &s[static_cast<size_t>(y * 64 + x) * 4]; };
        bool flat = true;
        for (int y = 2; y < 34; ++y)
            for (int x = 0; x < 64; ++x) flat = flat && px2(x, y)[0] >= 250 && px2(x, y)[1] <= 5 && px2(x, y)[2] <= 5;
        if (!flat || px2(32, 0)[0] != 0 || px2(32, 35)[0] != 0) {
            std::printf("vktest: FSR: the picture isn't flat red inside its bars (centre %u,%u,%u; top bar %u)\n", px2(32, 18)[0],
                        px2(32, 18)[1], px2(32, 18)[2], px2(32, 0)[0]);
            ++failures;
        }
    }
    // Supersampling: a picture drawn at 4x the window's size (256x144 into 64x36) of one-pixel
    // white and black columns is averaged under each window pixel (two white, two black: half the
    // light, 186 encoded), even with nearest sampling, which alone would show only black or white.
    {
        std::vector<uint8_t> stripes(256 * 144 * 4);
        for (size_t i = 0; i < stripes.size(); i += 4) {
            const uint8_t v = (i / 4) % 2 ? 0 : 255;
            stripes[i] = stripes[i + 1] = stripes[i + 2] = v, stripes[i + 3] = 255;
        }
        qilin::host::Picture down;
        down.scaling = qilin::host::Scaling::stretch;
        down.smooth = false;
        d.set_picture(down);
        d.present(256, 144, stripes.data(), 64.0f / 36.0f, 144);
        const std::vector<uint8_t> s = d.read_back();
        int off = 0;
        for (size_t i = 0; i < s.size(); i += 4) off += std::abs(int(s[i]) - 186) > 4;
        if (off) {
            std::printf("vktest: downscaling: %d of %zu pixels aren't the stripes' average (first %u)\n", off, s.size() / 4, s[0]);
            ++failures;
        }
    }
    // A paused picture keeps its upload and effect results. Sharpening
    // changes only RCAS, and a new upload invalidates the whole chain.
    {
        qilin::host::Picture effects;
        effects.smaa = effects.fsr = true;
        d.set_picture(effects);
        d.take_present_stats();
        d.present(8, 4, frame.data(), 2.0f, 4);
        const auto first = d.read_back();
        const auto initial = d.take_present_stats();
        d.present_again();
        const auto repeated = d.take_present_stats();
        if (initial.uploads != 1 || initial.smaa_passes != 3 || initial.fsr_passes != 2 ||
            repeated.uploads || repeated.smaa_passes || repeated.fsr_passes || d.read_back() != first) {
            std::puts("vktest: paused composition did not reuse its frame and five effect passes");
            ++failures;
        }
        effects.sharpness = 0.25f;
        d.set_picture(effects);
        d.present_again();
        const auto sharpened = d.take_present_stats();
        if (sharpened.uploads || sharpened.smaa_passes || sharpened.fsr_passes != 1) {
            std::puts("vktest: a sharpening change should record only RCAS");
            ++failures;
        }
        for (size_t i = 0; i < frame.size(); i += 4) frame[i] = 0, frame[i + 1] = 255;
        d.present(8, 4, frame.data(), 2.0f, 4);
        const auto refreshed = d.take_present_stats();
        const auto green = d.read_back();
        const size_t centre = (18 * 64 + 32) * 4;
        if (refreshed.uploads != 1 || refreshed.smaa_passes != 3 || refreshed.fsr_passes != 2 ||
            green[centre] > 5 || green[centre + 1] < 250) {
            std::puts("vktest: new pixels at the same size should refresh both effects");
            ++failures;
        }
    }
    {
        qilin::host::Picture compat;
        compat.scaling = qilin::host::Scaling::fit;
        d.set_picture(compat);
        d.set_inset(std::numeric_limits<float>::quiet_NaN());
        const qilin::host::Display::Frame primary{8, 4, frame.data(), std::numeric_limits<float>::quiet_NaN(), 4};
        const qilin::host::Display::Frame secondary{8, 4, frame.data(), 2.0f, 4};
        d.present_pair(primary, secondary);
        const auto fitted = d.read_back();
        if (fitted[(18 * 64 + 32) * 4 + 3] != 255 ||
            fitted[(18 * 64 + 32) * 4] != frame[0] ||
            fitted[(18 * 64 + 32) * 4 + 1] != frame[1] ||
            fitted[0] || fitted[1] || fitted[2]) {
            std::puts("vktest: invalid aspect or inset did not use the primary frame correctly");
            ++failures;
        }
        if (d.present_image(VK_NULL_HANDLE, VK_NULL_HANDLE, 8, 4, 2.0f, 4)) {
            std::puts("vktest: an invalid GPU frame was accepted");
            ++failures;
        }
        d.present_again();
        if (d.read_back() != fitted) {
            std::puts("vktest: invalid GPU frame replaced the previous frame");
            ++failures;
        }
        compat.scaling = qilin::host::Scaling::integer;
        d.set_picture(compat);
        d.present(8, 4, frame.data(), std::numeric_limits<float>::max(), UINT32_MAX);
        const auto thin = d.read_back();
        const size_t row = (17 * 64 + 32) * 4;
        if (thin[row] != frame[0] || thin[row + 1] != frame[1] ||
            thin[row - 64 * 4] || thin[row - 64 * 4 + 1] ||
            thin[row + 64 * 4] || thin[row + 64 * 4 + 1]) {
            std::puts("vktest: extreme aspect did not fit a drawable row");
            ++failures;
        }
    }

    {
        // Images the graphics memory has no room for (pretended), and small ones that share blocks.
        using qilin::host::Gpu;
        using qilin::host::Image;
        const auto make = [&failures](bool ok, const char* what) {
            if (ok) return;
            std::printf("vktest: %s\n", what);
            ++failures;
        };
        Gpu& gpu = d.gpu();
        constexpr VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
        constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        Image image;
        Image::refuse_for_test(1, 1);
        make(Image::try_create(image, gpu, 16, 16, format, usage), "the image before the refused one");
        image.destroy(gpu);
        make(!Image::try_create(image, gpu, 16, 16, format, usage) && !image.image && !image.memory && !image.view, "a refused image leaves nothing");
        make(Image::try_create(image, gpu, 16, 16, format, usage), "and the next is made");
        image.destroy(gpu);
        Image shared[40];
        for (int round = 0; round < 3; ++round) {
            for (uint32_t i = 0; i < 40; ++i)
                if (!shared[i].image) shared[i] = Image::create(gpu, 16u << (i % 5), 32, format, usage, 1, 1, true);
            bool apart = true;
            for (int a = 0; a < 40; ++a)
                for (int b = a + 1; b < 40; ++b)
                    if (shared[a].memory == shared[b].memory && shared[a].pool_offset < shared[b].pool_offset + shared[b].pool_size &&
                        shared[b].pool_offset < shared[a].pool_offset + shared[a].pool_size)
                        apart = false;
            make(apart, "images that share a block don't overlap");
            for (int i = round; i < 40; i += 2 + round) shared[i].destroy(gpu);
        }
        for (Image& i : shared) i.destroy(gpu);
        // SMAA with no memory for its images: the picture without it, not the end of the game.
        qilin::host::Picture with_smaa;
        with_smaa.smaa = true;
        d.set_picture(with_smaa);
        const std::vector<uint8_t> small(12 * 6 * 4, 200);
        Image::refuse_for_test(0, 1);
        (void)d.take_present_stats();
        d.present(12, 6, small.data(), 2.0f, 6);
        const auto refused = d.take_present_stats();
        make(refused.uploads == 1 && refused.smaa_passes == 0, "a picture without the effect there is no memory for");
        Image::refuse_for_test(0, 0);
        // The driver without memory for a frame's work twice (pretended): shown all the same.
        d.set_picture({});
        qilin::host::refuse_submits_for_test(2);
        d.present(12, 6, small.data(), 2.0f, 6);
        qilin::host::refuse_submits_for_test(0);
        const std::vector<uint8_t> shown = d.read_back();
        make(d.take_present_stats().uploads == 1 && std::any_of(shown.begin(), shown.end(), [](uint8_t v) { return v == 200; }),
             "a submission refused for want of memory is tried again");
    }
    // The player's colours: as worked out from colours_of, whichever pass draws the picture; and a plain grey stays grey
    // whatever the aid.
    {
        using qilin::host::ColourAid;
        qilin::host::Display t(o);
        std::vector<uint8_t> flat(64 * 36 * 4);
        for (size_t i = 0; i < flat.size(); i += 4) flat[i] = 180, flat[i + 1] = 90, flat[i + 2] = 40, flat[i + 3] = 255;
        const struct {
            uint8_t bright, contrast, gamma, saturation;
            ColourAid aid;
        } wishes[] = {{100, 100, 100, 100, ColourAid::none}, {120, 80, 140, 100, ColourAid::none}, {100, 100, 100, 0, ColourAid::none},
                      {90, 120, 80, 150, ColourAid::protan}, {100, 100, 100, 100, ColourAid::deutan}, {100, 100, 100, 100, ColourAid::tritan}};
        for (const auto& wish : wishes)
            for (int way = 0; way < 6; ++way) {  // the picture's own size, larger, smaller (the area filter), a CRT, SMAA, FSR
                pic = qilin::host::Picture{};
                pic.scaling = qilin::host::Scaling::stretch;
                pic.look = way == 3 ? qilin::host::Look::crt : qilin::host::Look::plain;
                pic.scanlines = pic.mask = 0;
                pic.smaa = way == 4, pic.fsr = way == 5;
                const uint32_t w = way == 1 || way == 5 ? 32 : 64, h = way == 1 || way == 5 ? 18 : 36;
                qilin::host::Display::Options half = o;
                half.width = 32, half.height = 18;
                std::unique_ptr<qilin::host::Display> smaller;
                if (way == 2) smaller = std::make_unique<qilin::host::Display>(half);
                qilin::host::Display& on = smaller ? *smaller : t;
                on.set_picture(pic);
                on.present(w, h, flat.data(), 16.0f / 9.0f, h);
                const std::vector<uint8_t> plain = on.read_back();
                pic.brightness = wish.bright, pic.contrast = wish.contrast, pic.gamma = wish.gamma, pic.saturation = wish.saturation;
                pic.colour_aid = wish.aid;
                on.set_picture(pic);
                on.present(w, h, flat.data(), 16.0f / 9.0f, h);
                const std::vector<uint8_t> s = on.read_back();
                const qilin::host::Colours want = qilin::host::colours_of(pic);
                const size_t at_middle = (size_t{smaller ? 9u : 18u} * (smaller ? 32u : 64u) + 16u) * 4;
                for (size_t i = 0; i < 3; ++i) {
                    float v = want.rows[i][3];
                    for (size_t j = 0; j < 3; ++j) v += want.rows[i][j] * float(plain[at_middle + j]) / 255.0f;
                    const float out = want.any ? std::pow(std::clamp(v, 0.0f, 1.0f), want.power) * 255.0f : float(plain[at_middle + i]);
                    if (std::abs(float(s[at_middle + i]) - out) > 1.6f)
                        std::printf("vktest: colours: way %d, gamma %d, aid %d: %zu is %d, not %.1f\n", way, wish.gamma, int(wish.aid), i,
                                    s[at_middle + i], double(out)), ++failures;
                }
            }
        for (const ColourAid aid : {ColourAid::protan, ColourAid::deutan, ColourAid::tritan}) {
            pic = qilin::host::Picture{};
            pic.colour_aid = aid;
            for (const auto& row : qilin::host::colours_of(pic).rows)
                if (std::abs(row[0] + row[1] + row[2] - 1.0f) > 1e-4f) std::puts("vktest: colours: an aid tints greys"), ++failures;
        }
    }
    // SMAA and FSR switched off give their images' memory back after a while, and switched on again draw the same.
    {
        qilin::host::Display t(o);
        std::vector<uint8_t> steps(32 * 18 * 4, 255);
        for (size_t y = 0; y < 18; ++y)
            for (size_t x = 0; x < y; ++x) steps[(y * 32 + x) * 4] = steps[(y * 32 + x) * 4 + 1] = 0;
        pic = qilin::host::Picture{};
        pic.scaling = qilin::host::Scaling::stretch;
        const auto shown = [&](bool effects) {
            pic.smaa = pic.fsr = effects;
            t.set_picture(pic);
            t.present(32, 18, steps.data(), 16.0f / 9.0f, 18);
            return t.read_back();
        };
        const std::vector<uint8_t> with = shown(true);
        std::vector<uint8_t> without;
        for (int i = 0; i < 40; ++i) without = shown(false);
        if (with == without) std::puts("vktest: effects: they change nothing here, so the next says little"), ++failures;
        if (shown(true) != with) std::puts("vktest: effects: another picture after they were off for a while"), ++failures;
    }
    // A screenshot's buffer the device has no memory for: none, not the end of the game.
    {
        qilin::host::Image::refuse_for_test(0, 1);
        qilin::host::Buffer none = qilin::host::Buffer::try_readback(d.gpu(), 4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        qilin::host::Buffer some = qilin::host::Buffer::try_readback(d.gpu(), 4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        if (none.buffer || !some.mapped) std::puts("vktest: a readback buffer refused for want of memory"), ++failures;
        some.destroy(d.gpu());
    }
    if (!qilin::host::Gpu::overlay_layer("VK_LAYER_VALVE_steam_overlay_64") || qilin::host::Gpu::overlay_layer("VK_LAYER_KHRONOS_validation")) {
        std::puts("vktest: which Vulkan layers are other programs' overlays");
        ++failures;
    }

    std::printf("vktest: %s on %s\n", failures ? "FAILED" : "passed", d.device_name().c_str());
    return failures ? 1 : 0;
}
