// tokyobus_tbg1 / tokyobus_tbg2: the game, from its disc image.
//
//   tokyobus_tbg1 <disc image.iso>
//
// The boot ELF is read off the disc (SYSTEM.CNF's BOOT2) and must be the one this executable was lifted from (its
// name and size; kTokyobusGameKey, which 40-game.cmake defines next to the lifted code: this file is the same
// library, tokyobus_main, for both games and the player kit); the lifted functions (kEeFunctions), the VU translations (kVuPrograms), the GS (part F), the IOP's
// services (part G) and the machine (this part) are wired together here through machine.hpp's Ports, and the first
// thread starts at the ELF's entry. The window (host/) shows what the GS presents and gives the pad service the
// controller.
//
// Environment (development aids): TOKYOBUS_HEADLESS=1 no window; TOKYOBUS_SECONDS=<n> end after n seconds (exit 0,
// with a line of counts); TOKYOBUS_TRACE_HW=1 every hardware access logged (bus.cpp); TOKYOBUS_PRESS, TOKYOBUS_SHOT_AT
// and TOKYOBUS_PICTURES script a run by the game's pictures (frame_tools.hpp, docs/machine.md).
//
// One copy of the game to a data folder (paths.hpp's lock, taken before anything in it is written), and the saves'
// history (save_history.hpp): a restore asked for is done before the memory card is read, and the card is copied before
// its first change in a run.
//
// Runtime code: no std::format.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "cnf.hpp"
#include "identify.hpp"
#include "sha256.hpp"
#include "sound_output.hpp"
#include "dev_clock.hpp"
#include "disc_wait.hpp"
#include "dmac.hpp"
#include "fault.hpp"
#include "fine_condition.hpp"
#include "frame_rate.hpp"
#include "frame_tools.hpp"
#include "game_waits.hpp"
#include "gs.hpp"
#include "host_profile.hpp"
#include "intc.hpp"
#include "iop.hpp"
#include "iop_lgdev.hpp"
#include "kernel.hpp"
#include "machine.hpp"
#include "memcard.hpp"
#include "pad.hpp"
#include "qilin/command_line.hpp"
#include "qilin/disc_image_path.hpp"
#include "qilin/host/file_store.hpp"
#include "qilin/host/file_writer.hpp"
#include "qilin/host/game_mode.hpp"
#include "qilin/host/short_memory.hpp"
#include "qilin/host/thread_priority.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/vu.hpp"
#include "run_end.hpp"
#include "save_history.hpp"
#include "settings.hpp"
#include "thread.hpp"
#include "timer.hpp"
#include "trace.hpp"
#include "vif.hpp"
#include "vu_programs.hpp"
#include "widescreen.hpp"
#if defined(__ANDROID__)
#include <malloc.h>
#include <SDL3/SDL_main.h>
#endif

#if defined(QILIN_IOS)
// iPadOS and iOS: SDL's own main starts UIKit and calls this file's main (renamed SDL_main) on the main thread.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "qilin/host/ios.hpp"
#endif

#include "pause.hpp"
#include "sound_iop.hpp"

#if defined(TOKYOBUS_WINDOW)
#include "gs_vk.hpp"
#include "texture_packs.hpp"
#include "battery_notice.hpp"
#include "computer_battery.hpp"
#include "menu.hpp"
#include "pad_wheel_sdl.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/picture_rate.hpp"
#include "qilin/host/crash_report.hpp"
#include "qilin/host/display.hpp"
#include "qilin/host/heat.hpp"
#include "qilin/host/quit_request.hpp"
#include "qilin/host/screen_rest.hpp"
#include "qilin/host/start_mark.hpp"
#include "qilin/host/writes_under_way.hpp"
#include <SDL3/SDL_cpuinfo.h>
#include <SDL3/SDL_messagebox.h>
#include <SDL3/SDL_platform.h>
#include <SDL3/SDL_video.h>
#endif

extern const qilin::rt::ee::FunctionEntry kEeFunctions[];
extern const std::size_t kEeFunctionCount;
extern const uint32_t kEeCodeAreas[][2];
extern const std::size_t kEeCodeAreaCount;
extern const uint32_t kEePatchedEntries[][2];
extern const std::size_t kEePatchedEntryCount;
extern const uint32_t kEePortEntries[];
extern const std::size_t kEePortEntryCount;
extern const qilin::rt::vu::ProgramEntry kVuPrograms[];
extern const std::size_t kVuProgramCount;

extern const char kTokyobusGameKey[];  // "tbg1" or "tbg2": the game the linked translation is of

