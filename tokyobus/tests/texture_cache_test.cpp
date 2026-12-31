#include "qilin/host/image.hpp"
// The texture packs' bounds (texture_packs.hpp): at most kPackPendingLoads reads at once (one asked for beyond that is
// asked for again later), the replacements kept within the cache's bytes with the least recently used let go first,
// and the largest side the device allows handed to the PNG reader. The reader is this test's own: each "PNG" is
// 64x64 and the first may be held until the test lets it go.
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "texture_packs.hpp"

namespace {
std::mutex mutex;
std::condition_variable changed;
bool hold = false, held = false;
std::vector<std::string> read_names;
uint32_t last_max_dimension = 0;
int failures = 0;

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL %s\n", what);
    ++failures;
}
}  // namespace

namespace qilin::host {
bool load_png(const std::filesystem::path& file, uint32_t& width, uint32_t& height, std::vector<uint32_t>& pixels, std::string&,
              uint32_t max_dimension) {
    std::unique_lock lock(mutex);
    read_names.push_back(file.filename().string());
    last_max_dimension = max_dimension;
    if (hold) {
        held = true;
        changed.notify_all();
        changed.wait(lock, [] { return !hold; });
        held = false;
    }
    width = height = 64;
    pixels.assign(64 * 64, 0xff00ff00u);
    return true;
}
bool save_png(const std::filesystem::path&, uint32_t, uint32_t, const uint32_t*, std::string&) { return true; }
NewPng save_new_png(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint32_t* pixels, std::string& error) {
    return save_png(file, width, height, pixels, error) ? NewPng::written : NewPng::failed;
}

}  // namespace qilin::host

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    using namespace std::chrono_literals;
    if (argc != 2) return 2;
    const auto root = fs::absolute(argv[1]).lexically_normal();
    if (root.parent_path() != fs::current_path() || !root.filename().string().starts_with("packs-cache-")) return 2;
    std::error_code ec;
    fs::remove_all(root, ec);
    struct Cleanup {
        fs::path root;
        ~Cleanup() {
            std::error_code e;
            fs::remove_all(root, e);
        }
    } cleanup{root};
    fs::create_directories(root / "load");
    std::vector<std::string> names;
    for (unsigned i = 1; i <= 6; ++i) {
        names.push_back(tokyobus::pack_name(8, 8, i));
        std::ofstream(root / "load" / names.back()) << "mock image";
    }
    constexpr size_t kImage = 64 * 64 * sizeof(uint32_t);

    // Names: what pack_name writes reads back; anything else in a pack's folder (a README, a name cut short, a sign, a
    // hash with a non-hex digit or of the wrong length, a size of 0) isn't taken for a replacement.
    {
        uint32_t w = 0, h = 0;
        uint64_t hash = 0;
        check(tokyobus::pack_hash(tokyobus::pack_name(640, 448, 0x0123456789abcdefull), w, h, hash) && w == 640 && h == 448 &&
                  hash == 0x0123456789abcdefull,
              "a pack name reads back");
        check(tokyobus::pack_hash("64x32_0123456789ABCDEF.PNG", w, h, hash) && w == 64 && h == 32 && hash == 0x0123456789abcdefull,
              "upper-case hex and extension");
        const char* bad[] = {"readme.txt", "64x32_0123456789abcdef.jpg", "64x32_0123456789abcde.png",
                             "64x32_0123456789abcdefa.png", "64x32_0123456789abcdeg.png", "x32_0123456789abcdef.png",
                             "64x_0123456789abcdef.png", "0x32_0123456789abcdef.png", "64x+3_0123456789abcdef.png",
                             "64x32_+123456789abcdef.png", "123456x32_0123456789abcdef.png", "64-32_0123456789abcdef.png"};
        for (const char* name : bad) {
            w = h = 7, hash = 7;
            const bool taken = tokyobus::pack_hash(name, w, h, hash);
            if (taken || w != 7 || h != 7 || hash != 7) std::fprintf(stderr, "taken: %s\n", name);
            check(!taken && w == 7 && h == 7 && hash == 7, "a name that isn't a pack's is refused, untouched");
        }
    }
    // Levels: each the rounded average of 2x2 of the one above; an odd or 1-wide side keeps its last texel.
    {
        std::vector<uint32_t> px = {0x00000000u, 0x04040404u, 0x08080808u, 0x0C0C0C0Cu};  // 4x1
        check(tokyobus::mip_chain(px, 4, 1, 3) && px.size() == 4 + 2 + 1, "a 4x1 chain is 4 + 2 + 1 texels");
        if (px.size() == 7)
            check(px[4] == 0x02020202u && px[5] == 0x0A0A0A0Au && px[6] == 0x06060606u, "4x1 levels averaged");
        std::vector<uint32_t> one = {0xFF000001u, 0xFF000002u, 0xFF000003u, 0xFF000005u};  // 2x2
        check(tokyobus::mip_chain(one, 2, 2, 2) && one.size() == 5 && one[4] == 0xFF000003u, "2x2 to 1x1, rounded");
    }

    check(tokyobus::pack_max_dimension(0) == 4096 && tokyobus::pack_max_dimension(16384) == 4096 &&
              tokyobus::pack_max_dimension(2048) == 2048,
          "the largest side: 4096, or the device's limit below that");

    // Three images' worth of cache.
    tokyobus::TexturePacks packs(3 * kImage);
    struct Release {
        ~Release() {
            const std::lock_guard lock(mutex);
            hold = false;
            changed.notify_all();
        }
    } release;
    packs.set_device_limit(2048);
    packs.configure(root / "load", {});
    (void)packs.update();
    const auto wait_ready = [&](const std::string& name) {
        for (auto until = std::chrono::steady_clock::now() + 5s; std::chrono::steady_clock::now() < until;) {
            (void)packs.update();
            if (packs.ready(name)) return true;
            std::this_thread::sleep_for(1ms);
        }
        return false;
    };

    // The queue's bound: the first read held, two more queued, the rest refused until there is room.
    {
        const std::lock_guard lock(mutex);
        hold = true;
    }
    check(!packs.replacement(names[0], false), "nothing ready before it is read");
    {
        std::unique_lock lock(mutex);
        if (!changed.wait_for(lock, 5s, [] { return held; })) return 2;
    }
    (void)packs.replacement(names[1], false);
    (void)packs.replacement(names[2], false);
    (void)packs.replacement(names[3], false);
    check(packs.pending_loads() == tokyobus::kPackPendingLoads, "at most three reads asked for at once");
    {
        const std::lock_guard lock(mutex);
        hold = false;
        changed.notify_all();
    }
    check(wait_ready(names[0]) && wait_ready(names[1]) && wait_ready(names[2]), "the three taken are read");
    check(!packs.ready(names[3]) && packs.pending_loads() == 0, "the one refused wasn't queued");
    (void)packs.replacement(names[3], false);  // asked again, now there is room
    check(wait_ready(names[3]), "the one refused is read when asked again");
    {
        const std::lock_guard lock(mutex);
        check(last_max_dimension == 2048, "the device's limit reaches the PNG reader");
    }

    // The cache's bound: four images read into three images' room: the least recently used (names[0], as names[1] and
    // names[2] were read after it) went; names[1] is used, so names[2] goes when names[4] comes.
    check(packs.cached_bytes() == 3 * kImage && !packs.ready(names[0]), "the least recently used let go at the bound");
    check(packs.replacement(names[1], false) != nullptr, "a replacement kept is returned");
    (void)packs.replacement(names[4], false);
    check(wait_ready(names[4]), "a fifth read");
    check(packs.ready(names[1]) && !packs.ready(names[2]) && packs.ready(names[3]) && packs.ready(names[4]),
          "drawing a replacement keeps it over one read later and not drawn since");
    check(packs.cached_bytes() <= 3 * kImage, "the cache stays within its bytes");

    // One let go is read again when drawn again.
    size_t reads_before = 0;
    {
        const std::lock_guard lock(mutex);
        reads_before = read_names.size();
    }
    (void)packs.replacement(names[0], false);
    check(wait_ready(names[0]), "a replacement let go is read again");
    {
        const std::lock_guard lock(mutex);
        check(read_names.size() == reads_before + 1 && read_names.back() == names[0], "read again from its file");
    }

    // All let go at once (the system short of memory), and read again when drawn again.
    packs.let_go();
    check(packs.cached_bytes() == 0 && !packs.ready(names[0]) && !packs.ready(names[4]), "every replacement let go");
    (void)packs.replacement(names[0], false);
    check(wait_ready(names[0]) && packs.cached_bytes() == kImage, "read again after that");

    // A reload drops the cache.
    packs.reload();
    (void)packs.update();
    check(packs.cached_bytes() == 0 && !packs.ready(names[0]), "a reload lets every replacement go");
    if (failures) return 1;
    std::printf("texture cache: ok\n");
    return 0;
}
