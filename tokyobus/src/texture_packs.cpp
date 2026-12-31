#include "texture_packs.hpp"

#include <algorithm>
#include <string_view>
#include <charconv>
#include <new>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <system_error>

#include "qilin/host/image.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"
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
#else
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace tokyobus {

std::string pack_name(uint32_t width, uint32_t height, uint64_t hash) {
    char name[64];
    std::snprintf(name, sizeof name, "%ux%u_%016llx.png", width, height, static_cast<unsigned long long>(hash));
    return name;
}

bool pack_hash(const std::string& name, uint32_t& width, uint32_t& height, uint64_t& hash) {
    const auto x = name.find('x'), underscore = name.find('_');
    if (x == 0 || x > 5 || underscore <= x + 1 || underscore > x + 6 ||
        name.size() - underscore != 21 || (!name.ends_with(".png") && !name.ends_with(".PNG")))
        return false;
    const auto parse = [](std::string_view text, auto& value, int base) {
        const auto end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, value, base);
        return result.ec == std::errc{} && result.ptr == end;
    };
    const std::string_view text = name;
    uint32_t w = 0, h = 0;
    uint64_t key = 0;
    if (!parse(text.substr(0, x), w, 10) || !parse(text.substr(x + 1, underscore - x - 1), h, 10) ||
        !parse(text.substr(underscore + 1, 16), key, 16) || !w || !h)
        return false;
    width = w, height = h, hash = key;
    return true;
}

uint64_t pack_key(uint64_t bytes_hash, uint32_t psm, uint64_t clut_hash) {
    uint64_t h = bytes_hash ^ (uint64_t{psm} * 0x9e3779b97f4a7c15ull);
    h = (h ^ (h >> 31)) * 0xff51afd7ed558ccdull;
    h ^= clut_hash * 0xc4ceb9fe1a85ec53ull;
    return h ^ (h >> 29);
}

bool mip_chain(std::vector<uint32_t>& px, uint32_t width, uint32_t height, uint32_t levels) {
    size_t total = size_t{width} * height;
    for (uint32_t l = 1; l < levels; ++l)
        total += size_t{std::max(width >> l, 1u)} * std::max(height >> l, 1u);
    try {
        px.resize(total);
    } catch (const std::bad_alloc&) {
        return false;
    }
    size_t from = 0;
    for (uint32_t l = 1; l < levels; ++l) {
        const uint32_t w = std::max(width >> (l - 1), 1u), h = std::max(height >> (l - 1), 1u);
        const uint32_t nw = std::max(w / 2, 1u), nh = std::max(h / 2, 1u);
        const size_t to = from + size_t{w} * h;
        for (uint32_t y = 0; y < nh; ++y)
            for (uint32_t x = 0; x < nw; ++x) {
                uint32_t sum[4] = {};
                for (uint32_t dy = 0; dy < 2; ++dy)
                    for (uint32_t dx = 0; dx < 2; ++dx) {
                        const uint32_t v = px[from + size_t{std::min(2 * y + dy, h - 1)} * w + std::min(2 * x + dx, w - 1)];
                        for (unsigned c = 0; c < 4; ++c) sum[c] += v >> (8 * c) & 0xffu;
                    }
                uint32_t v = 0;
                for (unsigned c = 0; c < 4; ++c) v |= ((sum[c] + 2) / 4) << (8 * c);
                px[to + size_t{y} * nw + x] = v;
            }
        from = to;
    }
    return true;
}