namespace {

using namespace tokyobus;

struct GameInfo {
    const char* key;
    const char* elf;  // as SYSTEM.CNF names it, without the device and ";1"
    size_t elf_size;
    const char* elf_sha256;
    iop::Game game;
    const char* title;
    const char* release;  // the disc's serial and the version the translation is of (README.md's table)
};
constexpr GameInfo kGames[] = {
    {"tbg1", "SLPM_650.32", 1364528, qilin::kTbg1ProgramSha256, iop::Game::kTbg1, "Tokyo Bus Guide", "SLPM-65032, VER 1.04"},
    {"tbg2", "SLPM_659.82", 1074224, qilin::kTbg2ProgramSha256, iop::Game::kTbg2, "Tokyo Bus Guide 2", "SLPM-65982, VER 1.02"},
};

const GameInfo& this_game() {
    for (const GameInfo& g : kGames)
        if (std::strcmp(g.key, kTokyobusGameKey) == 0) return g;
    qilin::rt::fatal("unknown game key %s", kTokyobusGameKey);
}

[[maybe_unused]] bool env_on(const char* name) {
    const char* e = std::getenv(name);
    return e && *e && *e != '0';
}

// A development switch's time in seconds (0, off, when unset or empty). One that isn't a time stops the run with the
// switch named, rather than being read as 0 (TOKYOBUS_SECONDS=10s would otherwise run for good).
double env_seconds(const char* name) {
    const char* e = std::getenv(name);
    if (!e || !*e) return 0.0;
    double value = 0.0;
    if (!frame_tools::seconds(e, value))
        qilin::rt::fatal("%s=\"%s\": not a time in seconds (digits, with a decimal point if needed: 30, 2.5)", name, e);
    return value;
}

// The GS isn't made for two threads at once: the guest's (GIF transfers, its registers) and the clock thread's
// (the vertical blank). One lock around every call into it.
std::mutex g_gs_mutex;
// What the memory card has to tell the player (MemoryCards::set_tell_player, on the IOP's host thread): shown by the main loop.
std::mutex g_card_notice_mutex;
std::string g_card_notice;

std::atomic<uint64_t> g_frames{0};  // pictures produced by the GS

std::atomic<bool> g_iop_vsync{false};
// The IOP is not thread-safe: the guest's kernel calls, the clock thread's polls (while a guest thread spins on memory
// the IOP is to write) and the window's input all go through this.
std::recursive_mutex g_iop_mutex;
// g_iop_mutex taken, and with TOKYOBUS_IOP_TIMES the time spent waiting for it noted under `kind` (more than 0.1 ms).
std::unique_lock<std::recursive_mutex> lock_iop(const char* kind) {
    if (!iop::host_times_on()) return std::unique_lock(g_iop_mutex);
    std::unique_lock lk(g_iop_mutex, std::try_to_lock);
    if (lk.owns_lock()) return lk;
    const auto t0 = std::chrono::steady_clock::now();
    lk.lock();
    const int64_t waited = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    if (waited > 100'000) iop::host_times_note(kind, 0, 0, waited);
    return lk;
}

// (TOKYOBUS_IOP_TIMES: the mixer's own times, in its late-wake lines, start here.)
void log_mixer_start() {
    if (iop::host_times_on()) qilin::rt::log("sound: the mixer's run starts at %.3f s (machine time)", static_cast<double>(now_ns()) / 1e9);
}

// At the run's end, beside its frames and vertical blanks: how the sound kept its deadlines (SoundOutput::stats).
void log_sound_deadlines(const sound::SoundOutput& out) {
    const sound::SoundOutput::Stats s = out.stats();
    qilin::rt::log("sound: %llu blocks mixed; the card ran short %llu times in %llu takes (%llu frames, %.1f ms); the mixer "
                   "woke 1 ms or more late %llu times, the latest %.2f ms; %llu blocks taken unready, %llu restarts after a stall",
                   static_cast<unsigned long long>(s.blocks), static_cast<unsigned long long>(s.underruns),
                   static_cast<unsigned long long>(s.card_pulls), static_cast<unsigned long long>(s.short_frames),
                   static_cast<double>(s.short_frames) * 1000.0 / sound::SoundOutput::kRate,
                   static_cast<unsigned long long>(s.late_wakes), static_cast<double>(s.latest_ns) / 1e6,
                   static_cast<unsigned long long>(s.forced), static_cast<unsigned long long>(s.resyncs));
}

// At the run's end, after the interrupt total: the interrupts by cause. For each INTC cause and DMAC channel that
// came at all: raised (r), of those setting the status bit rather than merging into one already set (l), taken by
// the kernel (t) and the handler calls they made (h); the alarms; and the GS interrupt by its source (each CSR flag's
// rise with its mask clear, and IMR writes unmasking a flag already set), with the flags that rose masked and the
// IMR writes.
void log_interrupt_causes(const kernel::Stats& st, const Gs::IrqCounts& g) {
    const intc::Counts c = intc::counts();
    std::string line;
    char part[160];
    const auto add = [&](const char* name, uint64_t r, uint64_t l, uint64_t t, uint64_t h) {
        if (!r && !t && !h) return;
        std::snprintf(part, sizeof part, "%s%s r%llu l%llu t%llu h%llu", line.empty() ? "" : "; ", name, static_cast<unsigned long long>(r),
                      static_cast<unsigned long long>(l), static_cast<unsigned long long>(t), static_cast<unsigned long long>(h));
        line += part;
    };
    for (unsigned i = 0; i < intc::kCauseCount; ++i) add(intc::cause_name(i), c.raised[i], c.latched[i], c.taken[i], st.intc_calls[i]);
    for (unsigned i = 0; i < 10; ++i) {
        std::snprintf(part, sizeof part, "DMA %s", dmac::channel_name(i));
        const std::string name = part;
        add(name.c_str(), c.dma_raised[i], c.dma_latched[i], c.dma_taken[i], st.dmac_calls[i]);
    }
    qilin::rt::log("interrupts by cause: %s; alarms %llu", line.empty() ? "none" : line.c_str(), static_cast<unsigned long long>(st.alarm_calls));
    // The timers that interrupted: MODE, COMP, their rate; passes (r), owed and delivered again (o: merged only by the
    // host's lateness), merged as the console's latch does (m: the cause masked or the guest's interrupts off), and how
    // late a latched pass was taken (mean, latest, a millisecond or more).
    for (unsigned n = 0; n < 4; ++n) {
        const unsigned i = intc::kTimer0 + n;
        if (!c.raised[i]) continue;
        const timer::State ts = timer::state(n);
        const uint64_t merged = c.raised[i] - c.latched[i];
        qilin::rt::log("timer %u: MODE %04x COMP %u (%.1f Hz a period); passes %llu, latched %llu, owed %llu, merged %llu (%.1f%% of the "
                       "passes, %.1f%% before owing); taken late %.3f ms on average, %.3f ms at most, %llu of %llu by 1 ms or more",
                       n, ts.mode, ts.comp, ts.rate / ((ts.mode & 0x40u) && ts.comp ? ts.comp + 1.0 : 65536.0),
                       static_cast<unsigned long long>(c.raised[i]), static_cast<unsigned long long>(c.latched[i]),
                       static_cast<unsigned long long>(c.owed[i]), static_cast<unsigned long long>(merged - std::min(merged, c.owed[i])),
                       100.0 * static_cast<double>(merged - std::min(merged, c.owed[i])) / static_cast<double>(c.raised[i]),
                       100.0 * static_cast<double>(merged) / static_cast<double>(c.raised[i]),
                       c.late_n[i] ? static_cast<double>(c.late_sum_ns[i]) / static_cast<double>(c.late_n[i]) / 1e6 : 0.0,
                       static_cast<double>(c.late_max_ns[i]) / 1e6, static_cast<unsigned long long>(c.late_ms[i]),
                       static_cast<unsigned long long>(c.late_n[i]));
        // That lateness in its two parts: the clock thread's look (due to raised) and the wait for a delivery point
        // (raised to taken).
        if (c.late_n[i]) {
            const double n_late = static_cast<double>(c.late_n[i]);
            qilin::rt::log("timer %u lateness: due to raised %.3f ms on average, %.3f ms at most, %llu by 1 ms or more; raised to taken "
                           "%.3f ms on average, %.3f ms at most, %llu by 1 ms or more",
                           n, static_cast<double>(c.look_sum_ns[i]) / n_late / 1e6, static_cast<double>(c.look_max_ns[i]) / 1e6,
                           static_cast<unsigned long long>(c.look_ms[i]), static_cast<double>(c.wait_sum_ns[i]) / n_late / 1e6,
                           static_cast<double>(c.wait_max_ns[i]) / 1e6, static_cast<unsigned long long>(c.wait_ms[i]));
        }
    }
    qilin::rt::log("gs interrupts: SIGNAL %llu, FINISH %llu, HSINT %llu, VSINT %llu, EDWINT %llu, IMR unmask %llu; flags risen masked %llu; "
                   "IMR writes %llu, %llu of them unmasking a flag",
                   static_cast<unsigned long long>(g.raised[0]), static_cast<unsigned long long>(g.raised[1]),
                   static_cast<unsigned long long>(g.raised[2]), static_cast<unsigned long long>(g.raised[3]),
                   static_cast<unsigned long long>(g.raised[4]), static_cast<unsigned long long>(g.by_imr),
                   static_cast<unsigned long long>(g.masked_sets), static_cast<unsigned long long>(g.imr_writes),
                   static_cast<unsigned long long>(g.imr_unmasks));
}

// The game's own frames: its flips (a new DISPFB1/DISPFB2 value). TOKYOBUS_CLOCK=frames (a development aid) times
// TOKYOBUS_PRESS, TOKYOBUS_MENU and the shots by these (60 to a second) rather than by the host's clock,
// so that a slow run (the software renderer) and a fast one (the GPU's) reach the same points at the same times.
std::atomic<uint64_t> g_flips{0};
uint64_t g_dispfb[2] = {};
// TOKYOBUS_FPS's: the vertical blanks between flips, counted 1, 2, 3 and 4 or more (under the GS's lock).
uint64_t g_flip_gaps[4] = {}, g_flip_vblank = 0;
// TOKYOBUS_CLOCK=chains: as frames, with the game's frames counted by its VIF1 chains (one a frame) instead of its
// flips: tbg2 never changes DISPFB, so without it its picture clock is the host's, and a run whose host falls behind
// (TOKYOBUS_SPEED, a busy machine) reaches its screens at other pictures than the script's.
const bool g_chain_clock = [] {
    const char* c = std::getenv("TOKYOBUS_CLOCK");
    return c && std::strcmp(c, "chains") == 0;
}();
const bool g_frame_clock = [] {
    const char* c = std::getenv("TOKYOBUS_CLOCK");
    return c && (std::strcmp(c, "frames") == 0 || std::strcmp(c, "chains") == 0);
}();
// A screen that doesn't change isn't flipped (a menu waiting for a button): after a second without a flip the clock
// goes on with the host's, so that a press waiting for that screen comes. (The main loop's thread only.) g_clock_ticks
// is this clock in sixtieths, kept whichever clock TOKYOBUS_CLOCK picks: the "pictures" TOKYOBUS_PRESS's events,
// TOKYOBUS_SHOT_AT and TOKYOBUS_PICTURES count (frame_tools.hpp).
std::atomic<uint64_t> g_clock_ticks{0};
double clock_seconds(std::chrono::steady_clock::time_point start) {
    // (in the machine's time: TOKYOBUS_SPEED times the host's, dev_clock.hpp)
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() * clock_speed();
    static uint64_t last_flips = 0;
    static double last_flip_wall = 0, last_call = 0, idle = 0;
    const uint64_t flips = g_chain_clock ? dmac::starts(dmac::kVif1) : g_flips.load(std::memory_order_relaxed);
    if (flips != last_flips) {
        last_flips = flips;
        last_flip_wall = wall;
    } else if (wall - last_flip_wall > 1.0) {
        idle += wall - std::max(last_call, last_flip_wall + 1.0);
    }
    last_call = wall;
    const double t = static_cast<double>(flips) / 60.0 + idle;
    g_clock_ticks.store(frame_tools::picture_ticks(flips, idle), std::memory_order_relaxed);
    return g_frame_clock ? t : wall;
}

// TOKYOBUS_SHOTS=<prefix> (a development aid): every TOKYOBUS_SHOT_EVERY'th (120) picture presented, or with
// TOKYOBUS_CLOCK=frames the picture after every that many sixtieths of its clock, to <prefix>_<n>.bmp. Headless it is the software
// renderer's picture, with a window the GPU's (at the render resolution).
const auto g_shots = qilin::env_path("TOKYOBUS_SHOTS");
const uint64_t g_shot_every = [] {
    const char* e = std::getenv("TOKYOBUS_SHOT_EVERY");
    uint64_t v = 0;
    return e && frame_tools::number(e, v) && v > 0 ? v : uint64_t{120};
}();
// TOKYOBUS_SHOT_AT=<picture>[,...] (with TOKYOBUS_SHOTS): instead, the game's picture shown when the picture clock
// reaches each of these, to <prefix>_<picture>.bmp (the game's own frame: the software renderer's headless, the GPU
// renderer's with a window; never the window or the desktop).
frame_tools::ShotSchedule g_shot_schedule;
// TOKYOBUS_PICTURES=<n>: the run ends (exit 0) once the picture clock reaches n and the shots asked for are taken, with
// "TOKYOBUS_PICTURES: reached <n>" in the log (tools/check/run_smoke.ps1 looks for it).
uint64_t g_end_picture = 0;
// The shots' files (pictures and TOKYOBUS_SHOT_RAM's dumps) are written on threads of their own, never on the GS's:
// each write ends with a flush to the disk, and with 32 MiB dumps going to the same disk a picture's 0.8 MB waited
// behind them for up to 1.6 s, the GS fell that far behind the game (whose picture clock ran on, so later shots were
// taken late, of older frames) and the run ended with "requested pictures were not captured" (tbg2 at 4:3 with dumps
// every 10 pictures, 2026-12-23). finish_shot_writes() waits for them before the run ends.
std::mutex g_shot_writes_mutex;
std::vector<std::thread> g_shot_writes;
std::filesystem::path shot_path(uint64_t n, const char* extension) {
    char suffix[32];
    std::snprintf(suffix, sizeof suffix, "_%05llu.%s", static_cast<unsigned long long>(n), extension);
    auto path = g_shots;
    path += suffix;
    return path;
}
void write_shot_later(std::filesystem::path path, std::string data) {
    struct Shot {
        std::filesystem::path file;
        std::string bytes;
        void write() const {
            if (!qilin::host::atomic_write(file, bytes)) qilin::rt::fatal("TOKYOBUS_SHOTS: can't write %s", qilin::utf8_path(file).c_str());
        }
    };
    const auto shot = std::make_shared<Shot>(Shot{std::move(path), std::move(data)});
    try {
        const std::lock_guard lk(g_shot_writes_mutex);
        g_shot_writes.emplace_back([shot] { shot->write(); });
        return;
    } catch (const std::exception& e) {
        // A thread (or the list's room) refused: written here instead, slower but not lost, and not an exception
        // ending the GS's thread.
        qilin::rt::log("TOKYOBUS_SHOTS: a writer thread can't be started (%s); %s written here", e.what(), qilin::utf8_path(shot->file).c_str());
    }
    shot->write();
}
void finish_shot_writes() {
    std::vector<std::thread> writes;
    {
        const std::lock_guard lk(g_shot_writes_mutex);
        writes.swap(g_shot_writes);
    }
    for (std::thread& w : writes) w.join();
}
#if defined(TOKYOBUS_WINDOW)
// A window shot (TOKYOBUS_MENU's window_shot), written at once beside any of the same name.
void publish_window_shot(std::string_view bmp, uint64_t n) {
    const auto path = shot_path(n, "bmp");
    if (qilin::host::atomic_write_unique(path, [&](std::FILE* f) { return std::fwrite(bmp.data(), 1, bmp.size(), f) == bmp.size(); }).empty())
        qilin::rt::fatal("TOKYOBUS_SHOTS: can't write %s", qilin::utf8_path(path).c_str());
}
#endif

// TOKYOBUS_SHOT_RAM=1 (with TOKYOBUS_SHOT_AT): with each picture saved, RDRAM to <prefix>_<picture>.ram too (32 MiB
// each), so that a game's state can be compared between pictures of one run (copied while the EE runs on: a word or
// two may be one frame newer than the rest). Set by run() once the machine exists. The copy is taken on the thread
// that saves the picture (the GS's), the file written later as the pictures are.
const uint8_t* g_shot_ram = nullptr;

template<class ReadPicture>
void save_due_shots(uint64_t presented, ReadPicture read) {
    if (g_shots.empty()) return;
    const uint64_t tick = g_clock_ticks.load(std::memory_order_relaxed);
    const uint64_t periodic = g_frame_clock ? tick : presented;
    auto key = g_shot_schedule.due(tick, periodic, g_shot_every);
    if (!key) return;

    uint32_t width = 0, height = 0;
    const auto rgba = read(width, height);
    const std::string bmp = frame_tools::encode_bmp(rgba, width, height);
    if (bmp.empty()) return;  // Leave the requests pending for the next valid render.
    do {
        write_shot_later(shot_path(*key, "bmp"), bmp);
        if (g_shot_ram) write_shot_later(shot_path(*key, "ram"), std::string(reinterpret_cast<const char*>(g_shot_ram), qilin::rt::ee::kRamSize));
        g_shot_schedule.saved(*key);
        key = g_shot_schedule.due(tick, periodic, g_shot_every);
    } while (key);
}

// TOKYOBUS_PRESS (frame_tools.hpp; headless: a pad in port 1; with a window too, added to the player's input): events
// by picture when it has an '@' (the DualShock 2's buttons, pressures and sticks, and the steering wheel), else the
// older buttons held between two times in seconds (see TOKYOBUS_CLOCK).
struct Script {
    frame_tools::InputScript events;
    std::vector<frame_tools::TimedPress> timed;
};
Script read_script() {
    Script script;
    const char* text = std::getenv("TOKYOBUS_PRESS");
    if (!text) return script;
    const std::string_view t = text;
    const std::string error = t.find('@') != t.npos ? script.events.load(t) : frame_tools::parse_timed_presses(t, script.timed);
    if (!error.empty()) qilin::rt::fatal("%s", error.c_str());
    return script;
}
void apply_script(const Script& script, double seconds, PadState& pad) {
    frame_tools::apply_timed_presses(script.timed, seconds, pad);
    script.events.apply(g_clock_ticks.load(std::memory_order_relaxed), pad);
}
// TOKYOBUS_POKE=<address>=<byte>@<picture>[,...] (a development aid for scripted test runs, not a setting; address and
// byte in hex): the byte written into the EE's RAM once the picture clock reaches the picture. It reaches screens a
// short run can't, for their shots: tbg2's scene manager takes its next scene from 0x2a6796 (docs/machine.md).
// (Written from the host's thread while the EE runs: the game may see it a frame late.)
struct Poke {
    uint32_t address = 0;
    uint8_t value = 0;
    uint64_t at = 0;
    bool done = false;
};
std::vector<Poke> g_pokes;
uint8_t* g_poke_ram = nullptr;
void read_pokes() {
    const char* text = std::getenv("TOKYOBUS_POKE");
    if (!text) return;
    const std::string_view all = text;
    size_t from = 0;
    while (from <= all.size()) {
        const size_t comma = std::min(all.find(',', from), all.size());
        const std::string item(all.substr(from, comma - from));
        from = comma + 1;
        if (item.empty()) continue;
        unsigned long address = 0, value = 0;
        unsigned long long at = 0;
        char rest = 0;
        if (std::sscanf(item.c_str(), "%lx=%lx@%llu%c", &address, &value, &at, &rest) != 3 || address >= qilin::rt::ee::kRamSize || value > 0xff)
            qilin::rt::fatal("TOKYOBUS_POKE: \"%s\" is not <address>=<byte>@<picture> (hex, hex, a whole number; the address in RAM)", item.c_str());
        g_pokes.push_back({static_cast<uint32_t>(address), static_cast<uint8_t>(value), at, false});
    }
}
void apply_pokes() {
    if (!g_poke_ram) return;
    const uint64_t tick = g_clock_ticks.load(std::memory_order_relaxed);
    for (Poke& p : g_pokes) {
        if (p.done || tick < p.at) continue;
        g_poke_ram[p.address] = p.value;
        p.done = true;
        qilin::rt::log("TOKYOBUS_POKE: 0x%x = 0x%02x at picture %llu", p.address, p.value, static_cast<unsigned long long>(tick));
    }
}
#if defined(TOKYOBUS_WINDOW)
// QILIN_LOSE_DEVICE=<picture>[,<picture>...] (tests): once that many pictures were composed, the driver's answer to
// the next work of the thread that draws is taken for a lost device.
void lose_device_if_asked(uint64_t picture) {
    static std::vector<uint64_t> at = [] {
        std::vector<uint64_t> pictures;
        const char* value = std::getenv("QILIN_LOSE_DEVICE");
        for (std::string_view all = value ? value : ""; !all.empty();) {
            const size_t comma = all.find(',');
            uint64_t one = 0;
            if (!frame_tools::number(all.substr(0, comma), one) || (!pictures.empty() && one <= pictures.back()))
                qilin::rt::fatal("QILIN_LOSE_DEVICE: ordered picture numbers, <picture>[,<picture>...]");
            pictures.push_back(one);
            all = comma == all.npos ? std::string_view{} : all.substr(comma + 1);
        }
        return pictures;
    }();
    if (at.empty() || picture < at.front()) return;
    at.erase(at.begin());
    qilin::host::lose_device_for_test(0);
}
#endif
// TOKYOBUS_PICTURES's end: true once (the run is to end now).
bool end_reached(double wall) {
    if (!g_end_picture) return false;
    const uint64_t tick = g_clock_ticks.load(std::memory_order_relaxed);
    if (tick < g_end_picture) return false;
    if (g_shot_schedule.pending()) {
        // Allow the clock to reach later requested pictures. Once it stalls or reaches the last
        // request, give the renderer five seconds to provide the missing readbacks.
        // (A shot saved is progress too: the clock reaches the last request before a renderer still behind the game
        // has taken them, and five seconds from there declared one still working through its frames stuck.)
        static double last_progress_at = wall;
        static uint64_t last_progress = 0;
        static size_t last_saved = 0;
        const uint64_t progress = std::min(tick, g_shot_schedule.last_exact());
        const size_t saved = g_shot_schedule.saved_count();
        if (progress > last_progress || saved > last_saved) {
            last_progress = progress, last_saved = saved;
            last_progress_at = wall;
        }
        if (wall - last_progress_at < 5.0) return false;
        qilin::rt::fatal("TOKYOBUS_SHOT_AT: requested pictures were not captured before the run timed out");
    }
    static bool said = false;
    if (said) return false;
    said = true;
    qilin::rt::log("TOKYOBUS_PICTURES: reached %llu", static_cast<unsigned long long>(g_end_picture));
    return true;
}

// TOKYOBUS_TRACE_GIF=1: every transfer to the GS (path, size, first qword) in the log (a development aid).
const bool g_trace_gif = env_on("TOKYOBUS_TRACE_GIF");
void trace_gif(int path, std::span<const U128> q) {
    const uint32_t* w = q.empty() ? nullptr : reinterpret_cast<const uint32_t*>(q.data());
    qilin::rt::log("gif: path %d, %zu qwords: %08x %08x %08x %08x", path, q.size(), w ? w[0] : 0, w ? w[1] : 0, w ? w[2] : 0,
                   w ? w[3] : 0);
}

// The GS on its own thread (TOKYOBUS_GS_SYNC=1: not): GIF packets (PATH1's XGKICKs, PATH2's DIRECT, PATH3) are
// copied into a queue the GS thread takes in order, so the VU program that sends them goes on meanwhile, as the
// console's GS draws while VU1 computes. What the guest reads or sets of the GS besides (its registers, SetGsCrt, a
// readback) first waits until the packets queued before it are done (gs_wait()), then holds g_gs_mutex: the GS sees
// the same calls in the same order as without the thread. The vertical blank and the window's calls only lock, as
// before (they came between packets at any time already).
class GsThread {
public:
    explicit GsThread(Gs& gs) : gs_(gs) {
        // (A host thread as the game's are, thread_host.hpp: a stack of their size, and on Linux and macOS a signal
        // stack, so that a fault in the renderer's code is reported rather than ending the game without a word.)
        GuestThread t([this] {
            (void)qilin::host::raise_this_thread(qilin::host::ThreadRole::game);
            main();
        });
        t.detach();  // as the game's threads: it runs until the process ends
    }

    // The GS's picture at a vertical blank (Gs::vblank_picture: composed and presented), in order with the packets: on
    // the clock thread it waited for the GS's lock behind a long packet and then presented, and the vertical blank
    // interrupt came late with it (164 ms at tbg1's first GPU frames, 8-50 ms at each software-composed blank before
    // them). The blank's state (the field, VSINT) is the clock thread's still (Gs::vblank_signal).
    void post_vsync() { post(kVsyncItem, {}, false); }

    void post(int path, std::span<const U128> q, bool path1_2d) {
        std::unique_lock lk(m_);
        std::vector<U128> v;
        if (!free_.empty()) {
            v = std::move(free_.back());
            free_.pop_back();
        }
        v.assign(q.begin(), q.end());
        items_.push_back({path, path1_2d, std::move(v)});
        ++posted_;
        if (path == kVsyncItem) {
            ++vsyncs_posted_;
            backlog_max_ = std::max(backlog_max_, vsyncs_posted_ - vsyncs_done_.load(std::memory_order_relaxed));
        }
        if (idle_) {
            lk.unlock();
            work_.notify_one();
        }
    }

    // Until every packet posted before is done (on the GS thread itself: nothing to wait for).
    void wait() {
        if (std::this_thread::get_id() == id_.load(std::memory_order_acquire)) return;
        std::unique_lock lk(m_);
        const uint64_t want = posted_;
        if (done_ >= want) return;
        ++waiters_;
        done_cv_.wait(lk, [&] { return done_ >= want; });
        --waiters_;
    }
    // The most vertical blanks' pictures queued and not yet made at once (TOKYOBUS_IOP_TIMES' line at the end).
    uint64_t backlog_max() {
        const std::lock_guard lk(m_);
        return backlog_max_;
    }

private:
    static constexpr int kVsyncItem = -1;  // (an Item's path: the vertical blank, no packet)
    struct Item {
        int path;
        bool path1_2d;  // Gs::gif_path's: taken at the XGKICK, not when the GS gets to the packet
        std::vector<U128> q;
    };

    void main() {
        id_.store(std::this_thread::get_id(), std::memory_order_release);
        profile_host_thread("GS");
        std::vector<Item> batch;
        for (;;) {
            {
                std::unique_lock lk(m_);
                for (auto& it : batch) free_.push_back(std::move(it.q));
                batch.clear();
                if (items_.empty()) {
                    idle_ = true;
                    work_.wait(lk, [&] { return !items_.empty(); });
                    idle_ = false;
                }
                batch.swap(items_);
            }
            for (size_t k = 0; k < batch.size(); ++k) {
                if (batch[k].path == kVsyncItem) {
                    {
                        const std::lock_guard g(g_gs_mutex);
                        gs_.vblank_picture();
                    }
                    vsyncs_done_.fetch_add(1, std::memory_order_relaxed);
                    item_done();
                    continue;
                }
                {
                    const std::lock_guard g(g_gs_mutex);
                    if (g_trace_gif) trace_gif(batch[k].path, batch[k].q);
                    gs_.gif_path(batch[k].path, batch[k].q, batch[k].path1_2d);
                }
                item_done();
            }
        }
    }

    void item_done() {
        std::unique_lock lk(m_);
        ++done_;
        if (waiters_) {
            lk.unlock();
            done_cv_.notify_all();
        }
    }

    Gs& gs_;
    std::atomic<std::thread::id> id_{};
    std::mutex m_;
    std::condition_variable work_, done_cv_;
    std::vector<Item> items_;
    std::vector<std::vector<U128>> free_;
    uint64_t posted_ = 0, done_ = 0;
    uint64_t vsyncs_posted_ = 0, backlog_max_ = 0;
    std::atomic<uint64_t> vsyncs_done_{0};
    unsigned waiters_ = 0;
    bool idle_ = false;
};

GsThread* g_gs_thread = nullptr;  // null: TOKYOBUS_GS_SYNC=1 (or not made yet)
// The IOP, for the end (the exit and a fatal stop wait for a save its host thread is making durable): null before it's made.
std::atomic<iop::Iop*> g_exit_iop{nullptr};
// Every host task handed to the IOP's host thread so far done (a memory card save written and renamed into place), for
// at most `limit`: the process ending cut a save the player had just made off part way, and the card kept the old one.
void wait_for_iop_saves(std::chrono::milliseconds limit) {
    iop::Iop* const io = g_exit_iop.load(std::memory_order_acquire);
    if (!io) return;
    const auto until = std::chrono::steady_clock::now() + limit;
    bool done = false;
    // (The game ends, or stops with an error: a disc read ahead of the saves waits for nobody any more. In steps, as one may
    // begin to wait just now.)
    do disc_wait().end();
    while (!(done = io->wait_host_done(std::chrono::milliseconds(100))) && std::chrono::steady_clock::now() < until);
    if (!done) qilin::rt::log("IOP: its host work (a save?) still running at the end");
}

void gs_wait() {
    if (g_gs_thread) g_gs_thread->wait();
}

// TOKYOBUS_IOP_TIMES: a guest thread's CSR reads, and the machine time they spent waiting for the GS thread.
std::atomic<uint64_t> g_csr_reads{0}, g_csr_wait_ns{0};
// ... and the GS register writes the interrupts' handlers made, and their waits.
std::atomic<uint64_t> g_irq_gs_writes{0}, g_irq_gs_write_wait_ns{0};

// gs_wait for a register access, and with TOKYOBUS_IOP_TIMES a wait of 8 ms or more logged with what waited. Returns
// the machine time waited (0 without TOKYOBUS_IOP_TIMES).
int64_t gs_wait_for(const char* what, uint32_t address) {
    if (!g_gs_thread) return 0;
    const bool timed = iop::host_times_on();
    const int64_t t0 = timed ? now_ns() : 0;
    g_gs_thread->wait();
    if (!timed) return 0;
    const int64_t waited = now_ns() - t0;
    if (waited >= 8'000'000)
        qilin::rt::log("gs: a %s of %08x waited %.2f ms for the GS thread at %.3f s (machine time)", what, address,
                       static_cast<double>(waited) / 1e6, static_cast<double>(now_ns()) / 1e9);
    return waited;
}

// A GIF transfer: queued for the GS thread, or done here. `path1_2d`: Gs::gif_path's.
void gs_post(Gs& gs, int path, std::span<const U128> q, bool path1_2d = false) {
    if (g_gs_thread) return g_gs_thread->post(path, q, path1_2d);
    const std::lock_guard lk(g_gs_mutex);
    if (g_trace_gif) trace_gif(path, q);
    gs.gif_path(path, q, path1_2d);
}

// The HUD's place on a widened picture (RendererOptions::hud, gs.hpp) from the settings'.
void set_hud(RendererOptions& o, const RenderSettings& r) {
    o.hud = r.hud == HudMode::edges ? 1u : r.hud == HudMode::stretched ? 2u : 0u;
    o.hud_inset_x = r.hud_inset_x;
    o.hud_inset_y = r.hud_inset_y;
}

// TOKYOBUS_WAV's file: 16-bit stereo at 48 kHz, its header's sizes written when it is closed.
class WavFile {
public:
    explicit WavFile(const std::filesystem::path& path) {
        if (path.empty()) return;
        f_ = qilin::open_file(path, "wb");
        if (!f_) qilin::rt::fatal("TOKYOBUS_WAV: can't write %s", qilin::utf8_path(path).c_str());
        const auto header = frame_tools::wav_header(0).value();
        if (std::fwrite(header.data(), 1, header.size(), f_) != header.size())
            qilin::rt::fatal("TOKYOBUS_WAV: can't write the WAV header");
    }
    void write(const int16_t* lr, size_t frames) {
        const std::lock_guard lk(m_);
        if (!f_) return;
        if (frames > frame_tools::kMaxWavFrames - frames_) qilin::rt::fatal("TOKYOBUS_WAV: exceeded the RIFF size limit");
        if (std::fwrite(lr, sizeof(int16_t) * 2, frames, f_) != frames)
            qilin::rt::fatal("TOKYOBUS_WAV: can't write the PCM samples");
        frames_ += frames;
    }
    void close() {
        const std::lock_guard lk(m_);
        if (!f_) return;
        const auto header = frame_tools::wav_header(frames_).value();
        const bool header_written = std::fseek(f_, 0, SEEK_SET) == 0 && std::fwrite(header.data(), 1, header.size(), f_) == header.size();
        const int closed = std::fclose(f_);
        f_ = nullptr;
        if (!header_written || closed != 0) qilin::rt::fatal("TOKYOBUS_WAV: can't finish the capture");
    }

private:
    std::mutex m_;
    std::FILE* f_ = nullptr;
    uint64_t frames_ = 0;
};

#if defined(TOKYOBUS_WINDOW)
// The phone or tablet is hot, or told to save its battery ([performance] ease_off): asked every few seconds.
#if defined(__ANDROID__) || defined(QILIN_IOS)
bool ease_off_now() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next{};
    static bool hot = false, saving = false;
    if (const auto now = clock::now(); now >= next) {
        next = now + std::chrono::seconds(5);
        const bool h = qilin::host::hot_after(hot, qilin::host::thermal_status()), s = qilin::host::power_saving();
        if (h != hot) qilin::rt::log("the device %s", h ? "is hot: the console's own pace and no extras until it has cooled (ease_off)" : "has cooled");
        if (s != saving) qilin::rt::log("the device %s", s ? "saves its battery: the console's own pace and no extras meanwhile (ease_off)" : "no longer saves its battery");
        hot = h, saving = s;
    }
    return hot || saving;
}
#else
constexpr bool ease_off_now() { return false; }
#endif

// What a report needs of the computer: no names of the player's, no folders.
void log_computer(qilin::host::Display& display, const Settings& settings) {
    qilin::rt::log("computer: %s, %d threads, %d MB of memory", SDL_GetPlatform(), SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM());
    std::string layers;
    for (const std::string& layer : display.gpu().layers) layers += (layers.empty() ? "" : ", ") + layer;
    qilin::rt::log("graphics: %s, %s; Vulkan layers of other programs: %s", display.device_name().c_str(), display.gpu().driver.c_str(),
                   layers.empty() ? "none" : layers.c_str());
    qilin::rt::log("settings changed from the defaults: %s", changed_settings(settings).c_str());
}

#if defined(_WIN32)
// Why the game stops, in a box where the player would see no message of it (started by a double click: the window
// vanished without a word). Nothing under the launcher, which shows the messages itself.
void show_stop(const char* reason) {
    const std::string text = std::string(reason) + "\n\nIts messages are in " + qilin::utf8_path(qilin::host::user_folder() / "tokyobus.log") + ".";
    qilin::host::show_stop_reason("Tokyo Bus Guide", text.c_str());
}
#endif
#endif

}  // namespace

