// The EE's DMA controller (dmac.hpp).
#include "dmac.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "host_profile.hpp"
#include "intc.hpp"
#include "machine.hpp"
#include "thread_host.hpp"
#include "qilin/host/thread_priority.hpp"
#include "qilin/rt/report.hpp"
#include "trace.hpp"
#include "vif.hpp"

namespace tokyobus::dmac {

namespace {

constexpr uint32_t kChannelBase[kChannels] = {0x10008000, 0x10009000, 0x1000A000, 0x1000B000, 0x1000B400,
                                              0x1000C000, 0x1000C400, 0x1000C800, 0x1000D000, 0x1000D400};
constexpr uint32_t kStr = 1u << 8, kTie = 1u << 7, kTte = 1u << 6;

struct State {
    bool started = false;     // a transfer is under way (STR seen)
    bool end = false;         // the chain's last tag has been read: the transfer ends with its data
    bool waiting = false;     // channel gated or GIF FIFO full
    std::vector<uint32_t> leftover;  // VIF: words of a quadword not yet taken when it stalled
};

std::recursive_mutex g_mutex;
Regs g_regs[kChannels];
State g_state[kChannels];
std::atomic<uint64_t> g_starts[kChannels];
// D_CTRL as the kernel leaves it for the game: DMAE set (tbg1 starts VIF1 chains without ever writing D_CTRL).
uint32_t g_ctrl = 1, g_pcr = 0, g_sqwc = 0, g_rbsr = 0, g_rbor = 0, g_stadr = 0, g_enable = 0x1201;
std::vector<U128> g_gif;  // the GIF channel's quadwords of the transfer under way
constexpr uint32_t kGifFifoSize = 16;
std::vector<U128> g_gif_masked;  // PATH3 data held until both masks are clear
uint32_t g_gif_mode = 0;

// VIF1's chains on a thread of their own (dmac.hpp, "VIF1 alongside the EE").
struct Worker {
    std::mutex m;
    std::condition_variable cv;
    bool job = false;                 // a chain to run
    std::atomic<bool> busy{false};    // a chain posted and not yet finished
    std::atomic<std::thread::id> id{};  // the worker's (set by it before it takes a chain)
};
Worker* g_worker = nullptr;  // null: VIF1's chains run on the thread that starts them (TOKYOBUS_VIF1_SYNC=1)
std::once_flag g_worker_once;

uint8_t* qword(uint32_t address) {
    Machine& m = machine();
    if (address & 0x80000000u) return m.scratch() + (address & 0x3FF0u);
    return m.ram() + (address & 0x01FFFFF0u);
}

bool path3_masked() { return (g_gif_mode & 1u) || vif(1).path3_masked(); }

bool enabled(unsigned ch) {
    const bool priority_allowed = !(g_pcr & 0x80000000u) || (g_pcr & (1u << (ch + 16)));
    return priority_allowed && (g_ctrl & 1u) && !(g_enable & 0x10000u);
}

// Gives `n` quadwords at MADR to the channel's device, MADR and QWC moving on. False if the device stalled (VIF).
bool move(unsigned ch, Regs& r) {
    Machine& m = machine();
    State& st = g_state[ch];
    while (r.qwc > 0) {
        uint32_t n = r.qwc;
        if (!(r.madr & 0x80000000u)) {
            // Up to the end of RDRAM at a time (an address past it wraps).
            const uint32_t left = (qilin::rt::ee::kRamSize - (r.madr & 0x01FFFFF0u)) / 16u;
            if (n > left) n = left;
        } else {
            const uint32_t left = (qilin::rt::ee::kScratchSize - (r.madr & 0x3FF0u)) / 16u;
            if (n > left) n = left;
        }
        const uint8_t* src = qword(r.madr);
        switch (ch) {
            case kVif0:
            case kVif1: {
                Vif& v = vif(ch);
                const std::span<const uint32_t> words(reinterpret_cast<const uint32_t*>(src), n * 4u);
                const size_t taken = v.feed(words);
                if (v.stalled()) {
                    st.leftover.assign(words.begin() + static_cast<std::ptrdiff_t>(taken), words.end());
                    r.madr += n * 16u;
                    r.qwc -= n;
                    return false;
                }
                break;
            }
            case kGif: {
                const bool masked = path3_masked();
                auto& output = masked ? g_gif_masked : g_gif;
                if (masked) {
                    n = std::min(n, kGifFifoSize - static_cast<uint32_t>(output.size()));
                    if (n == 0) {
                        st.waiting = true;
                        return false;
                    }
                }
                const size_t at = output.size();
                output.resize(at + n);
                std::memcpy(output.data() + at, src, n * 16u);
                break;
            }
            case kSprTo: {
                // Interleave (mode 2) is handled by the caller; here: plain copy to the scratchpad at SADR.
                for (uint32_t k = 0; k < n; ++k) {
                    std::memcpy(m.scratch() + (r.sadr & 0x3FF0u), src + k * 16u, 16);
                    r.sadr = (r.sadr + 16u) & 0x3FF0u;
                }
                break;
            }
            case kSprFrom: {
                uint8_t* dst = qword(r.madr);
                for (uint32_t k = 0; k < n; ++k) {
                    const uint8_t* source = m.scratch() + (r.sadr & 0x3FF0u);
                    if (dst + k * 16u != source) std::memcpy(dst + k * 16u, source, 16);
                    r.sadr = (r.sadr + 16u) & 0x3FF0u;
                }
                break;
            }
            default:
                qilin::rt::fatal("DMA channel %u (%s): transfers are not implemented", ch, channel_name(ch));
        }
        r.madr += n * 16u;
        r.qwc -= n;
    }
    return true;
}

void complete(unsigned ch) {
    Regs& r = g_regs[ch];
    State& st = g_state[ch];
    r.chcr &= ~kStr;
    st.started = st.end = st.waiting = false;
    trace::note(trace::Kind::DmaEnd, ch);
    if (ch == kGif && !g_gif.empty()) {
        std::vector<U128> q;
        q.swap(g_gif);
        Ports& p = machine().ports();
        if (!p.gif) qilin::rt::fatal("GIF DMA: the GS (part F) is not linked");
        p.gif(3, q);
    }
    intc::dma_done(ch);
}

// Interleave (SPR channels, mode 2): TQWC quadwords moved, SQWC skipped on the memory side, until QWC is done.
void interleave(unsigned ch, Regs& r) {
    const uint32_t sqwc = g_sqwc & 0xFFu, tqwc = (g_sqwc >> 16) & 0xFFu;
    // (TQWC 0 isn't documented: not "the whole transfer", not "nothing". Stop rather than guess.)
    if (!tqwc) qilin::rt::fatal("DMA %s: interleave with D_SQWC.TQWC 0 (D_SQWC %08x)", channel_name(ch), g_sqwc);
    while (r.qwc > 0) {
        Regs part = r;
        const uint32_t n = tqwc < r.qwc ? tqwc : r.qwc;
        part.qwc = n;
        move(ch, part);
        r.sadr = part.sadr;
        r.qwc -= n;
        r.madr = part.madr + sqwc * 16u;
    }
}

// SPR_FROM in destination chain mode, from where it stands, until its end.
void spr_destination_chain(Regs& r, State& st) {
    const bool from_spr_stall_source = ((g_ctrl >> 4) & 3u) == 2u;
    for (unsigned tags = 0; tags < (1u << 22); ++tags) {
        if (r.qwc) {
            move(kSprFrom, r);
            if (from_spr_stall_source && ((r.chcr >> 28) & 7u) == 0) g_stadr = r.madr;
        }
        if (st.end) {
            complete(kSprFrom);
            return;
        }

        // Destination chains carry their tags in scratchpad and place the following data at each tag's address.
        uint32_t tag[2];
        std::memcpy(tag, qword(0x80000000u | r.sadr), sizeof tag);
        r.sadr = (r.sadr + 16u) & 0x3FF0u;
        const uint32_t id = (tag[0] >> 28) & 7u;
        if (id != 0 && id != 1 && id != 7)
            qilin::rt::fatal("DMA SPR_FROM: an invalid destination chain tag %08x", tag[0]);
        r.chcr = (r.chcr & 0xFFFFu) | (tag[0] & 0xFFFF0000u);
        r.qwc = tag[0] & 0xFFFFu;
        r.madr = tag[1] & 0xFFFFFFF0u;
        if (id == 0 && from_spr_stall_source) g_stadr = r.madr;
        st.end = id == 7 || ((tag[0] & 0x80000000u) && (r.chcr & kTie));
    }
    qilin::rt::fatal("DMA SPR_FROM: a destination chain of more than 4 million tags");
}

// The transfer of a channel, up to completion or a stall.
void run(unsigned ch) {
    Regs& r = g_regs[ch];
    State& st = g_state[ch];
    if (!(r.chcr & kStr)) return;
    if (!enabled(ch)) {
        st.waiting = true;
        return;
    }
    st.waiting = false;
    if (ch == kSif0 || ch == kSif1 || ch == kSif2) {
        Ports& p = machine().ports();
        if (!p.sif_channel) qilin::rt::fatal("DMA %s started: SIF (part G) is not linked", channel_name(ch));
        p.sif_channel(ch);  // part G calls finish(ch)
        return;
    }
    if (ch == kIpuFrom || ch == kIpuTo) qilin::rt::fatal("DMA %s started: the IPU is not used by these games and not implemented", channel_name(ch));
    if (((g_ctrl >> 2) & 3u) != 0 && (ch == kVif1 || ch == kGif)) qilin::rt::fatal("DMA %s with the MFIFO (D_CTRL %08x) is not implemented", channel_name(ch), g_ctrl);

    const uint32_t mode = (r.chcr >> 2) & 3u;
    if (ch == kVif1 && !(r.chcr & 1u)) {
        // VIF1 to memory: what the GS sends back (a host-local transfer), quadword by quadword.
        if (mode != 0) qilin::rt::fatal("DMA VIF1 to memory in chain mode is not implemented");
        Ports& p = machine().ports();
        if (!p.gs_readback) qilin::rt::fatal("a GS-to-memory transfer: the GS (part F) is not linked");
        std::vector<U128> q(r.qwc);
        const size_t got = std::min(p.gs_readback(q), q.size());
        for (size_t k = 0; k < got; ++k) std::memcpy(qword(r.madr + static_cast<uint32_t>(k) * 16u), &q[k], 16);
        r.madr += static_cast<uint32_t>(got) * 16u;
        r.qwc -= static_cast<uint32_t>(got);
        complete(ch);
        return;
    }
    if (mode == 2) {
        if (ch != kSprFrom && ch != kSprTo) qilin::rt::fatal("DMA %s in interleave mode: only the scratchpad's channels have it", channel_name(ch));
        interleave(ch, r);
        complete(ch);
        return;
    }
    if (mode == 3) qilin::rt::fatal("DMA %s: CHCR %08x has mode 3, which isn't one", channel_name(ch), r.chcr);
    if (mode == 1 && ch == kSprFrom) {
        spr_destination_chain(r, st);
        return;
    }

    // VIF: the words left over from a stall first.
    if ((ch == kVif0 || ch == kVif1) && !st.leftover.empty()) {
        std::vector<uint32_t> left;
        left.swap(st.leftover);
        const size_t taken = vif(ch).feed(left);
        if (vif(ch).stalled()) {
            st.leftover.assign(left.begin() + static_cast<std::ptrdiff_t>(taken), left.end());
            return;
        }
    }

    for (int guard = 0;; ++guard) {
        if (guard > (1 << 22)) qilin::rt::fatal("DMA %s: a chain of more than 4 million tags (a loop?) at TADR %08x", channel_name(ch), r.tadr);
        if (r.qwc > 0 && !move(ch, r)) return;  // stalled: the VIF's FBRST.STC goes on
        if (mode == 0 || st.end) {
            complete(ch);
            return;
        }
        // The next tag.
        const uint8_t* tp = qword(r.tadr);
        uint64_t tag;
        std::memcpy(&tag, tp, 8);
        const uint32_t qwc = static_cast<uint32_t>(tag & 0xFFFFu);
        const uint32_t id = static_cast<uint32_t>(tag >> 28) & 7u;
        const bool irq = (tag >> 31) & 1u;
        const uint32_t addr = (static_cast<uint32_t>(tag >> 32) & 0x7FFFFFF0u) | (static_cast<uint32_t>(tag >> 63) << 31);
        r.chcr = (r.chcr & 0xFFFFu) | (static_cast<uint32_t>(tag) & 0xFFFF0000u);
        r.qwc = qwc;
        if ((r.chcr & kTte) && (ch == kVif0 || ch == kVif1)) {
            uint32_t w[2];
            std::memcpy(w, tp + 8, 8);
            const size_t taken = vif(ch).feed(w);
            if (taken < 2) st.leftover.assign(w + taken, w + 2);
        }
        uint32_t asp = (r.chcr >> 4) & 3u;
        switch (id) {
            case 0:  // refe
                r.madr = addr;
                r.tadr += 16;
                st.end = true;
                break;
            case 1:  // cnt
                r.madr = r.tadr + 16;
                r.tadr = r.madr + qwc * 16u;
                break;
            case 2:  // next
                r.madr = r.tadr + 16;
                r.tadr = addr;
                break;
            case 3:  // ref
            case 4:  // refs (stall control: the transfers here are never ahead of their source)
                r.madr = addr;
                r.tadr += 16;
                break;
            case 5:  // call
                r.madr = r.tadr + 16;
                if (asp >= 2) qilin::rt::fatal("DMA %s: a call tag with both ASR in use (TADR %08x)", channel_name(ch), r.tadr);
                (asp == 0 ? r.asr0 : r.asr1) = r.madr + qwc * 16u;
                ++asp;
                r.tadr = addr;
                break;
            case 6:  // ret
                r.madr = r.tadr + 16;
                if (asp > 0) {
                    --asp;
                    r.tadr = asp == 0 ? r.asr0 : r.asr1;
                } else {
                    st.end = true;
                }
                break;
            default:  // end
                r.madr = r.tadr + 16;
                st.end = true;
                break;
        }
        r.chcr = (r.chcr & ~0x30u) | (asp << 4);
        if (irq && (r.chcr & kTie)) st.end = true;
        if ((ch == kVif0 || ch == kVif1) && vif(ch).stalled()) return;
    }
}

void worker_main(Worker* w) {
    w->id.store(std::this_thread::get_id(), std::memory_order_release);
    profile_host_thread("VIF1");
    (void)qilin::host::raise_this_thread(qilin::host::ThreadRole::game);
    for (;;) {
        {
            std::unique_lock lk(w->m);
            w->cv.wait(lk, [w] { return w->job; });
            w->job = false;
        }
        // Without g_mutex: the EE waits for the chain before it touches anything the chain does (sync()), and
        // the other channels (SPR, SIF) go on meanwhile, as on the console.
        run(kVif1);
        {
            const std::lock_guard lk(w->m);
            w->busy.store(false, std::memory_order_release);
        }
        w->cv.notify_all();
    }
}

Worker* worker() {
    std::call_once(g_worker_once, [] {
        const char* v = std::getenv("TOKYOBUS_VIF1_SYNC");
        if (v && *v && *v != '0') {
            qilin::rt::log("DMAC: VIF1's chains run on the thread that starts them (TOKYOBUS_VIF1_SYNC)");
            return;
        }
        auto* w = new Worker;  // (lives as long as the process; its thread is detached)
        // A guest thread's host thread (thread_host.hpp): it runs VU1's translated programs and their XGKICKs, so it
        // gets their stack (8 MiB, where std::thread had the system's default: 512 KB on macOS) and, on Linux and
        // macOS, a signal stack of its own, without which a used-up stack there ended the game without a report.
        GuestThread t([w] { worker_main(w); });
        t.detach();
        g_worker = w;
    });
    return g_worker;
}

// What a VIF1 chain running alongside may touch here: VIF1's and GIF's channels (a GIF transfer waiting for PATH3
// starts from the chain), and D_CTRL / D_ENABLEW written (they restart waiting channels). Reading D_STAT, D_PCR
// or the other channels doesn't wait: the chain's D_STAT bit comes when it ends, as on the console.
bool vif1_touches(uint32_t a, bool write) {
    if ((a >= 0x10009000u && a < 0x10009100u) || (a >= 0x1000A000u && a < 0x1000A100u)) return true;
    return write && (a == 0x1000E000u || a == 0x1000E020u || a == 0x1000F590u);
}

// A VIF1 chain started: on the worker if there is one (the caller holds g_mutex: the worker starts once it's let go).
void start_vif1() {
    Worker* w = worker();
    if (!w) return run(kVif1);
    {
        const std::lock_guard lk(w->m);
        w->busy.store(true, std::memory_order_release);
        w->job = true;
    }
    w->cv.notify_all();
}

}  // namespace

void sync() {
    Worker* w = g_worker;
    if (!w || !w->busy.load(std::memory_order_acquire) || std::this_thread::get_id() == w->id.load(std::memory_order_acquire)) return;
    std::unique_lock lk(w->m);
    w->cv.wait(lk, [w] { return !w->busy.load(std::memory_order_acquire); });
}

const char* channel_name(unsigned ch) {
    static const char* const kNames[kChannels] = {"VIF0", "VIF1", "GIF", "IPU_FROM", "IPU_TO", "SIF0", "SIF1", "SIF2", "SPR_FROM", "SPR_TO"};
    return ch < kChannels ? kNames[ch] : "?";
}

Regs& regs(unsigned ch) { return g_regs[ch]; }

bool handles(uint32_t a) {
    if (a >= 0x10008000u && a < 0x1000E000u) {
        for (unsigned ch = 0; ch < kChannels; ++ch)
            if (a - kChannelBase[ch] < 0x90u && ((a - kChannelBase[ch]) & 0xFu) == 0) return true;
        return false;
    }
    return (a >= 0x1000E000u && a <= 0x1000E060u && (a & 0xFu) == 0) || a == 0x1000F520u || a == 0x1000F590u;
}

uint32_t read(uint32_t a) {
    if (vif1_touches(a, false)) sync();
    const std::lock_guard lk(g_mutex);
    switch (a) {
        case 0x1000E000: return g_ctrl;
        case 0x1000E010: return intc::d_stat();
        case 0x1000E020: return g_pcr;
        case 0x1000E030: return g_sqwc;
        case 0x1000E040: return g_rbsr;
        case 0x1000E050: return g_rbor;
        case 0x1000E060: return g_stadr;
        case 0x1000F520: return g_enable;
        case 0x1000F590: return g_enable;
        default: break;
    }
    for (unsigned ch = 0; ch < kChannels; ++ch) {
        if (a - kChannelBase[ch] >= 0x90u) continue;
        const Regs& r = g_regs[ch];
        switch (a - kChannelBase[ch]) {
            case 0x00: return r.chcr;
            case 0x10: return r.madr;
            case 0x20: return r.qwc & 0xFFFFu;
            case 0x30: return r.tadr;
            case 0x40: return r.asr0;
            case 0x50: return r.asr1;
            case 0x80: return r.sadr;
            default: return 0;
        }
    }
    return 0;
}

void write(uint32_t a, uint32_t v) {
    if (vif1_touches(a, true)) sync();
    const std::lock_guard lk(g_mutex);
    switch (a) {
        case 0x1000E000:
        case 0x1000E020:
        case 0x1000F590:
            if (a == 0x1000E000) g_ctrl = v & 0x7FFu;
            else if (a == 0x1000E020) g_pcr = v & 0x83FF03FFu;
            else g_enable = v;
            for (unsigned ch = 0; ch < kChannels; ++ch)
                if (g_state[ch].waiting && enabled(ch)) run(ch);
            return;
        case 0x1000E010: intc::write_d_stat(v); return;
        case 0x1000E030: g_sqwc = v & 0x00FF00FFu; return;
        case 0x1000E040: g_rbsr = v & 0x7FFFFFF0u; return;
        case 0x1000E050: g_rbor = v & 0x7FFFFFF0u; return;
        case 0x1000E060: g_stadr = v & 0x7FFFFFF0u; return;
        case 0x1000F520: return;
        default: break;
    }
    for (unsigned ch = 0; ch < kChannels; ++ch) {
        if (a - kChannelBase[ch] >= 0x90u) continue;
        Regs& r = g_regs[ch];
        switch (a - kChannelBase[ch]) {
            case 0x00: {
                const bool start = (v & kStr) != 0;
                if (r.chcr & kStr) {
                    // While active, only STR can be cleared. No buffered words belong to a later transfer.
                    if (!start) {
                        r.chcr &= ~kStr;
                        g_state[ch] = State{};
                    }
                    return;
                }
                r.chcr = v;
                if (start) {
                    g_starts[ch].fetch_add(1, std::memory_order_relaxed);
                    trace::note(trace::Kind::DmaStart, ch, r.madr);
                    State& st = g_state[ch];
                    st.started = true;
                    const uint32_t id = (v >> 28) & 7u;
                    st.end = r.qwc > 0 && (id == 7 || (id == 0 && ch != kSprFrom));
                    // What a normal or interleave transfer does with QWC 0 is not documented (moving nothing, or
                    // 0x10000 quadwords if the count wraps): stop rather than guess. (SIF channels: part G's.)
                    if (const uint32_t mode = (r.chcr >> 2) & 3u;
                        (mode == 0 || mode == 2) && !r.qwc && ch != kSif0 && ch != kSif1 && ch != kSif2)
                        qilin::rt::fatal("DMA %s: a %s transfer started with QWC 0 (CHCR %08x, MADR %08x)",
                                         channel_name(ch), mode ? "interleave" : "normal", v, r.madr);
                    if (ch == kVif1 && (r.chcr & 1u)) start_vif1();  // (to memory, the GS's readback: here)
                    else run(ch);
                }
                return;
            }
            case 0x10: r.madr = v & 0xFFFFFFF0u; return;
            case 0x20: r.qwc = v & 0xFFFFu; return;
            case 0x30: r.tadr = v & 0xFFFFFFF0u; return;
            case 0x40: r.asr0 = v & 0xFFFFFFF0u; return;
            case 0x50: r.asr1 = v & 0xFFFFFFF0u; return;
            case 0x80: r.sadr = v & 0x3FF0u; return;
            default: return;
        }
    }
}

void finish(unsigned ch) {
    const std::lock_guard lk(g_mutex);
    complete(ch);
}

void vif_resumed(unsigned unit) {
    const std::lock_guard lk(g_mutex);
    if (g_regs[unit].chcr & kStr) run(unit);
}

uint32_t gif_mode() {
    const std::lock_guard lk(g_mutex);
    return g_gif_mode;
}

uint32_t gif_status() {
    const std::lock_guard lk(g_mutex);
    return g_gif_mode | (vif(1).path3_masked() ? 2u : 0u) | (g_gif_masked.empty() ? 0u : 1u << 6) |
           (static_cast<uint32_t>(g_gif_masked.size()) << 24);
}

void set_gif_mode(uint32_t value) {
    const std::lock_guard lk(g_mutex);
    const bool was_masked = path3_masked();
    g_gif_mode = value & 5u;
    if (was_masked && !path3_masked()) path3_unmasked();
}

void gif_write_fifo(const U128& value) {
    const std::lock_guard lk(g_mutex);
    if (path3_masked()) {
        if (g_gif_masked.size() == kGifFifoSize)
            qilin::rt::fatal("GIF: the CPU wrote to a full FIFO");
        g_gif_masked.push_back(value);
        return;
    }
    Ports& ports = machine().ports();
    if (!ports.gif) qilin::rt::fatal("the GIF FIFO is written: the GS (part F) is not linked");
    ports.gif(3, std::span<const U128>(&value, 1));
}

void path3_unmasked() {
    const std::lock_guard lk(g_mutex);
    if (path3_masked()) return;
    if (!g_gif_masked.empty()) {
        // What the transfer under way gave before the mask came goes first: it is older than the held FIFO data.
        std::vector<U128> buffered;
        buffered.swap(g_gif);
        buffered.insert(buffered.end(), g_gif_masked.begin(), g_gif_masked.end());
        g_gif_masked.clear();
        Ports& p = machine().ports();
        if (!p.gif) qilin::rt::fatal("GIF DMA: the GS (part F) is not linked");
        p.gif(3, buffered);
    }
    if (g_state[kGif].waiting) run(kGif);
}

uint64_t starts(unsigned ch) { return ch < kChannels ? g_starts[ch].load(std::memory_order_relaxed) : 0; }

bool cpcond0() {
    sync();
    const std::lock_guard lk(g_mutex);
    for (unsigned ch = 0; ch < kChannels; ++ch)
        if ((g_pcr >> ch) & 1u && (g_regs[ch].chcr & kStr)) return false;
    return true;
}

void reset() {
    sync();
    const std::lock_guard lk(g_mutex);
    for (auto& r : g_regs) r = Regs{};
    for (auto& s : g_state) s = State{};
    g_pcr = g_sqwc = g_rbsr = g_rbor = g_stadr = 0;
    g_ctrl = 1;  // DMAE, as the kernel leaves it
    g_enable = 0x1201;
    g_gif.clear();
    g_gif_masked.clear();
    g_gif_mode = 0;
}

}  // namespace tokyobus::dmac
