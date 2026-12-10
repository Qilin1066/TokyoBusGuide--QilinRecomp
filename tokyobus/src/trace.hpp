// TOKYOBUS_TRACE (a development aid, never a way to play): a record of what every thread did, vertical blank by
// vertical blank, for finding why a frame was late. TOKYOBUS_TRACE=<first blank>-<last blank> records between those
// blanks: each guest thread's calls into the kernel (a syscall's number, with its first argument) and its switches,
// the IOP services' RPC calls, the DMA transfers' starts and ends by channel, the GS's frames handed to the display,
// and any part of a frame the renderer reports. Written as `trace.bin` in the current folder when the last blank is
// reached or the program ends (write()).
//
// An event costs a clock read, an atomic add and a 24-byte store; with TOKYOBUS_TRACE unset, one relaxed load. The
// events go into one buffer made at the start (TOKYOBUS_TRACE_EVENTS, 8 million if not given: 192 MB); once it is full
// the rest are counted, not kept.
//
// trace.bin: "TBGTRACE", u32 version (1), u32 name count, u64 events kept, u64 events lost; then each name (u32 space,
// u32 key, u32 length, its bytes: space 0 a call's key, space 1 a name()'s number); then the events (Event, 24 bytes,
// little-endian).
//
// Header-only but for the start and the writing (trace.cpp): code that records events needs no machine.
//
// Runtime code: no std::format.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace tokyobus::trace {

enum class Kind : uint16_t {
    Enter = 1,     // a call into the kernel or a service: key the syscall's number (or kRpc | the server's id), arg $a0
    Leave,         // its return (key as its Enter's)
    Thread,        // a guest thread begins to run on its host thread (key: its priority)
    Wait,          // a guest thread waits (key: what on: a semaphore's id, kWaitVblank, ...)
    Wake,          // and is woken
    Vblank,        // a vertical blank starts (arg: its number)
    DmaStart,      // a DMA channel starts (key: the channel, 0-9; arg: its MADR)
    DmaEnd,        // and ends (key: the channel)
    Frame,         // the GS's picture handed to the display (arg: the frame's number)
    Part,          // a part of a frame, at its end (key: kPart..., arg: its amount)
    Label,         // anything else worth a mark (key: a name()'s number, arg: a value)
};

// Part's keys (ns, but kPartDraws a count).
enum : uint32_t {
    kPartDraws = 1, kPartDrawNs, kPartUploadNs, kPartVuNs, kPartPresentNs, kPartSoundNs,
    kPartCpuNs = 40,  // a thread's own processor time (Windows counts it in 15.6 ms ticks: meaningful only over many frames)
};

inline constexpr uint32_t kRpc = 0x80000000u;      // Enter's key for an IOP service's RPC call (| its server id)
inline constexpr uint32_t kWaitVblank = 0xFFFF0000u;
// The host threads that are no guest thread, by the ids they are recorded under.
inline constexpr uint32_t kVblankThread = 0xFFFF0001u, kRendererThread = 0xFFFF0002u, kSoundThread = 0xFFFF0003u;

struct Event {
    uint64_t t;  // ns since the trace's start
    uint32_t thread, key, arg;
    Kind kind;
    uint16_t flags;
};
static_assert(sizeof(Event) == 24);

struct Buffer {
    std::atomic<bool> on{false};
    Event* events = nullptr;
    uint64_t capacity = 0;
    std::atomic<uint64_t> next{0};
    std::chrono::steady_clock::time_point start{};
};
inline Buffer g_buffer;
inline thread_local uint32_t t_thread = 0;  // the calling thread's id in the trace (the guest thread's, or a kThread one)

inline bool on() { return g_buffer.on.load(std::memory_order_relaxed); }

inline uint64_t now_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g_buffer.start).count());
}

// An event of the calling thread's, at `t` (now_ns()).
inline void note_at(uint64_t t, Kind kind, uint32_t key = 0, uint32_t arg = 0, uint16_t flags = 0) {
    const uint64_t i = g_buffer.next.fetch_add(1, std::memory_order_relaxed);
    if (i < g_buffer.capacity) g_buffer.events[i] = {t, t_thread, key, arg, kind, flags};
}
inline void note(Kind kind, uint32_t key = 0, uint32_t arg = 0, uint16_t flags = 0) {
    if (on()) note_at(now_ns(), kind, key, arg, flags);
}

// trace.cpp. start: reads TOKYOBUS_TRACE (at the program's start). at_vblank: the vertical blank's thread at each blank
// (turns the record on and off). write: writes trace.bin, if a trace was asked for (once).
void start();
void at_vblank(uint64_t blank);
void write();
// A name for the trace's table, by its number: the same text, the same number.
uint32_t name(const char* text);
// Names for Enter's keys in trace.bin (a syscall's name by its number, a service's by its id): the machine's, given
// once at the start; without one the keys are written as numbers.
void set_call_namer(const char* (*namer)(uint32_t key));
// The calling thread's processor time, in ns (on Windows in steps of the scheduler's tick, 15.6 ms).
uint64_t thread_cpu_ns();

}  // namespace tokyobus::trace