int run(int argc, char** argv) {
    report_uncaught();
    qilin::host::watch_memory();  // (an allocation refused is tried again for a moment)
    const qilin::CommandLine command_line(argc, argv);
    argc = command_line.count();
    argv = command_line.values();
    const GameInfo& game = this_game();
    // The log's first line: which build this is.
    qilin::rt::set_build(game.title, TOKYOBUS_VERSION);
    // A fatal stop just after F3, F11 or the menu changed the settings: they are written first (for at most 2 s).
    qilin::rt::set_before_fatal_end([] {
        (void)qilin::host::wait_for_file_writes(std::chrono::seconds(2));
        wait_for_iop_saves(std::chrono::seconds(2));
    });
#if defined(TOKYOBUS_WINDOW)
    // The host layer's fatal errors (Vulkan, SDL, the sound device) go through rt::fatal: into the log too, with the
    // build's line.
    qilin::host::set_fatal_handler([](const char* message) { qilin::rt::fatal("%s", message); });
#endif
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <disc image (.iso, .bin or .cue)>\n", argv[0]);
        return 2;
    }
    set_command_line(argc, argv);  // (the menu's "Restore and restart")
#if defined(TOKYOBUS_WINDOW)
    qilin::host::set_app_name(game.game == iop::Game::kTbg1 ? "tokyobus1" : "tokyobus2");
#if defined(_WIN32)
    if (!env_on("TOKYOBUS_HEADLESS")) qilin::rt::set_fatal_hook(show_stop);
    qilin::host::report_c_library_stops([](const char* what) { report_stop(what); });
#else
    qilin::host::prepare_signal_reports();
#endif
    const std::filesystem::path folder = qilin::host::user_folder();
    // One copy to a folder, before anything in it is written (the log first): two would overwrite each other's settings,
    // memory card and log. (A few seconds' wait: a restart's new copy waits here for the old one to end.)
    if (!qilin::host::lock_user_folder(5000)) {
        const std::string text = std::string(game.title) +
                                 " is already running with this data folder:\n" + qilin::utf8_path(folder) +
                                 "\n\nClose the other copy first (two would overwrite each other's settings, memory card and log).";
        std::fprintf(stderr, "tokyobus_%s: %s\n", game.key, text.c_str());
        if (!env_on("TOKYOBUS_HEADLESS")) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Already running", text.c_str(), nullptr);
        return 3;
    }
#else
    const std::filesystem::path folder = std::filesystem::current_path();  // (a build without the host layer)
#endif
    const RunEnd last_run = keep_last_log(folder);
    std::FILE* log = qilin::open_file(folder / "tokyobus.log", "w");
    const int log_error = errno;  // (before anything else can change it)
    qilin::rt::set_log_file(log);
    // (Without the file, a problem report has nothing to attach: said where the messages still go.)
    if (!log)
        qilin::rt::log("the log %s can't be written (%s): messages go to the console only",
                       qilin::utf8_path(folder / "tokyobus.log").c_str(), std::strerror(log_error));
    if (last_run == RunEnd::error) qilin::rt::log("the last run ended with an error: its log is tokyobus.old.log");
#if !defined(__ANDROID__) && !defined(QILIN_IOS)  // (there the system ends every app left alone for long)
    if (last_run == RunEnd::unexplained)
        qilin::rt::log("the last run ended without a word: no crash, the system or someone ended it (no memory left, the power, a task "
                       "manager). Its log is tokyobus.old.log");
#endif
#if defined(TOKYOBUS_WINDOW)
    qilin::host::raise_through_desktop();