namespace {

// The reader below the threads that pace frames (as the Dreamcast ports' texture pack reader): what it does only has
// to be done eventually. Lowest, in a program that raises itself to above normal (fault.hpp's run_above_background),
// is other programs' normal. Best effort.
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

TexturePacks::TexturePacks(size_t cache_bytes) : cache_bytes_(cache_bytes), thread_([this] { run(); }) {}

TexturePacks::~TexturePacks() {
    {
        const std::lock_guard lock(m_);
        // Finish requested dumps before joining; obsolete loads need no shutdown I/O.
        std::erase_if(queue_, [](const Job& job) { return !job.save; });
        stop_ = true;
    }
    work_.notify_all();
    thread_.join();
}

void TexturePacks::configure(const std::filesystem::path& load, const std::filesystem::path& dump) {
    const std::lock_guard lock(asked_m_);
    if (load == asked_load_ && dump == asked_dump_) return;  // (the same as asked before: nothing to do)
    if (dump != asked_dump_) {
        const std::lock_guard jobs(m_);
        ++dump_generation_;
        failed_dumps_.clear();
        std::erase_if(queue_, [this](const Job& job) {
            if (!job.save) return false;
            dump_bytes_ -= job.pixels.capacity() * sizeof(uint32_t);
            return true;
        });
        dump_config_changed_ = true;
    }
    asked_load_ = load, asked_dump_ = dump, asked_ = true;
}

void TexturePacks::reload() {
    const std::lock_guard lock(asked_m_);
    asked_ = true;
    retry_failed_dumps_ = true;
}

bool TexturePacks::update() {
    {
        const std::lock_guard lock(asked_m_);
        if (asked_) {
            asked_ = false;
            if (dump_config_changed_) {
                dumped_.clear();
                dump_config_changed_ = false;
            }
            load_ = asked_load_, dump_ = asked_dump_;
            ++generation_;
            // A reload makes pending replacements obsolete. Keep queued saves for the current dump folder.
            // Stop spending I/O and decode time on the old load generation.
            {
                const std::lock_guard jobs(m_);
                if (retry_failed_dumps_) {
                    for (const auto& name : failed_dumps_) dumped_.erase(name);
                    failed_dumps_.clear();
                    retry_failed_dumps_ = false;
                }
                loads_ -= std::erase_if(queue_, [generation = generation_](const Job& job) { return !job.save && job.generation != generation; });
            }

            index_.clear(), ready_.clear(), use_order_.clear(), requested_.clear();
            cached_bytes_ = 0;
            // Index replacements in the load folder and its subdirectories.
            std::error_code ec;
            if (!load_.empty() && std::filesystem::is_directory(load_, ec)) {
                const auto options = std::filesystem::directory_options::skip_permission_denied;
                for (auto it = std::filesystem::recursive_directory_iterator(load_, options, ec);
                     !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
                    if (!it->is_regular_file(ec)) continue;
                    uint32_t w = 0, h = 0;
                    uint64_t hash = 0;
                    const std::string file = qilin::utf8_path(it->path().filename());
                    if (!pack_hash(file, w, h, hash)) continue;
                    const std::string name = pack_name(w, h, hash);
                    if (const auto [at, fresh] = index_.emplace(name, it->path()); !fresh) {
                        auto ignored = it->path();
                        if (ignored.lexically_relative(load_).generic_string<std::filesystem::path::value_type>() <
                            at->second.lexically_relative(load_).generic_string<std::filesystem::path::value_type>())
                            std::swap(at->second, ignored);
                        qilin::rt::log("texture packs: using %s; ignoring duplicate %s",
                                       qilin::utf8_path(at->second).c_str(), qilin::utf8_path(ignored).c_str());
                    }
                }
                if (ec)  // (what was found before the error is used)
                    qilin::rt::log("texture packs: reading %s stopped early: %s", qilin::utf8_path(load_).c_str(), ec.message().c_str());
                qilin::rt::log("texture packs: %zu replacements in %s", index_.size(), qilin::utf8_path(load_).c_str());
            } else if (!load_.empty()) {
                qilin::rt::log("texture packs: %s isn't a folder (or can't be read): no replacements", qilin::utf8_path(load_).c_str());
            }
            if (!dump_.empty()) {
                std::filesystem::create_directories(dump_, ec);
                if (ec)  // (said once here, rather than only as each texture's save failing)
                    qilin::rt::log("texture packs: the dump folder %s can't be made: %s; no textures will be dumped there",
                                   qilin::utf8_path(dump_).c_str(), ec.message().c_str());
                else
                    qilin::rt::log("texture packs: dumping the textures drawn to %s", qilin::utf8_path(dump_).c_str());
            }
            return true;
        }
    }
    // Replacements read since: kept for their names (those read for an earlier generation dropped).
    std::vector<std::pair<std::string, std::unique_ptr<PackImage>>> done;
    std::vector<uint64_t> generations;
    {
        const std::lock_guard lock(m_);
        done.swap(done_), generations.swap(done_generation_);
        loads_ -= done.size();
    }
    for (size_t i = 0; i < done.size(); ++i) {
        if (generations[i] != generation_) continue;
        auto& [name, image] = done[i];
        if (!image) continue;
        if (const auto old = ready_.find(name); old != ready_.end()) {  // (read again after it was let go, and raced)
            cached_bytes_ -= old->second.image->pixels.size() * sizeof(uint32_t);
            use_order_.erase(old->second.use);
            ready_.erase(old);
        }
        cached_bytes_ += image->pixels.size() * sizeof(uint32_t);
        use_order_.push_front(name);
        ready_.emplace(name, Ready{std::move(image), use_order_.begin()});
    }
    // Over the bound: the least recently used let go (asked for again if drawn again), all but the newest.
    while (cached_bytes_ > cache_bytes_ && use_order_.size() > 1) {
        const auto oldest = ready_.find(use_order_.back());
        cached_bytes_ -= oldest->second.image->pixels.size() * sizeof(uint32_t);
        requested_.erase(oldest->first);
        ready_.erase(oldest);
        use_order_.pop_back();
    }
    return false;
}

void TexturePacks::let_go() {
    for (const auto& [name, kept] : ready_) requested_.erase(name);
    ready_.clear(), use_order_.clear();
    cached_bytes_ = 0;
}

const PackImage* TexturePacks::replacement(const std::string& name, bool mipmapped) {
    if (const auto it = ready_.find(name); it != ready_.end()) {
        use_order_.splice(use_order_.begin(), use_order_, it->second.use);
        return ++replaced_, it->second.image.get();
    }
    const auto file = index_.find(name);
    if (file == index_.end() || requested_.contains(name)) return nullptr;
    {
        const std::lock_guard lock(m_);
        if (loads_ >= kPackPendingLoads) return nullptr;  // (no room: asked for again when next drawn)
        queue_.push_back(Job{generation_, name, file->second, mipmapped, false, 0, 0, {}});
        ++loads_;
    }
    requested_.insert(name);
    work_.notify_one();
    return nullptr;
}

void TexturePacks::dump(const std::string& name, uint32_t width, uint32_t height, std::vector<uint32_t> rgba) {
    const std::lock_guard asked(asked_m_);
    if (dump_config_changed_) return;
    if (!want_dump(name) || !width || !height || rgba.size() != uint64_t(width) * height) return;

    static constexpr size_t kDumpBacklog = size_t{64} << 20;
    const size_t bytes = rgba.capacity() * sizeof(uint32_t);
    {
        const std::lock_guard lock(m_);
        // A single large snapshot can still be written when the queue is empty.
        if (dump_bytes_ && (dump_bytes_ >= kDumpBacklog || bytes > kDumpBacklog - dump_bytes_)) return;
        dumped_.insert(name);
        queue_.push_back(Job{dump_generation_, name, dump_ / name, false, true, width, height, std::move(rgba)});
        dump_bytes_ += bytes;
    }
    work_.notify_one();
}

void TexturePacks::run() {
    lower_this_thread();  // never ahead of a frame
    for (;;) {
        Job job;
        {
            std::unique_lock lock(m_);
            work_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_ && queue_.empty()) return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        std::string error;
        if (job.save) {
            // (A file already there is kept: a pack's author may have edited it in place.)
            const bool failed = qilin::host::save_new_png(job.file, job.width, job.height, job.pixels.data(), error) == qilin::host::NewPng::failed;
            if (failed)
                qilin::rt::log("texture packs: %s can't be written: %s", qilin::utf8_path(job.file).c_str(), error.c_str());
            const size_t bytes = job.pixels.capacity() * sizeof(uint32_t);
            std::vector<uint32_t>().swap(job.pixels);
            const std::lock_guard lock(m_);
            dump_bytes_ -= bytes;
            // An in-flight failure from an old folder must not reopen a dump in the new one.
            if (failed && job.generation == dump_generation_) failed_dumps_.push_back(std::move(job.name));
            continue;
        }
        auto image = std::make_unique<PackImage>();
        const uint32_t largest = max_dimension_.load();
        if (qilin::host::load_png(job.file, image->width, image->height, image->pixels, error, largest)) {
            const bool halves = !(image->width & (image->width - 1)) && !(image->height & (image->height - 1));
            image->levels = job.mipmapped && halves ? static_cast<uint32_t>(std::bit_width(std::max(image->width, image->height))) : 1u;
            if (!mip_chain(image->pixels, image->width, image->height, image->levels)) image->levels = 1;
        } else {
            qilin::rt::log("texture packs: %s can't be read: %s; the game's own texture is drawn",
                           qilin::utf8_path(job.file).c_str(), error.c_str());
            image.reset();
        }
        const std::lock_guard lock(m_);
        done_.emplace_back(std::move(job.name), std::move(image));
        done_generation_.push_back(job.generation);
    }
}

}  // namespace tokyobus
