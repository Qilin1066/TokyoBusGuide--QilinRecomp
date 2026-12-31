// Texture packs, as the other Qilin recomps have them (Toy Commander's design): each of the game's textures is known by its
// size and a hash of what the game gave the GS for it (its texels' bytes, its pixel format (TEX0's PSM) and its CLUT's
// bytes for an indexed texture: not its address in the GS's memory),
// named "<width>x<height>_<hash>.png". With dumping on, each texture decoded is saved once a run to the dump folder under
// that name (a file already there is kept); PNG files so named in the load folder, or in folders in it, are drawn in their
// textures' place, at any size (mipmapped where the original is and the replacement's sides are powers of two). Files are
// read, decoded and given their levels, and dumps written, on a thread of their own: a frame never waits for the disk or
// a PNG coder; a texture is drawn as the game has it until its replacement is ready.
//
// Bounded, as 18 Wheeler's and Toy Commander's packs are: at most kPackPendingLoads replacements are being read at once
// (one asked for beyond that isn't taken: it is asked for again the next time its texture is drawn), the replacements
// read are kept up to kPackCacheBytes, the least recently drawn let go first (read again if drawn again), and a
// replacement may be no larger than pack_max_dimension(the device's maxImageDimension2D) on a side.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tokyobus {

// "<width>x<height>_<16 hex digits>.png", and back (false for a name that isn't one).
std::string pack_name(uint32_t width, uint32_t height, uint64_t hash);
bool pack_hash(const std::string& name, uint32_t& width, uint32_t& height, uint64_t& hash);
// The hash a texture is named by: its texels' hash, with its pixel format (TEX0.PSM) and its CLUT's hash (0 for a
// texture without one). The GS renderer (part F) computes both hashes.
uint64_t pack_key(uint64_t bytes_hash, uint32_t psm, uint64_t clut_hash);

// A replacement ready to upload: RGBA8 (bytes R, G, B, A), every level one after the other, from the largest.
struct PackImage {
    uint32_t width = 0, height = 0, levels = 1;
    std::vector<uint32_t> pixels;
};
// The bounds (see the top).
inline constexpr size_t kPackPendingLoads = 3;
inline constexpr size_t kPackCacheBytes = size_t{256} << 20;
inline constexpr uint32_t kPackMaxDimension = 4096;
// The largest side a replacement may have on a device whose VkPhysicalDeviceLimits::maxImageDimension2D is
// `device_limit` (0: not known): 4096, or less where the device can't hold that.
constexpr uint32_t pack_max_dimension(uint32_t device_limit) {
    return device_limit && device_limit < kPackMaxDimension ? device_limit : kPackMaxDimension;
}

// The levels below the largest, each the average of 2x2 of the one above (a side of 1 stays 1), after it in `px`.
bool mip_chain(std::vector<uint32_t>& px, uint32_t width, uint32_t height, uint32_t levels);

class TexturePacks {
public:
    // `cache_bytes`: what the replacements read may take (the tests' smaller).
    explicit TexturePacks(size_t cache_bytes = kPackCacheBytes);
    ~TexturePacks();
    TexturePacks(const TexturePacks&) = delete;
    TexturePacks& operator=(const TexturePacks&) = delete;

    // Any thread: the folders (empty: none), or the load folder read again (`reload`). The renderer's thread takes it up at
    // its next update().
    void configure(const std::filesystem::path& load, const std::filesystem::path& dump);
    void reload();
    // Any thread, before or after the first replacement is read (the renderer's, once it has its device): the device's
    // maxImageDimension2D; the largest side a replacement may have becomes pack_max_dimension(it).
    void set_device_limit(uint32_t max_image_dimension_2d) { max_dimension_.store(pack_max_dimension(max_image_dimension_2d)); }
    uint32_t max_dimension() const { return max_dimension_.load(); }

    // ---- The renderer's thread (the one that draws the GS's work) ----
    // Takes up a change: the load folder indexed again, what was read dropped. True when anything changed (every
    // texture is then looked at again: generation()).
    bool update();
    uint64_t generation() const { return generation_; }
    bool active() const { return !index_.empty() || !dump_.empty(); }
    bool dumping() const { return !dump_.empty(); }
    // Whether the load folder has a replacement for this name; the replacement, once it has been read (else null, and
    // it is asked for: once, or again at a later call if the reader had no room for it then). A replacement returned
    // is the most recently used; the pointer holds until the next update(), which may let it go (the cache's bound).
    bool has(const std::string& name) const { return index_.contains(name); }
    bool ready(const std::string& name) const { return ready_.contains(name); }
    const PackImage* replacement(const std::string& name, bool mipmapped);
    // The replacements' bytes kept (at most the cache's bound, or the one most recently used if it alone is larger);
    // the reads asked for and not yet taken up by update().
    size_t cached_bytes() const { return cached_bytes_; }
    size_t pending_loads() const {
        const std::lock_guard lock(m_);
        return loads_;
    }
    // Every replacement read is let go (the system is short of memory): read again when next drawn.
    void let_go();
    // A texture as decoded (RGBA8 rows), saved to the dump folder under `name`, once a run.
    bool want_dump(const std::string& name) const { return !dump_.empty() && !dumped_.contains(name); }
    void dump(const std::string& name, uint32_t width, uint32_t height, std::vector<uint32_t> rgba);
    uint32_t replaced() const { return replaced_; }

private:
    void run();

    // Asked from any thread (configure, reload).
    std::mutex asked_m_;
    std::filesystem::path asked_load_, asked_dump_;
    bool asked_ = false, dump_config_changed_ = false, retry_failed_dumps_ = false;
    // The renderer's thread's.
    std::filesystem::path load_, dump_;
    std::unordered_map<std::string, std::filesystem::path> index_;
    // The replacements read, by name, and their names from the most recently used to the least.
    struct Ready {
        std::unique_ptr<PackImage> image;
        std::list<std::string>::iterator use;
    };
    std::unordered_map<std::string, Ready> ready_;
    std::list<std::string> use_order_;
    size_t cached_bytes_ = 0;
    const size_t cache_bytes_;
    std::unordered_set<std::string> requested_, dumped_;
    uint64_t generation_ = 0;
    uint32_t replaced_ = 0;
    // The worker: jobs in, replacements out.
    struct Job {
        uint64_t generation;
        std::string name;
        std::filesystem::path file;
        bool mipmapped = false, save = false;
        uint32_t width = 0, height = 0;
        std::vector<uint32_t> pixels;
    };
    std::atomic<uint32_t> max_dimension_{kPackMaxDimension};
    mutable std::mutex m_;
    std::condition_variable work_;
    std::deque<Job> queue_;
    // Texture dump state shared with the worker (protected by m_).
    uint64_t dump_generation_ = 0;
    std::vector<std::string> failed_dumps_;
    size_t dump_bytes_ = 0; // Queued PNG snapshots and the active write.
    std::vector<std::pair<std::string, std::unique_ptr<PackImage>>> done_;
    std::vector<uint64_t> done_generation_;
    size_t loads_ = 0;  // load jobs queued, being read, or read and not yet taken (at most kPackPendingLoads)
    bool stop_ = false;
    std::thread thread_;  // last: it starts once the rest is made
};

}  // namespace tokyobus