#endif
    run_above_background();  // (before the game's threads start: they take the process's priority)
    use_fine_timers();
    // TOKYOBUS_TRACE=<first blank>-<last blank> (trace.hpp, a development aid): the kernel's calls, the threads' waits,
    // the DMA transfers and the pictures to trace.bin. (Nothing called this: the switch recorded nothing.)
    trace::start();
    trace::set_call_namer(kernel::syscall_trace_name);
    // A restore asked for from the menu (save_history.hpp): before the memory card is read.
    std::string restore_problem;
    if (!apply_save_restore(folder, restore_problem)) {
        const auto card = card_folder_of(folder);
        std::error_code ec;
        const auto aside = std::filesystem::symlink_status(card.parent_path() / "card0.old", ec);
        if (aside.type() != std::filesystem::file_type::not_found && !std::filesystem::is_directory(std::filesystem::symlink_status(card, ec)))
            qilin::rt::fatal("saves: %s. The game stopped before opening a new memory card.", restore_problem.c_str());
        qilin::rt::log("saves: restore warning: %s", restore_problem.c_str());
    }
    std::vector<std::string> problems;
    set_settings_game(game.game == iop::Game::kTbg2 ? SettingsGame::tbg2 : SettingsGame::tbg1);  // (its defaults)
    Settings settings = load_settings(folder, &problems);
    for (const std::string& pr : problems) qilin::rt::log("settings: %s", pr.c_str());
    const std::string disc = argv[1];

    // The boot ELF, off the disc.
    bool found = false;
    const std::vector<uint8_t> cnf_bytes = read_disc_file(disc, "SYSTEM.CNF", found);
    if (!found) qilin::rt::fatal("%s has no SYSTEM.CNF: not a PlayStation 2 disc", disc.c_str());
    std::string elf_name;
    try {
        elf_name = qilin::parse_system_cnf(cnf_bytes).elf.substr(1);  // the parser returns a rooted ISO path
    } catch (const std::runtime_error& e) {
        qilin::rt::fatal("%s: %s", disc.c_str(), e.what());
    }
    if (elf_name != game.elf) {
        // The other game's disc: say which program plays it (the launcher and the .bat pick it from the disc).
        for (const GameInfo& other : kGames)
            if (elf_name == other.elf)
                qilin::rt::fatal("%s is %s's disc (%s): this is tokyobus_%s, for %s. Start tokyobus_%s with it instead.",
                                 disc.c_str(), other.title, other.release, game.key, game.title, other.key);
    }
    const std::vector<uint8_t> elf = read_disc_file(disc, elf_name, found);
    if (!found || elf.size() != game.elf_size)
        qilin::rt::fatal("%s's %s is not the version this program was made from (%zu bytes, expected %zu): it needs %s %s",
                         disc.c_str(), elf_name.c_str(), elf.size(), game.elf_size, game.title, game.release);
    if (const std::string hash = qilin::sha256_hex(elf); hash != game.elf_sha256)
        qilin::rt::fatal("%s's %s has SHA-256 %s. The executable expected by this build of %s has SHA-256 %s.",
                         disc.c_str(), elf_name.c_str(), hash.c_str(), game.title, game.elf_sha256);

    Machine& m = machine();
    m.boot = m.load_elf(elf);
    m.boot.name = "cdrom0:\\" + elf_name + ";1";
    m.set_functions(kEeFunctions, kEeFunctionCount);
    m.set_code_map(std::span<const uint32_t[2]>(kEeCodeAreas, kEeCodeAreaCount),
                   std::span<const uint32_t[2]>(kEePatchedEntries, kEePatchedEntryCount));
    // The functions the port runs in place of the game's (frame_rate.hpp: tbg2's frame rate).
    m.set_port_entries(std::span<const uint32_t>(kEePortEntries, kEePortEntryCount));
    install_frame_rate(game.key);
    install_game_waits(game.key);
    set_game_frame_rate(settings.game_frame_rate);
    qilin::rt::log("tokyobus_%s: %s, entry %08x, gp %08x, %zu lifted functions, %zu VU programs", game.key, m.boot.name.c_str(),
                   m.boot.entry, m.boot.gp, kEeFunctionCount, kVuProgramCount);

    FaultContext fc;
    fc.guest_base = m.ram();
    if (env_on("TOKYOBUS_SHOT_RAM")) g_shot_ram = m.ram();
    read_pokes();
    if (!g_pokes.empty()) g_poke_ram = m.ram();
    fc.guest_size = qilin::rt::ee::kRamSize;
    fc.functions = std::span<const qilin::rt::ee::FunctionEntry>(kEeFunctions, kEeFunctionCount);
#if defined(TOKYOBUS_WINDOW)
    fc.describe_host = []([[maybe_unused]] int signal, const void* info, [[maybe_unused]] const void* context, char* out, size_t size) {
#if defined(_WIN32)
        qilin::host::describe_exception(info, out, size);
#else
        qilin::host::describe_signal(signal, static_cast<const siginfo_t*>(info), context, out, size);
#endif
    };
#endif
    report_faults(fc);

    Ports& p = m.ports();

    // Part F: the GS (on the GPU with a window; the software path headless).
    Gs gs;
    const RenderSettings rs = render_settings_of(settings, 0.0f);
    // Widescreen (widescreen.hpp): the game's projection widened, and the GS told, only where the game has a patch.
    Widescreen wide(game.key);
    wide.set_factor(rs.widescreen);
    wide.set_draw_distance(rs.draw_distance);
    gs.options.widescreen = wide.factor();
    set_hud(gs.options, rs);
    gs.options.flat_paths = wide.supported();  // (tbg1: all of its 3D through VU1)
    gs.options.sprite_classifier = [&wide](int32_t x0, int32_t x1, uint32_t fbp) { return wide.sprite_keeps_shape(x0, x1, fbp); };
    gs.options.resolution = rs.scale;
    gs.options.anisotropy = rs.anisotropy;
    gs.options.bilinear = settings.smooth;
    gs.on_interrupt = [] { intc::raise(intc::kGs); };
    gs.on_present = [](const Gs::Frame& f) {  // (the software path)
        const uint64_t n = g_frames.fetch_add(1, std::memory_order_relaxed) + 1;
        trace::note(trace::Kind::Frame, 0, static_cast<uint32_t>(n));
        save_due_shots(n, [&](uint32_t& width, uint32_t& height) -> std::span<const uint8_t> {
            width = f.width;
            height = f.height;
            const uint64_t pixels = uint64_t{width} * height;
            if (!f.rgba || pixels > SIZE_MAX / 4) return {};
            return {f.rgba, static_cast<size_t>(pixels) * 4};
        });
    };
    if (!env_on("TOKYOBUS_GS_SYNC")) g_gs_thread = new GsThread(gs);  // never freed: it runs until the end
    p.gs_write = [&gs](uint32_t a, uint64_t v) {
        const int64_t waited = gs_wait_for("write", a);
        if (kernel::at_interrupt_level()) {
            g_irq_gs_writes.fetch_add(1, std::memory_order_relaxed);
            g_irq_gs_write_wait_ns.fetch_add(static_cast<uint64_t>(waited), std::memory_order_relaxed);
        }
        const std::lock_guard lk(g_gs_mutex);
        if (const uint32_t r = a & 0x1FF0; r == 0x70 || r == 0x90) {  // DISPFB1/2: a flip when it changes
            uint64_t& was = g_dispfb[r == 0x90];
            if (v != was) {
                g_flips.fetch_add(1, std::memory_order_relaxed);
                const uint64_t vb = kernel::stats().vblanks;
                if (vb > g_flip_vblank) ++g_flip_gaps[std::min<uint64_t>(vb - g_flip_vblank, 4) - 1];
                g_flip_vblank = vb;
            }
            was = v;
        }
        gs.write_privileged(a, v);
    };
    p.gs_read = [&gs](uint32_t a) {
        // CSR (tbg1's vertical blank handler reads it at every blank, and its game thread waits on it): without the
        // GS's lock. At the interrupt's level without waiting for the packets queued either, as the console's GS
        // answers at once: the handler held the clock thread behind the GS's backlog (the software picture's 20-40 ms
        // a blank, 86-91 ms at the first GPU frames) and the next blanks came that late. A guest thread's read still
        // sees the packets before it done (SIGNAL, FINISH), as without the GS thread. (Waiting only for the packets
        // that set SIGNAL or FINISH was measured on tbg1's title, 2026-12-24: 358 -> 329 ms of the game thread's CSR
        // waits, the long ones unchanged, as its frames end in FINISH: its waits are for that, so it isn't done.)
        if ((a & 0x1FF0) == 0x1000) {
            if (!kernel::at_interrupt_level()) {
                const int64_t waited = gs_wait_for("read", a);
                g_csr_reads.fetch_add(1, std::memory_order_relaxed);
                g_csr_wait_ns.fetch_add(static_cast<uint64_t>(waited), std::memory_order_relaxed);
            }
            return gs.csr();
        }
        gs_wait_for("read", a);
        const std::lock_guard lk(g_gs_mutex);
        return gs.read_privileged(a);
    };
    p.gif = [&gs](int path, std::span<const U128> q) { gs_post(gs, path, q); };
    p.gs_readback = [&gs](std::span<U128> out) {
        gs_wait();
        const std::lock_guard lk(g_gs_mutex);
        return gs.read_transfer(out);
    };
    p.set_crt = [&gs](int interlaced, int mode, int field) {
        // SetGsCrt: SMODE1/SMODE2 as the kernel sets them for the mode (NTSC 2, PAL 3): the GS takes the mode from
        // SMODE2's INT/FFMD here; the display's size comes from DISPLAY1/2 the game writes.
        gs_wait();
        const std::lock_guard lk(g_gs_mutex);
        gs.write_privileged(0x12000020, (interlaced ? 1u : 0u) | (field ? 2u : 0u));  // SMODE2
        if (mode != 2 && mode != 3) qilin::rt::log("SetGsCrt: mode %d (not NTSC or PAL)", mode);
    };
    p.vblank = [&gs] {
        profile_vblank(kernel::stats().vblanks);
        hold_while_paused(HoldPoint::vertical_blank);  // the menu open: the game's frames stop here
        if (g_gs_thread) {
            gs.vblank_signal();
            g_gs_thread->post_vsync();
        } else {
            const std::lock_guard lk(g_gs_mutex);
            gs.vsync();
        }
        g_iop_vsync.store(true, std::memory_order_release);
    };

    // Part E: the VUs.
    VuUnits vus(std::span<const qilin::rt::vu::ProgramEntry>(kVuPrograms, kVuProgramCount));
    // TOKYOBUS_VU_REPLAY=<file> (a development aid, docs/vu.md): TOKYOBUS_VU_RECORD's runs again with this build's
    // translations, compared bit for bit; then the program ends (0: all the same).
    if (const char* replay = std::getenv("TOKYOBUS_VU_REPLAY")) {
        const int bad = vus.replay(replay);
        if (bad < 0) qilin::rt::fatal("TOKYOBUS_VU_REPLAY: can't read %s", replay);
        return bad ? 1 : 0;
    }
    // (Whether the packet is 2D, the HUD's, as VU1 knows it now: widescreen.hpp's vu1_flat.)
    vus.gif = [&gs, &wide](std::span<const U128> q) { gs_post(gs, 1, q, wide.supported() && wide.vu1_flat()); };
    for (unsigned u = 0; u < 2; ++u) {
        p.vu_data[u] = vus.data(u);
        p.vu_code[u] = vus.code(u);
        Vif& v = vif(u);
        v.data = vus.data(u);
        v.code = vus.code(u);
        v.data_bytes = u ? 16384u : 4096u;
        v.code_bytes = vus.code_bytes(u);
    }
    p.vu_run = [&vus, &wide](unsigned unit, uint32_t pc) {
        vus.run(unit, pc == kVuContinue ? kVuRunContinue : pc);
        if (pc != kVuContinue) wide.after_vu_run(vus.vu(unit), unit, pc);
    };
    p.vu_code_written = [&vus](unsigned unit, uint32_t address, uint32_t bytes) { vus.code_written(unit, address, bytes); };
    p.vu_tops = [&vus](unsigned unit, uint32_t itop, uint32_t top) { vus.tops(unit, itop, top); };

    // Part G: the IOP's services.
    iop::Config ic;
    ic.game = game.game;
    ic.disc = qilin::native_path(disc);
    ic.memory_cards = card_folder_of(folder).parent_path();  // (named as the history names it)
    ic.time_zone = settings.time_zone;  // the console's clock ([console] time_zone)
    // The IOP's host thread (iop.hpp, Config): TOKYOBUS_IOP_HOST_THREAD=0 does the disc reads and the card's work
    // inside the call again; TOKYOBUS_IOP_HOST_WAIT=1 keeps the thread but has every answer wait for it at its time.
    const auto env_flag = [](const char* name, bool otherwise) {
        const char* e = std::getenv(name);
        if (!e || !*e) return otherwise;
        if (std::strcmp(e, "0") == 0) return false;
        if (std::strcmp(e, "1") == 0) return true;
        qilin::rt::fatal("%s=%s: 0 or 1", name, e);
    };
    ic.host_thread = env_flag("TOKYOBUS_IOP_HOST_THREAD", true);
    ic.host_wait = env_flag("TOKYOBUS_IOP_HOST_WAIT", false);
    iop::Host ih;
    ih.ee_ram = m.ram();
    ih.sif0_irq = [](void*) { intc::dma_done(dmac::kSif0); };
    ih.now = [](void*) { return static_cast<uint64_t>(static_cast<double>(now_ns()) * (kEeClock / 1e9)); };
    iop::Iop iop(ic, ih);
    g_exit_iop.store(&iop, std::memory_order_release);
    // The card copied into the saves' history before its first change in this run (a save cut short can be undone from
    // the menu). A copy that can't be made refuses the change: the game says its save failed.
    iop.memory_cards().set_tell_player([](const std::string& text) {
        const std::lock_guard lk(g_card_notice_mutex);
        g_card_notice = text;
    });
    iop.memory_cards().set_before_change([&folder] {
        std::string error;
        if (backup_card(folder, error)) return true;
        qilin::rt::log("saves: the memory card can't be copied before it changes (%s): the change is refused", error.c_str());
        return false;
    });
    p.sif_read = [&iop](uint32_t a) {
        const std::lock_guard lk(g_iop_mutex);
        return iop.sif_reg_read(a);
    };
    p.sif_write = [&iop](uint32_t a, uint32_t v) {
        const std::lock_guard lk(g_iop_mutex);
        iop.sif_reg_write(a, v);
    };
    p.sif_set_dma = [&iop](uint32_t list, uint32_t count) {
        const std::unique_lock lk = lock_iop("guest SIF wait");
        return static_cast<uint32_t>(iop.sif_set_dma(list, count));
    };
    p.sif_dma_stat = [&iop](uint32_t id) {
        const std::lock_guard lk(g_iop_mutex);
        return iop.sif_dma_stat(static_cast<int32_t>(id));
    };
    p.sif_set_reg = [&iop](uint32_t reg, uint32_t v) {
        const std::lock_guard lk(g_iop_mutex);
        iop.sif_set_reg(reg, v);
    };
    p.sif_get_reg = [&iop](uint32_t reg) {
        const std::lock_guard lk(g_iop_mutex);
        return iop.sif_get_reg(reg);
    };
    p.sif_set_dchain = [&iop] {
        const std::lock_guard lk(g_iop_mutex);
        iop.sif_set_dchain();
    };

    // Part H: the sound modules, on the IOP before the game loads any.
    sound::SoundModules sound_modules(iop);
    sound_modules.install();
    p.iop_poll = [&iop] {
        const std::unique_lock lk = lock_iop("poll wait");
        if (g_iop_vsync.exchange(false, std::memory_order_acq_rel)) iop.vsync();
        iop.poll();
    };
    p.iop_next_due_ns = [&iop]() -> int64_t {
        if (g_iop_vsync.load(std::memory_order_relaxed)) return 0;
        const std::lock_guard lk(g_iop_mutex);
        const auto due = iop.next_due();
        if (!due) return INT64_MAX;
        return static_cast<int64_t>(static_cast<double>(*due) / (kEeClock / 1e9));
    };

    const Script script = read_script();
    if (const char* at = std::getenv("TOKYOBUS_SHOT_AT")) {
        if (g_shots.empty()) qilin::rt::fatal("TOKYOBUS_SHOT_AT needs TOKYOBUS_SHOTS (the files' prefix)");
        if (!g_shot_schedule.set_exact(at)) qilin::rt::fatal("TOKYOBUS_SHOT_AT: <picture>[,...], whole numbers");
    }
    if (const char* end = std::getenv("TOKYOBUS_PICTURES"); end && !frame_tools::number(end, g_end_picture))
        qilin::rt::fatal("TOKYOBUS_PICTURES: a picture number");
    // A mistyped switch stops the run (it was taken silently: TOKYOBUS_SHOT_EVERY=60x as 120, TOKYOBUS_CLOCK=Frames as the
    // host's clock, a run timed or shot differently from what was asked).
    if (const char* every = std::getenv("TOKYOBUS_SHOT_EVERY")) {
        uint64_t v = 0;
        if (!frame_tools::number(every, v) || v == 0) qilin::rt::fatal("TOKYOBUS_SHOT_EVERY=%s: a number of pictures, 1 or more", every);
    }
    if (clock_speed() != 1.0 && !env_on("TOKYOBUS_HEADLESS"))
        qilin::rt::fatal("TOKYOBUS_SPEED is for headless runs (TOKYOBUS_HEADLESS): a window shows the game at its own pace");
    if (const char* clock = std::getenv("TOKYOBUS_CLOCK"); clock && *clock && std::strcmp(clock, "frames") != 0 && std::strcmp(clock, "chains") != 0)
        qilin::rt::fatal("TOKYOBUS_CLOCK=%s: frames or chains (unset: the host's clock)", clock);
    kernel::boot(m.boot, {m.boot.name});

    // The window, and the end.
    const double seconds = env_seconds("TOKYOBUS_SECONDS");
    const auto start = std::chrono::steady_clock::now();
    std::atomic<bool> stop{false};
    std::thread watcher = qilin::host::needed_thread([&stop] {
        const int code = kernel::wait_exit();
        (void)code;
        stop = true;
    });
#if defined(TOKYOBUS_WINDOW)
    // Ctrl+C, a closed console, the session ending: they ended the process on the spot, with a save still being written.
    qilin::host::take_quit_requests(!env_on("TOKYOBUS_HEADLESS"));
#endif
    int exit_code = 0;
    uint64_t window_presents = 0;
    // TOKYOBUS_WAV=<file> (a development aid): what the mixer hands the sound card, also to a WAV file (48 kHz
    // stereo), to check the game's music and sounds without listening. Headless too: the null card pulls the mixer
    // at the card's rate (TOKYOBUS_SPEED times it), so the file holds the game's own 48 kHz either way.
    WavFile wav(qilin::env_path("TOKYOBUS_WAV"));
    // TOKYOBUS_SOUND_TRACE=<file> (a development aid): the SPU2's key ons and offs, voices ended by their data, cuts to
    // 0 and the sound modules' commands, each with the mixer's frame (the WAV's frame), to tell what made a sound.
    std::FILE* sound_trace = nullptr;
    if (const auto path = qilin::env_path("TOKYOBUS_SOUND_TRACE"); !path.empty()) {
        sound_trace = qilin::open_file(path, "w");
        if (!sound_trace) qilin::rt::fatal("TOKYOBUS_SOUND_TRACE: can't write %s", qilin::utf8_path(path).c_str());
        const std::lock_guard lk(sound_modules.system().lock());
        sound_modules.system().spu().set_trace(sound_trace);
    }
    auto close_sound_trace = [&sound_modules, &sound_trace] {
        if (!sound_trace) return;
        {
            const std::lock_guard lk(sound_modules.system().lock());
            sound_modules.system().spu().set_trace(nullptr);
        }
        std::fclose(sound_trace);
        sound_trace = nullptr;
    };
#if defined(TOKYOBUS_WINDOW)
    // TOKYOBUS_HEADLESS=display: all of the window's part, drawing for a screen that isn't there.
    const char* const headless_as = std::getenv("TOKYOBUS_HEADLESS");
    const bool no_screen = headless_as && std::strcmp(headless_as, "display") == 0;
    if (!env_on("TOKYOBUS_HEADLESS") || no_screen) {
        qilin::host::Display::Options opt;
        opt.headless = no_screen;
        opt.title = game.title;
        opt.fullscreen = settings.fullscreen;
        opt.monitor = settings.monitor;
        opt.picture = picture_of(settings);
        opt.wheels_as_pads = false;  // (the game reads a wheel itself: pad_wheel_sdl.hpp)
        // [display] gpu (the menu's "Graphics device"): the device asked for, before the display makes its own. It
        // was never passed on, so the choice did nothing and the best device was always taken.
        qilin::host::Gpu::prefer(settings.gpu);
        if (settings.window_width && settings.window_height) opt.width = settings.window_width, opt.height = settings.window_height;
        opt.x = settings.window_x, opt.y = settings.window_y, opt.maximized = settings.window_maximized;
        opt.controller_db_folder = qilin::utf8_path(folder);
        if (const std::string why = qilin::host::begin_start(folder); !why.empty())
            qilin::rt::log("other programs' Vulkan overlays are left out of the game: %s", why.c_str());
        // Before the display, whose end takes it a last time (macOS stops the program at a lock that's gone: each closing
        // of the window ended as a crash there, ahead of the wait for the saves and settings below).
        std::mutex queue;
        // (The display, GsVk and the menu are each made again in the same place after a lost graphics device, draw_again
        // below: the references stay good.)
        std::optional<qilin::host::Display> display_made(std::in_place, opt);
        qilin::host::Display& display = *display_made;
        // Windows: signing out or shutting down, which ends as the window's close does. (After the window: SDL sets the
        // program's DPI awareness as it makes it.)
        qilin::host::watch_session_end();
        log_computer(display, settings);
        // Texture packs ([display] texture_packs, dump_textures: textures/load and textures/dump in the data folder),
        // drawn from by GsVk. (Nothing made them: both settings and the menu's Reload did nothing.) Made before GsVk
        // so that it outlives the renderer that reads it.
        TexturePacks packs;
        const auto configure_packs = [&packs, &folder](const RenderSettings& r) {
            packs.configure(r.texture_packs ? folder / "textures" / "load" : std::filesystem::path{},
                            r.dump_textures ? folder / "textures" / "dump" : std::filesystem::path{});
        };
        configure_packs(rs);
        // The pictures are composed on the GS's thread (the clock's, at the vertical blank) and shown by this one, as the
        // window and the menu's drawing are this thread's: the newest picture, when there is a new one. The clock's
        // thread never waits for the display's refresh. `shown_use` is held while a picture is being presented, so that
        // GsVk doesn't destroy its image meanwhile (on_picture_dropped).
        struct Newest {
            std::mutex m;
            FineCondition composed;  // a new picture (n changed): this thread presents it at once
            GsVk::Picture pic;
            uint64_t n = 0;
        } newest;
        std::mutex shown_use;
        std::optional<GsVk> vk_made;
        const auto draw_with_card = [&] {  // the display's settings, GsVk, and the GS drawing with it
            display.set_stick_deadzone(settings.stick_deadzone);
            display.set_queue_lock(&queue);
            GsVk& vk = vk_made.emplace(display.gpu(), gs.local_memory());
            display.set_pipeline_cache(vk.pipeline_cache());  // (SMAA's, FSR's and the colours' are kept with the game's; the menu's too)
            vk.set_texture_packs(&packs);
            vk.queue_lock = &queue;
            vk.on_present = [&newest, &vk_made](const GsVk::Picture& pic) {
                const uint64_t n = g_frames.fetch_add(1, std::memory_order_relaxed) + 1;
                trace::note(trace::Kind::Frame, 0, static_cast<uint32_t>(n));
                save_due_shots(n, [&](uint32_t& width, uint32_t& height) { return vk_made->read_picture(width, height); });
                {
                    const std::lock_guard lk(newest.m);
                    newest.pic = pic;
                    newest.n = n;
                }
                newest.composed.notify_one();
                lose_device_if_asked(n);
            };
            vk.on_picture_dropped = [&newest, &shown_use] {
                const std::lock_guard use(shown_use);
                const std::lock_guard lk(newest.m);
                newest.pic = {};
            };
            {
                const std::lock_guard lk(g_gs_mutex);
                gs.renderer = &vk;
            }
        };
        draw_with_card();
        GsVk& vk = *vk_made;
        uint64_t presented_n = 0;
        // (Behind a pointer: it goes before the pause that ends the run, which would hold its thread at the sound's hold
        // point, where joining it would wait for good.)
        std::unique_ptr<sound::SoundOutput> sound_out;
        sound_out = std::make_unique<sound::SoundOutput>([&sound_modules, &wav](int16_t* lr, size_t frames) {
            sound_modules.system().render(lr, frames);
            wav.write(lr, frames);
        },
                                     sound::make_host_sink(settings.sound_device), sound::output_settings(settings), settings.sound_device);
        log_mixer_start();
        Menu::Hooks hooks;
        hooks.render_changed = [&gs, &wide, &configure_packs](const RenderSettings& r) {
            configure_packs(r);  // (taken up by the renderer at its next vsync)
            const std::lock_guard lk(g_gs_mutex);
            gs.options.anisotropy = r.anisotropy;
            gs.options.resolution = r.scale;  // GsVk rescales its targets at the next vsync
            wide.set_factor(r.widescreen);
            wide.set_draw_distance(r.draw_distance);
            gs.options.widescreen = wide.factor();
            set_hud(gs.options, r);
        };
        hooks.reload_texture_packs = [&packs] { packs.reload(); };
        bool easing = false;  // [performance] ease_off just now: the settings count as eased() has them
        hooks.game_frame_rate_changed = [&easing](unsigned choice) { set_game_frame_rate(easing ? kGameFrameRateOriginal : choice); };
        hooks.game_frame_rate_supported = game_frame_rate_supported(game.key);
        hooks.capture_info = [] {
            const kernel::Stats st = kernel::stats();
            char line[160];
            std::snprintf(line, sizeof line, "vblanks %llu, kernel calls %llu, interrupts %llu\n",
                          static_cast<unsigned long long>(st.vblanks), static_cast<unsigned long long>(st.syscalls),
                          static_cast<unsigned long long>(st.interrupts));
            return std::string(line);
        };
        WheelInput wheel(settings.wheel);
        const bool tbg2 = game.game == iop::Game::kTbg2;
        hooks.wheel = &wheel;
        hooks.tbg2 = tbg2;
        // (Read while the game may write it: one byte.)
        if (!tbg2) hooks.pad_layout = [layout = m.ram() + kTbg1PadLayoutAddress] { return tbg1_pad_layout(std::atomic_ref<uint8_t>(*layout).load(std::memory_order_relaxed)); };
        if (tbg2) hooks.control_jobs = [ram = m.ram()] { return tbg2_control_jobs(ram); };
        else hooks.control_jobs = [layout = hooks.pad_layout] { return tbg1_control_jobs(layout()); };
        hooks.widescreen_supported = wide.supported();
        std::optional<Menu> menu_made(std::in_place, display, settings, folder, queue, opt.title, hooks);
        Menu& menu = *menu_made;
        // The bindings as the window's key codes. A key name the window system doesn't know ("key:Enter" for "Return")
        // binds nothing: said in the log, and on the screen with the start's other problems, so a control that does
        // nothing isn't a mystery.
        const auto key_code = [&display](const std::string& k) { return display.key_code(k.c_str()); };
        std::vector<std::string> unknown;
        ControlTable controls = control_table(settings, key_code, unknown);
        for (const std::string& k : unknown) qilin::rt::log("settings: no key named %s: its binding does nothing", k.c_str());
        if (!unknown.empty()) {
            std::string line = "tokyobus.ini: no key named";
            for (size_t i = 0; i < unknown.size(); ++i) line += (i ? ", " : " ") + unknown[i];
            problems.push_back(line + " (bind it again on F1's Play page)");
        }
        if (!restore_problem.empty()) menu.set_restore_note(restore_problem);
#if !defined(_WIN32)  // (Windows said it in a box as it happened)
        if (last_run == RunEnd::error)
            problems.push_back("The game ended with an error last time. What it said is in " + qilin::utf8_path(folder / "tokyobus.old.log"));
#endif
        if (!restore_problem.empty() || !problems.empty()) {
            std::string notice = restore_problem;
            for (const auto& line : problems) notice += (notice.empty() ? "" : "\n") + line;
            menu.notify(notice);
        }
        // An iPad's or a phone's app out of the front (Display::in_background): the game is paused as under the menu, and
        // the GS's lock kept here, so that no thread hands the GPU any work, which an iPad doesn't allow there. The step
        // runs inside poll(), where this thread holds no lock; it writes first what would be lost if the system ended
        // the app there, as it may without another word.
        std::unique_lock gs_kept(g_gs_mutex, std::defer_lock);
        bool held_away = false;  // paused for that, and by nothing else
        const auto away_step = [&menu, &vk, &gs_kept, &held_away] {
            if (!pause_requested()) request_pause(held_away = true);
            menu.keep_changes();
            vk.save_pipelines_soon();  // (if they grew)
            if (!qilin::host::settle_writes(std::chrono::seconds(2))) qilin::rt::log("saves: still being written as the app left the front");
            for (int k = 0; !gs_kept.owns_lock() && !gs_kept.try_lock(); ++k) {
                if (k >= 500) {
                    qilin::rt::log("the GS was still drawing as the app left the front");
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
#if defined(__ANDROID__) || defined(QILIN_IOS)
            // (The system ends the largest apps first.)
            if (gs_kept.owns_lock()) vk.release_unused();
#endif
#if defined(__ANDROID__)
            mallopt(M_PURGE, 0);  // (what the program has freed, which its allocator keeps for later)
#endif
            std::fflush(nullptr);
        };
        const auto last_picture = [&vk, &gs_kept](std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
            std::unique_lock lk(g_gs_mutex, std::defer_lock);
            if (!gs_kept.owns_lock()) lk.lock();
            rgba = vk.read_picture(w, h);
            return !rgba.empty();
        };
        // TOKYOBUS_MENU=<time>:<action>[,...] (a development aid): the menu driven as a player would (Menu::script).
        struct MenuStep {
            double at;
            std::string action;
        };
        std::vector<MenuStep> menu_steps;
        if (const char* list = std::getenv("TOKYOBUS_MENU")) {
            std::string all = list;
            for (size_t at = 0; at < all.size();) {
                size_t end = all.find(',', at);
                if (end == std::string::npos) end = all.size();
                const std::string item = all.substr(at, end - at);
                const size_t colon = item.find(':');
                double at_seconds = 0.0;
                if (colon == std::string::npos || !frame_tools::seconds(std::string_view(item).substr(0, colon), at_seconds))
                    qilin::rt::fatal("TOKYOBUS_MENU: \"%s\" is not <time in seconds>:<action>", item.c_str());
                menu_steps.push_back({at_seconds, item.substr(colon + 1)});
                at = end + 1;
            }
        }
        size_t menu_next = 0;
        uint64_t last_window_shot_key = 999999;
        // TOKYOBUS_FPS=<seconds> (a development aid): the frame times over each period in the log.
        const double fps_every = env_seconds("TOKYOBUS_FPS");
        double fps_next = fps_every;
        uint64_t frames_logged = 0, vif1_logged = 0, vblanks_logged = 0;
        auto last = std::chrono::steady_clock::now();
        WheelRelease wheel_release;
        FeltRumble felt_low, felt_high;
        bool mute_held = false, shot_held = false, menu_was_open = false;
        KeyTravel key_travel;
        WhileDriving driving;
        LowBatteries low_batteries;
        double batteries_asked = 0.0;
        // F3's line on what holds the frame rate back, judged a second at a time.
        double judged = -1.0;
        uint64_t judged_pictures = 0, judged_wait_us = 0, judged_missed = 0;
        int64_t judged_idle_ns = 0;
        double paced_hz = -1.0, pace_checked = -1.0;
        // The newest picture, if there is one not shown yet: true if it was. `attempted_n`: the newest there was.
        const auto show_newest = [&](uint64_t& attempted_n) {
            GsVk::Picture pic;
            uint64_t n = 0;
            {
                const std::lock_guard lk(newest.m);
                pic = newest.pic;
                n = newest.n;
            }
            if (n == presented_n || !pic.image) return false;
            attempted_n = n;
            // (The picture's number names its contents: shown again under the menu, SMAA's and FSR's results are
            // kept rather than done again.)
            if (!display.present_image(pic.image, pic.view, pic.width, pic.height, pic.aspect, pic.lines, true, n)) return false;
            presented_n = n;
            ++window_presents;
            qilin::host::start_done();
            return true;
        };
        // F9: a capture takes the picture shown. Not under `shown_use`: it waits for the GS's lock, and the GS's thread,
        // holding that, may be waiting for `shown_use` to drop a picture (the render resolution changed).
        const auto capture_shown = [&](bool shown) {
            if (shown && menu.ok()) menu.frame_shown();
        };
        // What this thread draws, in `work`: a graphics device lost in it is noted, and made again at the next pass
        // (draw_again). Nothing more is drawn until then.
        const char* lost = nullptr;  // the Vulkan call that said so
        const auto drawing = [&lost](const auto& work) {
            if (lost) return;
            const bool before = qilin::host::throw_lost(true);
            try {
                work();
            } catch (const qilin::host::DeviceLost& device) {
                lost = device.call;
            }
            qilin::host::throw_lost(before);
        };
        // Windows holds the poll for as long as the window is moved or resized: the pictures go on from inside it.
        const auto held_step = [&] {
            bool shown = false;
            drawing([&] {
                const std::lock_guard use(shown_use);
                uint64_t attempted_n = 0;
                shown = show_newest(attempted_n);
                if (!shown && menu.ok() && menu.is_open()) display.present_again(true);
            });
            capture_shown(shown);
        };
        const auto set_steps = [&] {
            // The wheel's own devices (steering, pedals) aren't read again as a gamepad. The wheel is destroyed before
            // the display, and the display asks only while polling, so the check never outlives it.
            display.set_pad_excluded([&wheel](uint32_t id) { return wheel.uses(id); });
            display.set_background_step(away_step);
            display.set_live_resize(held_step);
            menu.set_frame_source(last_picture);  // F9's capture
        };
        set_steps();
        if (display.in_background()) away_step();  // (left before there was a step to run)
        frame_tools::StillWatch still;
        frame_tools::Hitches hitches;
        double watched = 0.0;
        unsigned pads_playing = 0;
        // Why the game is held without the menu, on the screen for as long; null: it isn't.
#if defined(__ANDROID__)
        static constexpr const char* kUnfocused = "Paused: another app is in front. Touch the picture to go on.";
#else
        static constexpr const char* kUnfocused = "Paused: another window is in front.";
#endif
        static constexpr const char* kDiscAway = "Paused: waiting for the disc image's drive.";
        const char* held_for = nullptr;
        uint64_t note_shown = 0;      // the picture shown again under its note, last (SDL ticks)
        bool disc_asked = false;      // the menu asks about a disc image that can't be read
        if (menu.ok()) disc_wait().ask_player();
        // The graphics device lost (the driver stopped or reset the GPU: a driver's fault or update, a card
        // overheating, the computer woken from sleep), found by the GS's thread (GsVk::lost) or by this one. The game is
        // paused where it is, what it still draws drawn in software; the window, the device, GsVk and the menu are made
        // again, and it goes on. Textures and the still pictures (GsVk's keep_still) are in local memory and are
        // decoded again; what only the card had, the frame buffers, depth and the mirrors, is drawn anew with
        // the game's next frame. While no card is there the window waits for one, and can be closed (false).
        // Lost a third time in two minutes, the program ends with the reason.
        std::vector<std::chrono::steady_clock::time_point> losses;
        constexpr const char* kDrawsAgain = "The graphics driver stopped and was started again. The game goes on where it was.";
        // After it the game runs for a few pictures before the menu (or the lost focus) pauses it again, so that there
        // is one to show.
        uint64_t settled_at = 0;
        std::chrono::steady_clock::time_point settled_by{};
        bool menu_again = false;
        const auto draw_again = [&](const char* call) {
            constexpr size_t kLosses = 3;
            const auto now = std::chrono::steady_clock::now();
            std::erase_if(losses, [now](auto t) { return now - t > std::chrono::minutes(2); });
            losses.push_back(now);
            qilin::rt::log("%s: VK_ERROR_DEVICE_LOST: the graphics driver stopped or reset the GPU (%zu in the last two minutes)", call, losses.size());
            {
                const std::lock_guard lk(g_gs_mutex);
                qilin::rt::log("  only the graphics card had: %s", vk.only_on_card().c_str());
                gs.renderer = nullptr;
            }
            menu_again |= menu.ok() && menu.wants_pause();
            menu.keep_changes();
            menu.finish_pending_capture();
            request_pause(true);
            for (int k = 0; k < 2000 && !frames_held() && !stop.load(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (!qilin::host::settle_writes(std::chrono::seconds(2))) qilin::rt::log("saves: not all are written yet");
            if (!qilin::host::steam_game_mode()) settings.fullscreen = display.fullscreen();  // (there the setting is the desktop's)
            opt.fullscreen = settings.fullscreen;
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
            if (display.window_geometry(settings.window_x, settings.window_y, settings.window_width, settings.window_height, settings.window_maximized)) {
                if (settings.window_width && settings.window_height) opt.width = settings.window_width, opt.height = settings.window_height;
                opt.x = settings.window_x, opt.y = settings.window_y, opt.maximized = settings.window_maximized;
            }
#endif
            opt.picture = picture_of(settings);
            display.rumble(0.0f, 0.0f);
            wheel.pause(true);
            display.set_live_resize({});
            display.set_background_step({});
            menu_made.reset();
            display.set_pipeline_cache(VK_NULL_HANDLE);  // (it goes with the renderer)
            request_pause(true);  // (an open menu ended its own)
            {
                const std::lock_guard use(shown_use);
                const std::lock_guard lk(newest.m);
                newest.pic = {};
            }
            vk_made.reset();
            if (losses.size() >= kLosses)
                qilin::rt::fatal("The graphics driver stopped %zu times in two minutes, and the game can't go on drawing. Your saves are kept: start "
                                 "the game again. If it happens again, update the graphics driver, or lower the render resolution in the settings.",
                                 losses.size());
            bool said = false;
            const auto waited = display.wait_for_card([&](unsigned none_yet) {
                if (none_yet && !std::exchange(said, true)) qilin::rt::log("no graphics card can be drawn with just now: the game waits until one can");
                return !qilin::host::quit_requested() && !stop.load();
            });
            if (waited == qilin::host::Display::CardWait::Closed) {
                qilin::rt::log("closed, or asked to end, while waiting for the graphics driver");
                return false;
            }
            if (waited == qilin::host::Display::CardWait::None) qilin::rt::fatal("The graphics driver stopped, and no graphics card came back within 90 seconds.");
            display.leave_pads();
            display_made.reset();
            display_made.emplace(opt);
            draw_with_card();
            menu_made.emplace(display, settings, folder, queue, opt.title, hooks);
            set_steps();
            judged = -1.0;
            pads_playing = 0;
            held_away = false, held_for = nullptr;
            settled_at = g_frames.load(std::memory_order_relaxed) + 4;
            settled_by = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            if (!menu_again) menu.notify(kDrawsAgain);
            request_pause(false);
            qilin::rt::log("drawing again with %s, %.1f s later", display.device_name().c_str(),
                           std::chrono::duration<double>(std::chrono::steady_clock::now() - now).count());
            return true;
        };
        while (!stop.load()) {
            const double t = clock_seconds(start);
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            if (!lost) lost = vk.lost_call();
            if (lost && !draw_again(std::exchange(lost, nullptr))) {
                kernel::request_exit(0);
                break;
            }
            while (menu_next < menu_steps.size() && t >= menu_steps[menu_next].at) {
                // "window_shot": the window as shown at the next present (the menu over the picture), to
                // TOKYOBUS_SHOTS's prefix with the time in sixtieths and 1000000 added (beside the pictures' shots).
                if (menu_steps[menu_next].action == "window_shot") {
                    if (g_shots.empty()) qilin::rt::fatal("TOKYOBUS_MENU: window_shot needs TOKYOBUS_SHOTS");
                    const uint64_t key = std::max(last_window_shot_key + 1, 1000000 + static_cast<uint64_t>(t * 60.0));
                    last_window_shot_key = key;
                    display.read_window_next([key](std::vector<uint8_t> rgba, uint32_t w, uint32_t h) {
                        const auto bmp = frame_tools::encode_bmp(rgba, w, h);
                        if (bmp.empty()) qilin::rt::log("TOKYOBUS_MENU: window_shot: no valid window image was read");
                        else publish_window_shot(bmp, key);
                    });
                    ++menu_next;
                    continue;
                }
                if (!menu.script(menu_steps[menu_next].action))
                    qilin::rt::fatal("TOKYOBUS_MENU: unknown action \"%s\"", menu_steps[menu_next].action.c_str());
                ++menu_next;
            }
            if (fps_every > 0 && wall >= fps_next) {
                fps_next += fps_every;
                const qilin::host::FrameTimes::Summary fs = display.frame_times().summary();
                const uint64_t nf = window_presents, flips = g_flips.load();
                qilin::rt::log("fps: %.1f s: %.1f fps presented (%.2f ms mean, 1%% low %.1f, worst %.1f ms), %llu pictures, %llu flips, scale %u",
                               wall, fs.fps, fs.average_ms, fs.low1_fps, fs.worst_ms, static_cast<unsigned long long>(nf - frames_logged),
                               static_cast<unsigned long long>(flips), vk.scale());
                frames_logged = nf;
                GsVk::Stats vs;
                uint64_t gaps[4];
                {
                    const std::lock_guard lk(g_gs_mutex);
                    vs = vk.stats;
                    vk.stats = {};
                    std::copy(std::begin(g_flip_gaps), std::end(g_flip_gaps), gaps);
                    std::fill(std::begin(g_flip_gaps), std::end(g_flip_gaps), 0);
                }
                qilin::rt::log("fps:   the game's flips over the period, by vertical blanks since the last: 1: %llu, 2: %llu, 3: %llu, 4+: %llu",
                               static_cast<unsigned long long>(gaps[0]), static_cast<unsigned long long>(gaps[1]),
                               static_cast<unsigned long long>(gaps[2]), static_cast<unsigned long long>(gaps[3]));
                {  // tbg2 never changes DISPFB: its frames are its VIF1 chains (one a frame).
                    const uint64_t vif1 = dmac::starts(dmac::kVif1), vb = kernel::stats().vblanks;
                    qilin::rt::log("fps:   VIF1 chains started over the period: %llu (%.1f a second), in %llu vertical blanks",
                                   static_cast<unsigned long long>(vif1 - vif1_logged), (vif1 - vif1_logged) / fps_every,
                                   static_cast<unsigned long long>(vb - vblanks_logged));
                    vif1_logged = vif1, vblanks_logged = vb;
                }
                qilin::rt::log("fps:   GPU GS over the period: %llu batches, %llu draws, %llu shader-blend copies, %llu target uploads, %llu write-backs, %llu texture uploads (%llu found unchanged), %llu pipelines",
                               static_cast<unsigned long long>(vs.batches), static_cast<unsigned long long>(vs.draws),
                               static_cast<unsigned long long>(vs.copies), static_cast<unsigned long long>(vs.target_uploads),
                               static_cast<unsigned long long>(vs.writebacks), static_cast<unsigned long long>(vs.tex_uploads),
                               static_cast<unsigned long long>(vs.tex_reused),
                               static_cast<unsigned long long>(vs.pipelines));
                qilin::rt::log("fps:   GPU GS passes over the period: %llu, loading %.1f MB of colour and %.1f MB of depth; %llu begin with a sprite as wide as the target, %llu of them over every pixel; the last one: from %.4f,%.4f to %.4f,%.4f, scissor %d,%d to %d,%d, colour %ux%u, depth %ux%u",
                               static_cast<unsigned long long>(vs.passes), vs.color_pixels * 4 / 1e6, vs.depth_pixels * 4 / 1e6,
                               static_cast<unsigned long long>(vs.wide_first), static_cast<unsigned long long>(vs.wide_whole),
                               vs.wide_edges[0] / 16.0, vs.wide_edges[1] / 16.0, vs.wide_edges[2] / 16.0, vs.wide_edges[3] / 16.0,
                               vs.wide_scissor[0], vs.wide_scissor[1], vs.wide_scissor[2], vs.wide_scissor[3],
                               vs.wide_targets[0], vs.wide_targets[1], vs.wide_targets[2], vs.wide_targets[3]);
            }
            bool closed = !display.poll() || qilin::host::quit_requested();
            while (!closed && display.in_background() && !stop.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));  // (the system stops the app meanwhile)
                closed = !display.poll() || qilin::host::quit_requested();
            }
            if (gs_kept.owns_lock()) gs_kept.unlock();
            if (std::exchange(held_away, false) && !menu.wants_pause()) request_pause(false);
            if (closed || (menu.ok() && menu.quit_requested())) {
                if (const std::string said = hitches.summary(); !said.empty()) qilin::rt::log("%s", said.c_str());
                kernel::request_exit(0);
                break;
            }
            // The menu open and nothing in it changing: a few pictures of it a second are enough.
            const bool menu_rests = menu.ok() && menu.resting();
            if (menu.ok()) {
                if (!menu_rests) drawing([&] { menu.tick(); });
                if (const bool open_now = menu.is_open(); open_now != std::exchange(menu_was_open, open_now) && open_now && !lost)
                    vk.save_pipelines_soon();  // (never in the middle of play)
                if (menu.take_controls_changed()) {
                    unknown.clear();  // (only this table's: the list isn't kept growing over a session's changes)
                    controls = control_table(settings, key_code, unknown);
                    for (const std::string& k : unknown) qilin::rt::log("settings: no key named %s: its binding does nothing", k.c_str());
                }
            }
            if (menu.ok()) {
                std::string card_notice;
                {
                    const std::lock_guard lk(g_card_notice_mutex);
                    card_notice.swap(g_card_notice);
                }
                if (!card_notice.empty()) menu.notify(card_notice);
                // The menu's pause is its own: closing it ends any, and this one is taken again if it is still wanted.
                const bool settling = g_frames.load(std::memory_order_relaxed) < settled_at && std::chrono::steady_clock::now() < settled_by;
                if (!settling && std::exchange(menu_again, false)) menu.open_for(kDrawsAgain);
                // (On Android the other window can keep the focus for good, a handheld's floating panel: a touch on the
                // picture gives it back to the game, GameActivity.java.)
                // A disc read that fails or hangs holds the whole game from its first moment: music read ahead played on,
                // seconds ahead of the game that waited.
                const char* why = nullptr;
                if (!menu.wants_pause() && waits_unfocused(settings.pause_unfocused, display.focused(), settling, window_presents != 0, held_for == kUnfocused)) why = kUnfocused;
                else if (!menu.wants_pause() && !settling && disc_wait().trouble()) why = kDiscAway;
                if (why != held_for) {
                    menu.pause_note(why ? why : "");
                    if (!menu.wants_pause()) request_pause(why != nullptr);
                    qilin::rt::log("%s", why == kUnfocused ? "another window has the focus: the game is paused (pause_unfocused)"
                                         : why ? "the disc image can't be read just now: the game is paused" : "the game goes on");
                    held_for = why;
                }
                // A disc read that failed for two seconds waits for the player (disc_wait.hpp).
                if (disc_asked && !menu.asks_about_disc()) {
                    disc_asked = false;
                    disc_wait().again();
                    for (int k = 0; k < 100 && disc_wait().wanted(); ++k) SDL_Delay(1);  // (until those that waited have begun again)
                } else if (!disc_asked && disc_wait().wanted()) {
                    qilin::rt::log("the disc image still can't be read: the player is asked");
                    disc_asked = true;
                    menu.ask_about_disc();
                }
                unsigned pads = 0;
                for (unsigned player = 0; player < 4; ++player) pads += display.pad_state(player).controller_instance != 0;
                if (pads < std::exchange(pads_playing, pads) && settings.pause_on_disconnect && !menu.wants_pause()) {
                    qilin::rt::log("a controller that was playing was disconnected: the settings menu opens (pause_on_disconnect)");
                    menu.open_for("A controller was disconnected: the game is paused. Connect it again, then close this menu (Esc).");
                }
            }
            if (display.take_low_memory() && !lost) {
                qilin::rt::log("the system asked for memory back: textures and what can be made again are let go");
                const std::lock_guard lk(g_gs_mutex);
                vk.release_unused();
            }
            if (const std::string hitch = hitches.look(wall, g_flips.load(std::memory_order_relaxed) + dmac::starts(dmac::kVif1), pause_requested(),
                                                       {static_cast<double>(vk.pipelines_us()) / 1e3, static_cast<double>(disc_wait().read_us()) / 1e3,
                                                        static_cast<double>(vk.card_wait_us()) / 1e3});
                !hitch.empty())
                qilin::rt::log("%.1f s: %s", wall, hitch.c_str());
            if (wall - watched >= 0.5) {
                watched = wall;
                if (const unsigned lowered = vk.take_lowered(); lowered && menu.ok())
                    menu.notify("The graphics card's memory is full: the picture is drawn at " + std::to_string(lowered) +
                                "x for now.\nClose other programs, or choose a lower render resolution (F1, Picture).");
                const bool slept = computer_slept();
                if (slept) {
                    qilin::rt::log("the computer slept (or the game was held for seconds): that time is left out of the game's");
                    if (kSleepPauses && settings.pause_asleep) menu.open_for("Paused: the computer slept.");
                }
                // (Both games' pictures: tbg2 never flips, its frames are its VIF1 chains.)
                switch (still.look(wall, g_flips.load(std::memory_order_relaxed) + dmac::starts(dmac::kVif1), pause_requested() || slept)) {
                    case frame_tools::StillWatch::Say::still:
                        qilin::rt::log("the game has drawn nothing new for %.0f seconds (a still screen, or it is stuck); %llu vertical blanks and "
                                       "%llu kernel calls so far; its threads:\n%s",
                                       frame_tools::StillWatch::kSeconds, static_cast<unsigned long long>(kernel::stats().vblanks),
                                       static_cast<unsigned long long>(kernel::stats().syscalls), scheduler().describe().c_str());
                        break;
                    case frame_tools::StillWatch::Say::again: qilin::rt::log("the game draws again"); break;
                    case frame_tools::StillWatch::Say::nothing: break;
                }
            }
            // A phone or tablet that is hot, or saves its battery: the console's own pace and no extras meanwhile.
            if (const bool ease = settings.ease_off && ease_off_now(); ease || easing) {
                display.set_picture(picture_of(ease ? eased(settings) : settings));
                if (std::exchange(easing, ease) != ease) set_game_frame_rate(ease ? kGameFrameRateOriginal : settings.game_frame_rate);
            }
            // [performance] frame_rate (settings.hpp): display paces the vertical blanks by a display near 60 Hz. Looked at
            // twice a second: the menu changes it, and the window can move to another display.
            if (pace_checked < 0.0 || wall - pace_checked >= 0.5) {
                pace_checked = wall;
                qilin::host::ask_picture_rate(60);  // (either way: "display" follows a display near 60 Hz only)
                const double paced = display_paced_hz(easing ? kFrameRateOriginal : settings.frame_rate, display.refresh_hz());
                if (paced != paced_hz) {
                    paced_hz = paced;
                    const double hz = kernel::set_vblank_hz(paced > 0.0 ? paced : kVblankHz);
                    qilin::rt::log("frame rate: vertical blanks at %.3f Hz (%s)", hz,
                                   paced > 0.0 ? "the display's" : settings.frame_rate == kFrameRateDisplay ? "the console's: the display isn't near 60 Hz" : "the console's");
                }
            }
            // A controller just stops, and a full-screen game hides the system's own notice.
            if (menu.ok() && wall >= batteries_asked) {
                batteries_asked = wall + 20.0;
                int place = 0;
                for (const auto& c : display.controllers())
                    if (const std::string text = low_batteries.controller(place++, c.name, c.battery, c.charging); !text.empty()) menu.notify(text, 10000);
                low_batteries.round_done();
#if !defined(__ANDROID__) && !defined(QILIN_IOS)  // (those show it over the game themselves)
                if (const std::string text = low_batteries.computer(computer_battery().percent, computer_battery().in_use); !text.empty()) menu.notify(text, 10000);
#endif
            }
            if (settings.performance_overlay && !pause_requested()) {
                if (judged < 0 || wall - judged >= 1.0) {
                    const uint64_t pictures = g_frames.load(std::memory_order_relaxed), waited = vk.card_wait_us();
                    const kernel::Stats timing = kernel::stats();
                    if (judged >= 0 && menu.ok()) {
                        const auto limit = waited >= judged_wait_us && timing.missed_vblanks >= judged_missed
                            ? frame_tools::frame_limit(pictures - judged_pictures, wall - judged, paced_hz > 0 ? paced_hz : kVblankHz,
                                double(waited - judged_wait_us) / 1e6, double(timing.idle_ns - judged_idle_ns) / 1e9,
                                timing.missed_vblanks - judged_missed)
                            : frame_tools::FrameLimit::none;
                        menu.set_frame_detail(limit == frame_tools::FrameLimit::graphics
                            ? "The graphics card is at its limit: a lower render resolution helps"
                            : limit == frame_tools::FrameLimit::processor ? "The processor may be limiting the frame rate" : "");
                    }
                    judged = wall, judged_pictures = pictures, judged_wait_us = waited;
                    judged_missed = timing.missed_vblanks, judged_idle_ns = timing.idle_ns;
                }
            } else if (std::exchange(judged, -1.0) >= 0 && menu.ok()) {
                menu.set_frame_detail("");
            }
            qilin::host::rest_screen(pause_requested());  // (the game and its sound wait: the screen may go off)
            sound_out->set_focused(display.focused());
            sound_out->set_settings(sound::output_settings(settings));  // (the menu's volume, stereo, balance: at once)
            sound_out->choose_device(settings.sound_device);
            display.read_tilt(settings.tilt_steering);
            HostInput in;
            // (Back and Start as the game may see them: not while they may be the menu's shortcut, nor once it fired.)
            in.buttons = menu.ok() ? menu.game_pad_buttons(display.buttons()) : display.buttons();
            in.key_down = [&](int code) { return display.key_down(code); };
            display.left_stick(in.left_x, in.left_y);
            display.right_stick(in.right_x, in.right_y);
            display.triggers(in.left_trigger, in.right_trigger);
            const bool menu_open = menu.ok() && menu.is_open();
            // (A thread of the game waiting for the disc may hold it: the window goes on without, or it couldn't ask.)
            std::unique_lock iop_lock(g_iop_mutex, std::try_to_lock);
            while (!iop_lock.owns_lock() && !disc_wait().trouble()) {
                std::this_thread::sleep_for(std::chrono::microseconds(100));
                (void)iop_lock.try_lock();
            }
            const bool reaches_game = iop_lock.owns_lock();
            if (menu_open) display.wait_for_gameplay_release();
            const bool block_pad = menu_open || !display.focused() || display.gameplay_input_blocked();
            // The mute key or button: at the press, whatever else is held.
            const bool mute_now = !block_pad && control_pressed(controls, in, kCtlMute);
            if (mute_now && !mute_held) menu.switch_mute();
            mute_held = mute_now;
            const bool shot_now = !block_pad && control_pressed(controls, in, kCtlScreenshot);
            if (shot_now && !shot_held) menu.screenshot();
            shot_held = shot_now;
            const unsigned pad_layout = menu.ok() ? menu.pad_layout() : 0;
            const WheelPadMapping pedals = pedal_controls(settings.wheel.pad, pad_layout);
            key_travel.steering_ms = settings.key_steering, key_travel.pedals_ms = settings.key_pedals, key_travel.pedals_most = settings.key_pedals_most;
            key_travel.set_pedals(pedals, tbg2, pad_layout);
            key_travel.now_ns = static_cast<uint64_t>(wall * 1e9);
            PadState pad = block_pad ? PadState{} : compose(controls, in, &key_travel);
            if (!block_pad && menu.ok()) pad = touched_pad(pad, menu.touch_state(), settings.wheel.pad, pad_layout);
            // Tilted: a controller that can tell, or with none the phone or tablet itself (after the controls on the screen:
            // on a phone the accelerator is there).
            if (settings.tilt_steering && !block_pad) {
                float radians = pads_playing ? 0.0f : display.device_tilt();
                for (unsigned player = 0; player < 4; ++player)
                    if (const auto held = display.pad_state(player); held.controller_instance && std::abs(held.tilt) > std::abs(radians)) radians = held.tilt;
                steer_by_tilt(pad, radians, settings.tilt_full, driving.follow(pedals_pressed(pad, pedals), (pad.buttons & kPs2Start) != 0, key_travel.now_ns));
            }
            if (!menu_open) apply_script(script, t, pad);
            if (reaches_game) {
                apply_pokes();
                iop.pads().set_input(0, pad);
            }
            // The steering wheel (docs/wheels.md): tbg2's own LGDEV, or as the pad.
            const auto now = std::chrono::steady_clock::now();
            WheelState w = wheel.poll(std::chrono::duration<float>(now - last).count());
            const bool wheel_inactive = menu_open || !display.focused();
            if (wheel_inactive) wheel_release.hold(), w = WheelState{.connected = w.connected};
            else w = wheel_release.pass(w, std::chrono::duration<float>(now - last).count());
            wheel.pause(wheel_inactive || wheel_release.steering_held());
            if (!menu_open) script.events.apply(g_clock_ticks.load(std::memory_order_relaxed), w);
            last = now;
            if (!reaches_game) {
                wheel.set_force({});
            } else if (tbg2 && settings.wheel.tbg2_mode == "lgdev") {
                iop.lgdev().set_input(w);
                iop.pads().set_wheel(0, lgdev_pad_share(w), settings.wheel.pad);  // (pad_wheel.hpp: the game's "Analog")
                wheel.set_force(iop.lgdev().force());
            } else {
                iop.pads().set_wheel(0, w, pedals);  // (where the game has its pedals now: tbg1's three layouts)
                wheel.set_force({});
            }
            const iop::Rumble r = reaches_game ? iop.pads().take_rumble(0) : iop::Rumble{};
            if (reaches_game) iop_lock.unlock();
            float low = 0, high = 0;
            const bool trying = menu.ok() && menu.trying_rumble();  // (the menu's "Try it", both motors)
            rumble_strengths(settings, trying || r.small_motor, trying ? uint8_t{255} : r.large_motor, low, high);
            const auto now_ms = static_cast<uint64_t>(wall * 1000.0);
            if (block_pad && !trying) felt_low.stop(), felt_high.stop(), low = high = 0;
            else low = felt_low.next(low, now_ms), high = felt_high.next(high, now_ms);
            display.rumble(low, high);
#if defined(__ANDROID__) || defined(QILIN_IOS)
            // With no controller connected, the phone's own motor plays it; and a tick at each press, if asked for.
            display.phone_rumble(settings.phone_rumble && !pads_playing ? std::max(low, high) : 0.0f);
            if (menu.ok() && menu.take_touch_press() && settings.touch_feel) display.phone_tap();
#endif
            bool presented = false;
            uint64_t attempted_n = presented_n;
            drawing([&] {
                const std::lock_guard use(shown_use);
                presented = show_newest(attempted_n);
                // (Paused without the menu: ten times a second, for the note that says why.)
                const bool note_due = held_for && SDL_GetTicks() - note_shown >= 100;
                if (attempted_n == presented_n && !presented && menu.ok() && (menu.is_open() ? !menu_rests : note_due)) {
                    note_shown = SDL_GetTicks();
                    display.present_again(true);  // (the last picture is GsVk's drawn image, kept as it is)
                }
            });
            capture_shown(presented);
            // (Presenting waits for the display.) Otherwise until the GS's thread composes the next picture, presented as
            // soon as it is, not up to a sleep's granularity later (1 ms asked, often 2 on Windows); at most 2 ms, so
            // the window and the pads are still polled while no picture comes (a pause, the menu).
            if (!presented) {
                std::unique_lock lk(newest.m);
                newest.composed.wait_for(lk, std::chrono::milliseconds(menu_rests || held_for ? 10 : 2), [&] { return newest.n != attempted_n && newest.pic.image; });
            }
            if (settings.render_resolution == 0) {  // "the window's": GsVk picks the scale from its height
                int ww = 0, wh = 0;
                SDL_GetWindowSizeInPixels(static_cast<SDL_Window*>(display.sdl_window()), &ww, &wh);
                const std::lock_guard lk(g_gs_mutex);
                vk.set_window_height(static_cast<uint32_t>(std::max(wh, 0)));
            }
            if (seconds > 0 && wall > seconds) kernel::request_exit(0);  // (the host's seconds, whatever the clock)
            if (end_reached(wall)) kernel::request_exit(0);
        }
        disc_wait().end();  // (nobody is left to ask)
        // The window's place, then the window away at once: what is left to write is written behind it. (Not as the system
        // signs out: it gives a program whose window shows the time to finish.)
        const Settings was = settings;
        if (!qilin::host::steam_game_mode()) settings.fullscreen = display.fullscreen();
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
        (void)display.window_geometry(settings.window_x, settings.window_y, settings.window_width, settings.window_height, settings.window_maximized);
        if (!qilin::host::quit_requested()) SDL_HideWindow(static_cast<SDL_Window*>(display.sdl_window()));
#endif
        {
            sound::OutputSettings quiet = sound::output_settings(settings);
            quiet.muted = true;
            sound_out->set_settings(quiet);
        }
        // (No menu: closed while it waited for a graphics card.)
        if (menu_made) menu.finish_pending_capture();  // (and waits for the settings the menu was writing: written before this one)
        display.set_pipeline_cache(VK_NULL_HANDLE);
        qilin::host::start_done();       // (closed before the first picture, by the player: no failed start)
        display.set_live_resize({});
        display.set_background_step({});
        // Full screen switched (F11, Alt+Enter) since the menu last saved, and the window's place and size: kept for the
        // next start. Full screen was lost when the game was closed without the menu being opened.
        if (settings_text(settings) != settings_text(was) && !save_settings(folder, settings))
            qilin::rt::log("settings: the window's place can't be kept for the next start (%s can't be written)",
                           qilin::utf8_path(settings_file(folder)).c_str());
        // The game's threads keep running until the process ends (only the vertical blank and the sound hold them):
        // they go back to the software renderer before the Vulkan one and the display go.
        {
            const std::lock_guard lk(g_gs_mutex);
            gs.renderer = nullptr;
        }
        log_sound_deadlines(*sound_out);
        // (Quit from the menu, or closed while it paused the game: the mixer held in that pause could never be joined.)
        request_pause(false);
        if (sound_out->stop_within(std::chrono::seconds(1))) sound_out.reset();
        else (void)sound_out.release();  // (a thread that waits for the disc holds the mixer's lock)
        request_pause(true);
        wav.close();
        close_sound_trace();
    } else
#endif
    {
        // Headless: a pad in port 1, its buttons as TOKYOBUS_PRESS says (and a wheel if it names one).
        const bool lgdev = game.game == iop::Game::kTbg2 && settings.wheel.tbg2_mode == "lgdev";
#if defined(TOKYOBUS_WINDOW)
        // TOKYOBUS_HEADLESS=gpu: the Vulkan renderer with no window (a device of its own, no surface), the shots
        // read back from it: the players' renderer checked by a scripted run without a window on the desktop, about
        // as fast as the window (the software renderer makes a few pictures a second). Without it a check of the
        // GPU renderer needed the window: where Vulkan has no headless surface (most Windows drivers), on screen.
        std::optional<qilin::host::Gpu> headless_gpu;
        std::optional<TexturePacks> headless_packs;
        std::optional<GsVk> headless_vk;
        std::mutex headless_queue;
        if (const char* h = std::getenv("TOKYOBUS_HEADLESS"); h && std::strcmp(h, "gpu") == 0) {
            qilin::host::Gpu::prefer(settings.gpu);
            headless_gpu.emplace(qilin::host::Gpu::create({}, false));
            headless_packs.emplace();
            headless_packs->configure(rs.texture_packs ? folder / "textures" / "load" : std::filesystem::path{},
                                      rs.dump_textures ? folder / "textures" / "dump" : std::filesystem::path{});
            headless_vk.emplace(*headless_gpu, gs.local_memory());
            GsVk* const renderer = &*headless_vk;
            renderer->set_texture_packs(&*headless_packs);
            renderer->queue_lock = &headless_queue;
            renderer->on_present = [renderer](const GsVk::Picture&) {
                const uint64_t n = g_frames.fetch_add(1, std::memory_order_relaxed) + 1;
                trace::note(trace::Kind::Frame, 0, static_cast<uint32_t>(n));
                save_due_shots(n, [renderer](uint32_t& width, uint32_t& height) { return renderer->read_picture(width, height); });
            };
            const std::lock_guard lock(g_gs_mutex);
            gs.renderer = renderer;
            qilin::rt::log("headless: the GPU renderer on %s", headless_gpu->name.c_str());
        } else if (h && *h && std::strcmp(h, "1") != 0) {
            qilin::rt::fatal("TOKYOBUS_HEADLESS=%s: 1 (the software renderer), gpu (the Vulkan one, no window) or display (all of the window's part, no window)", h);
        }
#endif
        // The sound modules' timers run in the mixer (SoundSystem::render): without it tbg2 waits for good on its
        // sound driver before its first picture. A card that plays nothing at 48 kHz takes the window's in its place.
        std::optional<sound::SoundOutput> sound_out;
        sound_out.emplace([&sound_modules, &wav](int16_t* lr, size_t frames) {
            sound_modules.system().render(lr, frames);
            wav.write(lr, frames);
        },
                          sound::make_null_sink(std::make_shared<sound::NullSinkState>()), sound::output_settings(settings));
        log_mixer_start();
        while (!stop.load()) {
            const double t = clock_seconds(start);
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            PadState pad;
            apply_script(script, t, pad);
            apply_pokes();
            {
                const std::lock_guard lk(g_iop_mutex);
                iop.pads().set_input(0, pad);
                if (script.events.drives_wheel()) {
                    WheelState w;
                    script.events.apply(g_clock_ticks.load(std::memory_order_relaxed), w);
                    if (lgdev) iop.lgdev().set_input(w);
                    iop.pads().set_wheel(0, lgdev ? lgdev_pad_share(w) : w, settings.wheel.pad);
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if (seconds > 0 && wall > seconds) kernel::request_exit(0);
            if (end_reached(wall)) kernel::request_exit(0);
#if defined(TOKYOBUS_WINDOW)
            if (headless_vk && headless_vk->lost()) qilin::rt::fatal("%s: VK_ERROR_DEVICE_LOST (only the window's part goes on after it)", headless_vk->lost_call());
            if (qilin::host::quit_requested()) kernel::request_exit(0);
#endif
        }
#if defined(TOKYOBUS_WINDOW)
        // (As the window's end: the game's threads go on, on the software renderer, before the Vulkan one goes.)
        if (headless_vk) {
            {
                const std::lock_guard lk(g_gs_mutex);
                gs.renderer = nullptr;
            }
            headless_vk.reset();
            headless_packs.reset();
            headless_gpu->destroy();
        }
#endif
        log_sound_deadlines(*sound_out);
        sound_out.reset();
        wav.close();
        close_sound_trace();
    }
    watcher.join();
    exit_code = kernel::wait_exit();
#if defined(TOKYOBUS_WINDOW)
    if (qilin::host::quit_requested()) qilin::rt::log("the system asked the game to end");
#endif
    if (exit_code == 0 && g_shot_schedule.pending())
        qilin::rt::fatal("TOKYOBUS_SHOT_AT: the run ended before all requested pictures were captured");
    const kernel::Stats st = kernel::stats();
    qilin::rt::log("tokyobus_%s: ended (%d): %llu vertical blanks, %llu frames composed, %llu window presents, %llu kernel calls, %llu interrupts, %llu delivered alongside, %llu IOP polls alongside",
                   game.key, exit_code, static_cast<unsigned long long>(st.vblanks), static_cast<unsigned long long>(g_frames.load()),
                   static_cast<unsigned long long>(window_presents), static_cast<unsigned long long>(st.syscalls), static_cast<unsigned long long>(st.interrupts),
                   static_cast<unsigned long long>(st.lent), static_cast<unsigned long long>(st.iop_lent));
    log_interrupt_causes(st, gs.irq_counts());
    {
        // Where the running thread took its interrupts without a kernel call or a hardware access: at lifted loops'
        // back-edges (the commonest loops, by the branch's address and its function), or lent by the clock thread; and
        // the process's CPU time over the run.
        std::string loops;
        char part[96];
        for (const kernel::Stats::LoopCount& l : st.loops) {
            if (!l.n) break;
            std::snprintf(part, sizeof part, "%s%08x (in %08x) %llu", loops.empty() ? "" : ", ", l.pc, m.function_containing(l.pc),
                          static_cast<unsigned long long>(l.n));
            loops += part;
        }
        const double run_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        const double cpu_s = process_cpu_seconds();
        qilin::rt::log("delivery points: %llu at loops' back-edges (%s), %llu lent by the clock thread; the process used %.1f s of CPU in %.1f s (%.0f%% of a core)",
                       static_cast<unsigned long long>(st.loop_delivered), loops.empty() ? "none" : loops.c_str(),
                       static_cast<unsigned long long>(st.lent), cpu_s, run_s, run_s > 0 ? 100.0 * cpu_s / run_s : 0.0);
        qilin::rt::log("the game's own waits: %llu slept through, %.1f s of its time", static_cast<unsigned long long>(st.idle_waits),
                       static_cast<double>(st.idle_ns) / 1e9);
    }
    if (iop::host_times_on())
        qilin::rt::log("iop times: %llu vertical blanks raised 2 ms or more late, %llu of them a period or more, the latest %.2f ms (machine time)",
                       static_cast<unsigned long long>(st.late_vblanks), static_cast<unsigned long long>(st.missed_vblanks),
                       static_cast<double>(st.latest_vblank_ns) / 1e6);
    if (iop::host_times_on() && g_gs_thread)
        qilin::rt::log("gs times: %llu CSR reads on the game's threads waited %.1f ms in all for the GS thread; at most %llu "
                       "vertical blanks' pictures were queued at once; the handlers wrote GS registers %llu times, waiting %.1f ms",
                       static_cast<unsigned long long>(g_csr_reads.load()), static_cast<double>(g_csr_wait_ns.load()) / 1e6,
                       static_cast<unsigned long long>(g_gs_thread->backlog_max()),
                       static_cast<unsigned long long>(g_irq_gs_writes.load()), static_cast<double>(g_irq_gs_write_wait_ns.load()) / 1e6);
    iop::host_times_report();
    host_profile_report();
    finish_shot_writes();
    trace::write();  // (a run that ended before TOKYOBUS_TRACE's last blank: what was recorded)
    if (const auto path = qilin::env_path("TOKYOBUS_RAM_AT_EXIT"); !path.empty()) {
        const std::string_view ram(reinterpret_cast<const char*>(m.ram()), qilin::rt::ee::kRamSize);
        if (!qilin::host::atomic_write(path, ram))
            qilin::rt::fatal("TOKYOBUS_RAM_AT_EXIT: can't write %s", qilin::utf8_path(path).c_str());
    }
    // The settings the menu saved as it went (its destructor's, the Quit button's): on the file writer's thread.
    if (!qilin::host::wait_for_file_writes()) qilin::rt::log("settings: still being written at the exit");
    wait_for_iop_saves(std::chrono::seconds(10));
    std::fflush(nullptr);
#if defined(TOKYOBUS_WINDOW)
    qilin::host::quit_done();  // (signing out of Windows waited for the saves and settings above)
#endif
    log_program_end();
    // Guest threads are still parked on their host threads: end the process without unwinding them.
    std::_Exit(exit_code);
}

#if !defined(QILIN_IOS)
int main(int argc, char** argv) { return run(argc, argv); }
#else
namespace {

// The disc: on iPadOS there's no command line, so it's the one disc image (.iso) in the app's Documents, where the Mac
// app's "Play on iPad" copies it and the Files app shows it. None, or more than one: a message saying what to do, and
// "Check again". Empty in the self test. (Toy Commander's, for one .iso.)
std::string disc_in_documents() {
    const std::filesystem::path folder = qilin::host::ios::documents();
    for (;;) {
        std::vector<std::filesystem::path> found, sheets;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = qilin::utf8_path(it->path().filename());
            std::string ext = qilin::utf8_path(it->path().extension());
            for (char& c : ext) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
            // (Not "._" files: the Mac's resource forks, made by some copies.)
            if (name.empty() || name[0] == '.' || !it->is_regular_file(ec)) continue;
            if (ext == ".iso" || ext == ".bin") found.push_back(it->path());
            if (ext == ".cue") sheets.push_back(it->path());
        }
        // The sheet and the data file it names are one disc.
        for (const auto& sheet : sheets) {
            if (const auto source = qilin::disc_sectors::image_file(sheet)) {
                std::erase_if(found, [&](const auto& data) {
                    std::error_code ignored;
                    return std::filesystem::equivalent(data, source->path, ignored);
                });
            }
        }
        found.insert(found.end(), sheets.begin(), sheets.end());
        std::sort(found.begin(), found.end());
        if (found.size() == 1) return qilin::utf8_path(found[0]);
        std::string text;
        if (found.empty()) {
            text = "No disc image here yet. Tokyo Bus Guide is built from your own disc: put its image (.iso or .bin, with its .cue if it has one) in this app's "
                   "folder. The Mac app's \"Play on iPad\" copies it there; or use the Files app (On My iPad, Tokyo Bus Guide). "
                   "Then press Check again.";
        } else {
            text = "There's more than one disc image in this app's folder:";
            for (const auto& f : found) text += " " + qilin::utf8_path(f.filename()) + ",";
            text.back() = '.';
            text += " Leave only one there (the Files app: On My iPad, Tokyo Bus Guide), then press Check again.";
        }
        if (qilin::host::ios::self_test()) {
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: no disc: %s\n", text.c_str());
            return {};
        }
        if (!qilin::host::ios::ask(found.empty() ? "No disc" : "More than one disc", text.c_str(), "Check again", "Quit")) {
            std::fflush(nullptr);
            std::_Exit(0);
        }
    }
}

std::string g_program, g_disc;
char* g_args[3];

}  // namespace

int main(int argc, char** argv) {
    qilin::host::ios::start();
    qilin::rt::set_fatal_hook(qilin::host::ios::show_fatal);
    g_disc = disc_in_documents();
    if (qilin::host::ios::self_test()) return qilin::host::ios::self_test_display();
    g_program = argc > 0 && argv[0] ? argv[0] : "tokyobus";
    g_args[0] = g_program.data(), g_args[1] = g_disc.data(), g_args[2] = nullptr;
    // On a stack as large as the desktop game's (iOS gives the main thread 1 MB): lifted calls nest as deeply as the guest's.
    return qilin::host::ios::run_on_big_stack([](void*) {
        try {
            return run(2, g_args);
        } catch (const std::exception& e) {  // nothing may be thrown past the stack's switch
            qilin::rt::fatal("%s", e.what());
        } catch (...) {
            qilin::rt::fatal("an exception nobody caught");
        }
    }, nullptr, 16u << 20);
}
#endif
