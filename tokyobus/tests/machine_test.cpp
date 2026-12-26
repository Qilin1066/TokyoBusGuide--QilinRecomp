// The machine's tests (no game data, no other part): the scheduler's semantics through the kernel's calls, interrupt
// handlers and alarms, DMA chain walking, VIF UNPACK against a separately written reference (machine_vif_ref.hpp).
//
// The "guest functions" here are C++ functions of the lifted functions' shape at made-up addresses.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "dmac.hpp"
#include "game_waits.hpp"
#include "intc.hpp"
#include "kernel.hpp"
#include "machine.hpp"
#include "machine_vif_ref.hpp"
#include "pause.hpp"
#include "qilin/path.hpp"
#include "thread.hpp"
#include "timer.hpp"
#include "vif.hpp"
#include "wake_margin.hpp"

using namespace tokyobus;
using qilin::rt::ee::FunctionEntry;

namespace {

int g_failures = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                              \
        }                                                                              \
    } while (0)

int32_t sys(Cpu& c, int32_t n, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) {
    c.gpr[3].d[0] = static_cast<uint64_t>(static_cast<int64_t>(n));
    c.gpr[4].d[0] = a0;
    c.gpr[5].d[0] = a1;
    c.gpr[6].d[0] = a2;
    c.gpr[7].d[0] = a3;
    c.bus->syscall(c, 0);
    return c.gpr[2].sw[0];
}

// (Atomic: the spinning loop's word is written by a handler the clock thread may run alongside it.)
void put32(uint32_t a, uint32_t v) { std::atomic_ref(*reinterpret_cast<uint32_t*>(machine().host(a, 4))).store(v, std::memory_order_relaxed); }
uint32_t get32(uint32_t a) { return std::atomic_ref(*reinterpret_cast<uint32_t*>(machine().host(a, 4))).load(std::memory_order_relaxed); }

void test_disc_path() {
    namespace fs = std::filesystem;
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path image = fs::temp_directory_path() / u8"tokyobus-disc_保_é_";
    image += std::to_string(tick) + ".iso";
    constexpr size_t sector_bytes = 2048;
    constexpr uint32_t directory_sector = 19, file_sector = 21;
    constexpr char name[] = "SYSTEM.CNF";
    constexpr char contents[] = "BOOT2 = cdrom0:\\TEST.ELF;1";
    std::vector<uint8_t> iso((file_sector + 1) * sector_bytes);
    uint8_t* boot_record = iso.data() + 16 * sector_bytes;
    std::memcpy(boot_record + 1, "CD001", 5);
    boot_record[6] = 1;
    uint8_t* descriptor = iso.data() + 17 * sector_bytes;
    descriptor[0] = 1;
    std::memcpy(descriptor + 1, "CD001", 5);
    descriptor[6] = 1;
    descriptor[129] = descriptor[130] = 8;
    const auto put_both32 = [](uint8_t* bytes, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) bytes[i] = bytes[7 - i] = uint8_t(value >> (8 * i));
    };
    descriptor[156] = 34;  // root record length
    descriptor[157] = 1;   // one extended attribute block before the directory
    put_both32(descriptor + 158, directory_sector - 1);
    put_both32(descriptor + 166, sector_bytes + 42);
    descriptor[181] = 2;  // directory flag
    descriptor[188] = 1;  // root identifier length
    uint8_t* record = iso.data() + directory_sector * sector_bytes;
    record[0] = 44;
    record[1] = 1;  // one extended attribute block before the file
    put_both32(record + 2, file_sector - 1);
    put_both32(record + 10, sizeof contents - 1);
    record[32] = sizeof name - 1;
    std::memcpy(record + 33, name, sizeof name - 1);
    constexpr char extensionless[] = "TRACK.;1";
    uint8_t* other = record + sector_bytes;  // padding in the first directory sector
    other[0] = 42;
    put_both32(other + 2, file_sector);
    put_both32(other + 10, sizeof contents - 1);
    other[32] = sizeof extensionless - 1;
    std::memcpy(other + 33, extensionless, sizeof extensionless - 1);
    std::memcpy(iso.data() + file_sector * sector_bytes, contents, sizeof contents - 1);
    {
        std::ofstream file(image, std::ios::binary);
        file.write(reinterpret_cast<const char*>(iso.data()), static_cast<std::streamsize>(iso.size()));
        file.close();
        CHECK(file.good());
        if (!file) return;
    }
    bool found = false;
    const auto file = read_disc_file(qilin::utf8_path(image), name, found);
    CHECK(found && std::string(file.begin(), file.end()) == contents);
    CHECK(read_disc_file(qilin::utf8_path(image), "SYSTEM.CNF/OTHER", found).empty() && !found);
    CHECK(read_disc_file(qilin::utf8_path(image), "SYSTEM.CNF/", found).empty() && !found);
    CHECK(read_disc_file(qilin::utf8_path(image), "\\/system.cnf;1", found) == file && found);
    CHECK(read_disc_file(qilin::utf8_path(image), "track", found) == file && found);
    fs::remove(image);
}

void test_launch_image() {
    Machine local;
    const GuestFn a = [](Cpu&) {};
    const GuestFn b = [](Cpu& c) { c.gpr[2].d[0] = 1; };
    constexpr uint32_t start = 0x00100000;
    const FunctionEntry entries[] = {{start, a}, {start + 8, b}};
    local.set_functions(entries, std::size(entries));
    CHECK(local.find(0x80100000) == a && local.find(0xA0100000) == a);
    CHECK(local.find(0x82100000) == nullptr && local.find(0x30100000) == nullptr);
    // RDRAM by data access: kuseg's uncached (0x2) and uncached accelerated (0x3) mirrors and kseg0/1, not kseg0/1's
    // register halves (0x9, 0xB) nor past 32 MiB.
    namespace ee = qilin::rt::ee;
    CHECK(ee::ram_offset(0x30100000) == 0x100000 && ee::ram_offset(0x20100000) == 0x100000 && ee::ram_offset(0xA0100000) == 0x100000);
    CHECK(ee::ram_offset(0x90000000) == ~0u && ee::ram_offset(0xB0000000) == ~0u && ee::ram_offset(0x32000000) == ~0u);
    CHECK(local.find(start + 4) == nullptr);
    local.alias_function(0x80100004, start);
    CHECK(local.find(start + 4) == a && local.find(0xA0100004) == a);
    local.alias_function(0x80100004, start + 8);
    CHECK(local.find(start + 4) == b);
    local.alias_function(start + 0x100, start);
    CHECK(local.find(start + 0x100) == a);
    local.set_functions(entries, std::size(entries));
    CHECK(local.find(start + 4) == nullptr && local.find(start + 0x100) == nullptr);
    CHECK(local.host(qilin::rt::ee::kScratchBase + qilin::rt::ee::kScratchSize - 4, 4));
    CHECK(!local.host(qilin::rt::ee::kScratchBase + qilin::rt::ee::kScratchSize - 4, 5));

    // A stripped ELF with PT_MIPS_REGINFO and two loadable segments.
    std::vector<uint8_t> elf(0xD4, 0);
    const auto field = [&](size_t at, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) elf[at + i] = static_cast<uint8_t>(value >> (8u * i));
    };
    std::memcpy(elf.data(), "\x7F" "ELF\1\1\1", 7);
    field(16, 2u | (8u << 16));  // ET_EXEC, EM_MIPS
    field(20, 1);
    field(24, start);
    field(28, 0x34);
    field(40, 0x34u | (32u << 16));
    field(44, 3);  // three program entries, no section table
    field(0x34, 0x70000000u);
    field(0x38, 0xB4);
    field(0x44, 24);
    field(0x48, 24);
    field(0xC8, 0x00104000u);
    field(0x54, 1);
    field(0x58, 0xCC);
    field(0x5C, start);
    field(0x64, 8);
    field(0x68, 12);
    field(0x74, 1);
    field(0x78, 0xD4);  // a BSS-only load, with the file offset exactly at EOF
    field(0x7C, start + 0x20);
    field(0x88, 4);     // memory size
    field(0xCC, 0x11223344u);
    field(0xD0, 0x55667788u);
    std::memset(local.host(start, 0x24), 0xAA, 0x24);
    const BootImage loaded = local.load_elf(elf);
    CHECK(loaded.gp == 0x00104000u && loaded.low == start && loaded.high == start + 0x24);
    CHECK(local.host(start, 1)[0] == 0x44 && local.host(start + 7, 1)[0] == 0x55);
    CHECK(local.host(start + 8, 1)[0] == 0 && local.host(start + 0x20, 1)[0] == 0);
    field(0xC8, 0);
    CHECK(local.load_elf(elf).gp == 0);
}

// --- the scheduler -------------------------------------------------------------------------------------------------

std::string g_log;
std::mutex g_log_mutex;
void note(char ch) {
    const std::lock_guard lk(g_log_mutex);
    g_log.push_back(ch);
}
int32_t g_sema = 0, g_sema2 = 0;
std::atomic<int> g_irq_count{0}, g_alarm_count{0};
// kernel::at_interrupt_level() as each kind of code saw it: false once on a thread makes `bad`.
std::atomic<int> g_level_bad{0}, g_level_seen{0};
void level_is(bool want) {
    g_level_seen.fetch_add(1);
    if (kernel::at_interrupt_level() != want) g_level_bad.fetch_add(1);
}
// SetVSyncFlag's CSR copy at the blank: the GS port's read, and whether it came at the interrupt's level.
std::atomic<int> g_csr_reads_irq{0}, g_csr_reads_other{0};

constexpr uint32_t kParam = 0x00090000;  // parameter blocks
constexpr uint32_t kStacks = 0x000A0000;

int32_t create_thread(Cpu& c, uint32_t entry, int32_t prio) {
    put32(kParam + 0, 0);
    put32(kParam + 4, entry);
    static uint32_t next_stack = kStacks;
    put32(kParam + 8, next_stack);
    put32(kParam + 12, 0x4000);
    next_stack += 0x4000;
    put32(kParam + 16, 0);
    put32(kParam + 20, static_cast<uint32_t>(prio));
    put32(kParam + 24, 0);
    put32(kParam + 28, 0);
    put32(kParam + 32, 0);
    return sys(c, 0x20, kParam);
}

int32_t create_sema(Cpu& c, int32_t init, int32_t max) {
    put32(kParam + 0, 0);
    put32(kParam + 4, static_cast<uint32_t>(max));
    put32(kParam + 8, static_cast<uint32_t>(init));
    put32(kParam + 12, 0);
    put32(kParam + 16, 0);
    put32(kParam + 20, 0);
    return sys(c, 0x40, kParam);
}

void thread_b(Cpu& c) {  // priority 5
    note('B');
    sys(c, 0x44, static_cast<uint32_t>(g_sema));  // WaitSema
    note('b');
}

void thread_c(Cpu& c) {  // priority 10, same as main
    note('C');
    sys(c, 0x2B, 10);  // RotateThreadReadyQueue(10): main runs
    note('c');
}

void thread_d(Cpu& c) {  // priority 20: sleeps, is woken
    note('D');
    sys(c, 0x32);  // SleepThread
    note('d');
    sys(c, 0x23);  // ExitThread
    note('X');     // never
}

// A lifted function a handler calls (the game's own code under it): still at the interrupt's level.
void handler_callee(Cpu&) { level_is(true); }

int32_t irq_handler_signal(Cpu& c) {
    g_irq_count.fetch_add(1);
    level_is(true);
    handler_callee(c);
    sys(c, -0x43, static_cast<uint32_t>(g_sema2));  // iSignalSema
    return 0;
}
void irq_handler(Cpu& c) { c.gpr[2].d[0] = static_cast<uint64_t>(irq_handler_signal(c)); }

void alarm_handler(Cpu& c) {
    g_alarm_count.fetch_add(1);
    level_is(true);
    sys(c, -0x43, static_cast<uint32_t>(g_sema2));
    c.gpr[2].d[0] = 0;
}

// The handler a spinning loop waits for (SBUS): counts its calls (atomically: the clock thread may run it, lent, beside the loop).
std::atomic<uint32_t> g_spin_count{0};
void spin_handler(Cpu& c) {
    g_spin_count.fetch_add(1, std::memory_order_relaxed);
    c.gpr[2].d[0] = 0;
}

// The games' waits (game_waits.cpp): functions as the games', which look, and look again, until what they wait for has
// come, at the games' addresses. The natives sleep first, so that a look or two are all.
unsigned g_looks = 0;
template <uint32_t address, bool (*over)(Cpu&)>
void waiting_function(Cpu& c) {
    if (const qilin::rt::ee::GuestFn r = c.bus->redirect(address)) return r(c);
    do {
        ++g_looks;
        qilin::rt::ee::back_edge(c, address);
    } while (!over(c));
}
bool pace_over(Cpu& c) {  // (0x139174: mfpc v0, 0)
    c.bus->cop0_op(c, 0x4002C801u, 0x139174);
    return c.gpr[2].sw[0] >= 0x400000;
}
constexpr uint32_t kWaitGp = 0x00160000;
bool lines_over(Cpu&) { return timer::read(0x10000800) >= 30; }
bool never_over(Cpu&) { return false; }  // (its native is the whole function)
// sceSifCheckStatRpc: a client at kRpcClient whose packet is at kRpcPacket.
constexpr uint32_t kRpcClient = 0x00165000, kRpcPacket = 0x00165100;
void rpc_busy(Cpu& c) {
    if (const qilin::rt::ee::GuestFn r = c.bus->redirect(0x0010ae28)) return r(c);
    ++g_looks;
    c.gpr[2].d[0] = get32(kRpcPacket + 16) & 1;
}
void rpc_end_handler(Cpu& c) {
    put32(kRpcPacket + 16, 0);
    c.gpr[2].d[0] = 0;
}
void blank_start_handler(Cpu& c) {
    put32(kWaitGp - 28292, get32(kWaitGp - 28292) + 1);
    put32(kWaitGp - 28296, 1);
    c.gpr[2].d[0] = 0;
}
void blank_end_handler(Cpu& c) {
    put32(kWaitGp - 28296, 0);
    c.gpr[2].d[0] = 0;
}

// How long before its time a sleeper asks to be woken (wake_margin.hpp).
void test_wake_margin() {
    WakeMargin m;
    for (int i = 0; i < 400; ++i) m.woke(5'000);  // a computer that wakes it in time
    CHECK(m.ns() == WakeMargin::kLeast);
    m.woke(1'500'000);  // one late wake: half the way
    CHECK(m.ns() > 900'000 && m.ns() < 1'200'000);
    for (int i = 0; i < 8; ++i) m.woke(1'200'000);  // always so late: ahead of that
    CHECK(m.ns() > 1'200'000 && m.ns() < WakeMargin::kMost);
    for (int i = 0; i < 20; ++i) m.woke(12'000'000);
    CHECK(m.ns() == WakeMargin::kMost);
}

std::atomic<int64_t> g_woken_at{0};
void sleeper_thread(Cpu& c) {  // better than main: made ready by an alarm while main sleeps in one of its waits
    sys(c, 0x44, static_cast<uint32_t>(g_sema2));  // WaitSema
    g_woken_at = now_ns();
}

void test_game_waits(Cpu& c) {
    const auto call = [&](uint32_t address) {
        g_looks = 0;
        const int64_t began = now_ns();
        machine().find(address)(c);
        return now_ns() - began;
    };
    const uint64_t gp = c.gpr[28].d[0];
    c.gpr[28].d[0] = kWaitGp;
    kernel::set_interrupts_enabled(true);
    const uint64_t slept = kernel::stats().idle_waits;

    // tbg1's pace in its menus: 14.2 ms on the cycle counter from 0.
    c.gpr[4].d[0] = 0x8000003Eu;
    c.gpr[5].d[0] = 0;
    c.bus->cop0_op(c, 0x4084C800u, 0x1420dc);  // mtps a0
    c.bus->cop0_op(c, 0x4085C801u, 0x1420e0);  // mtpc a1, 0
    int64_t took = call(0x00139180);
    CHECK(took >= 14'000'000 && g_looks <= 3);
    // Again, an alarm a millisecond on making a better thread ready: it runs then, not when the wait is over.
    while (sys(c, 0x45, static_cast<uint32_t>(g_sema2)) >= 0) {  // PollSema: none left over
    }
    sys(c, 0x22, static_cast<uint32_t>(create_thread(c, 0x00300900, 5)), 0);
    c.gpr[5].d[0] = 0;
    const int64_t set = now_ns();
    c.bus->cop0_op(c, 0x4085C801u, 0x1420e0);
    g_woken_at = 0;
    CHECK(sys(c, 0x18, 16, 0x00300400, 0) > 0);  // SetAlarm
    (void)call(0x00139180);
    CHECK(now_ns() - set >= 14'000'000 && g_woken_at.load() != 0);
    const uint64_t paces = kernel::stats().idle_waits;
    CHECK(paces > slept);
    (void)call(0x00139180);  // over already: no sleep
    CHECK(g_looks == 1 && kernel::stats().idle_waits == paces);
    c.bus->cop0_op(c, 0x4084C800u, 0x1420dc);
    CHECK(perf_reaches_ns(0, 0x400000) <= now_ns());
    c.gpr[4].d[0] = 0;
    c.bus->cop0_op(c, 0x4084C800u, 0x1420dc);  // off
    CHECK(perf_reaches_ns(0, 0x7FFFFFFF) <= now_ns());  // a counter that stands still is nothing to sleep for

    // tbg1's vertical blank: the handlers' count and flag. The native notes the count, as the game's own does.
    const int32_t hs = sys(c, 0x10, intc::kVblankStart, 0x00300700, 0, 0), he = sys(c, 0x10, intc::kVblankEnd, 0x00300800, 0, 0);
    sys(c, 0x14, intc::kVblankStart);
    sys(c, 0x14, intc::kVblankEnd);
    const uint64_t first = kernel::stats().vblanks;
    for (int i = 0; i < 3; ++i) {
        const uint32_t before = get32(kWaitGp - 30176);
        (void)call(0x0016a760);
        CHECK(g_looks == 0 && get32(kWaitGp - 30176) != before);
    }
    CHECK(kernel::stats().vblanks >= first + 2);
    sys(c, 0x15, intc::kVblankStart);
    sys(c, 0x15, intc::kVblankEnd);
    sys(c, 0x11, intc::kVblankStart, static_cast<uint32_t>(hs));
    sys(c, 0x11, intc::kVblankEnd, static_cast<uint32_t>(he));

    // A wait that was over when the clock thread looked and no longer is when the sleeper wakes (a computer that wakes it
    // late, tbg1's flag down again) has been met all the same.
    {
        static const std::thread::id sleeper = std::this_thread::get_id();
        static std::atomic<bool> over{false};
        const int32_t h = sys(c, 0x10, intc::kSbus, 0x00300500, 0, 0);
        sys(c, 0x14, intc::kSbus);
        std::thread other([&] {
            while (!over) {
                intc::raise(intc::kSbus);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        const int64_t until_ten = now_ns() + 10'000'000'000;
        kernel::idle_wait(c, 0x00300604, until_ten, [](const Cpu&) { return std::this_thread::get_id() != sleeper; });
        over = true;
        other.join();
        CHECK(now_ns() < until_ten);
        sys(c, 0x15, intc::kSbus);
        sys(c, 0x11, intc::kSbus, static_cast<uint32_t>(h));
    }

    // tbg2's vertical blank: INTC_STAT's bit with the interrupt off, a new one each time.
    const uint64_t blanks = kernel::stats().vblanks;
    for (int i = 0; i < 3; ++i) (void)call(0x00107170);
    CHECK(g_looks == 0 && kernel::stats().vblanks >= blanks + 3);

    // tbg2's loading: the IOP's answer to a call, brought by an interrupt 5 ms on. Asked once from one of its loops, it
    // is over; asked from anywhere else, the answer is the state now.
    {
        const int32_t h = sys(c, 0x10, intc::kSbus, 0x00300a00, 0, 0);
        put32(kRpcClient, kRpcPacket), put32(kRpcClient + 4, 7), put32(kRpcPacket + 24, 7), put32(kRpcPacket + 16, 1);
        const uint64_t a0 = c.gpr[4].d[0], ra = c.gpr[31].d[0];
        c.gpr[4].d[0] = kRpcClient;
        c.gpr[31].d[0] = 0x001bb000;
        (void)call(0x0010ae28);
        CHECK(g_looks == 1 && c.gpr[2].d[0] == 1);
        sys(c, 0x14, intc::kSbus);
        std::thread iop([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            intc::raise(intc::kSbus);
        });
        c.gpr[4].d[0] = kRpcClient;  // (sys used it)
        c.gpr[31].d[0] = 0x001bb908;
        took = call(0x0010ae28);
        iop.join();
        CHECK(g_looks == 1 && c.gpr[2].d[0] == 0 && took >= 1'000'000 && took < 5'000'000'000);
        c.gpr[4].d[0] = a0, c.gpr[31].d[0] = ra;
        sys(c, 0x15, intc::kSbus);
        sys(c, 0x11, intc::kSbus, static_cast<uint32_t>(h));
    }

    // tbg2's lines: timer 1 counting them, until `table[1] - 30`.
    put32(0x001f16b0 + 4, 60);
    const auto write = [&](uint32_t a, uint32_t v) { c.bus->write(c, a, &v, 4); };
    write(0x10000800, 0);
    CHECK(timer::reaches_ns(1, 30) == INT64_MAX);  // stopped
    write(0x10000810, 0x83);  // CUE, HBLANK
    write(0x10000800, 0);
    CHECK(timer::reaches_ns(1, 0) <= now_ns() && timer::reaches_ns(1, 0x10000) == INT64_MAX);
    c.gpr[4].d[0] = 1;
    took = call(0x0012faf0);
    CHECK(took >= 1'500'000 && g_looks <= 3 && timer::read(0x10000800) >= 30);
    write(0x10000810, 0);
    CHECK(kernel::stats().idle_waits > slept + 3 && kernel::stats().idle_ns > 30'000'000);

    kernel::set_interrupts_enabled(false);  // (as the rest expects)
    c.gpr[28].d[0] = gp;
}

std::atomic<bool> g_done{false};

void main_thread(Cpu& c) {

    // SetupThread / SetupHeap as crt0 calls them.
    c.gpr[8].d[0] = 0;
    const uint32_t sp = static_cast<uint32_t>(sys(c, 0x3C, 0x00123450, 0xFFFFFFFF, 0x10000, kParam + 0x100));
    CHECK(sp == qilin::rt::ee::kRamSize - 0x10000 + 0x10000 - kernel::kThreadContextBytes);
    CHECK(get32(kParam + 0x100) == 1);  // argc
    CHECK(std::strcmp(machine().guest_string(get32(kParam + 0x104)), "cdrom0:\\TEST.ELF;1") == 0);
    CHECK(static_cast<uint32_t>(sys(c, 0x3D, 0x00200000, 0xFFFFFFFF)) == qilin::rt::ee::kRamSize - 0x10000);
    CHECK(sys(c, 0x2F) == 1);  // GetThreadId

    CHECK(sys(c, 0x29, 0, 10) == 0);  // ChangeThreadPriority(self, 10): was 0
    g_sema = create_sema(c, 0, 1);
    g_sema2 = create_sema(c, 0, 100);
    CHECK(g_sema > 0 && g_sema2 > 0 && g_sema != g_sema2);
    // ReferSemaStatus with no block: the status alone (it was written at address 0, over the kernel's memory).
    put32(0, 0x5A5A5A5Au);
    CHECK(sys(c, 0x47, static_cast<uint32_t>(g_sema2), 0) == g_sema2);
    CHECK(get32(0) == 0x5A5A5A5Au);
    put32(kParam + 0x300, 0xFFFFFFFFu);
    CHECK(sys(c, 0x47, static_cast<uint32_t>(g_sema), kParam + 0x300) == g_sema);
    CHECK(get32(kParam + 0x300) == 0 && get32(kParam + 0x304) == 1);  // count 0, max 1

    // A better thread started runs at once; it waits; signalling it runs it at once again.
    const int32_t b = create_thread(c, 0x00300000, 5);
    CHECK(b > 1);
    sys(c, 0x22, static_cast<uint32_t>(b), 0);  // StartThread
    note('M');
    sys(c, 0x42, static_cast<uint32_t>(g_sema));  // SignalSema
    note('m');
    CHECK(g_log == "BMbm");

    // A thread of the same priority runs only when main gives way; RotateThreadReadyQueue gives way.
    g_log.clear();
    const int32_t cth = create_thread(c, 0x00300100, 10);
    sys(c, 0x22, static_cast<uint32_t>(cth), 0);
    note('1');
    sys(c, 0x2B, 10);  // main to the back: C runs, rotates back to main
    note('2');
    sys(c, 0x2B, 10);  // C runs to its end
    note('3');
    CHECK(g_log == "1C2c3");

    // Sleep / wakeup, and a wakeup counted before the sleep.
    g_log.clear();
    const int32_t d = create_thread(c, 0x00300200, 20);
    sys(c, 0x22, static_cast<uint32_t>(d), 0);
    note('1');
    put32(kParam + 0x200, 0);
    CHECK(sys(c, 0x30, static_cast<uint32_t>(d), kParam + 0x200) == kThsReady);  // ReferThreadStatus
    // D runs only when main waits or gives way: PollSema doesn't wait; going below D's priority gives way.
    CHECK(sys(c, 0x45, static_cast<uint32_t>(g_sema)) == -1);
    CHECK(g_log == "1");
    sys(c, 0x29, 0, 30);  // D runs at once and sleeps
    sys(c, 0x29, 0, 10);
    CHECK(g_log == "1D");
    // An alarm signals a semaphore main waits on.
    const int32_t alarm = sys(c, 0x18, 160, 0x00300400, 0);  // SetAlarm(160 lines, ~10 ms)
    CHECK(alarm > 0);
    sys(c, 0x44, static_cast<uint32_t>(g_sema2));
    CHECK(g_alarm_count.load() == 1);
    const int32_t dstat = sys(c, 0x30, static_cast<uint32_t>(d), kParam + 0x200);
    CHECK(dstat == kThsWait);
    CHECK(get32(kParam + 0x200 + 36) == 1);  // waiting to be woken
    sys(c, 0x29, 0, 30);  // main below D: waking D runs it at once
    sys(c, 0x33, static_cast<uint32_t>(d));  // WakeupThread
    note('2');
    CHECK(g_log == "1Dd2");
    CHECK(sys(c, 0x30, static_cast<uint32_t>(d), 0) == kThsDormant);
    sys(c, 0x29, 0, 10);

    // An interrupt handler (VBLANK start) signals a semaphore main waits on. SetVSyncFlag's flag and CSR are written
    // at the blank, the CSR read at the interrupt's level (main.cpp's port then doesn't wait for the GS's queue).
    level_is(false);
    put32(kParam + 0x400, 0);
    put32(kParam + 0x408, 0);
    sys(c, 0x73, kParam + 0x400, kParam + 0x408);  // SetVSyncFlag
    const int32_t h = sys(c, 0x10, intc::kVblankStart, 0x00300300, 0, 0);  // AddIntcHandler
    CHECK(h > 0);
    sys(c, 0x14, intc::kVblankStart);  // EnableIntc
    for (int i = 0; i < 3; ++i) sys(c, 0x44, static_cast<uint32_t>(g_sema2));
    level_is(false);
    CHECK(g_irq_count.load() >= 3);
    CHECK(get32(kParam + 0x400) == 1 && get32(kParam + 0x408) == 0x551B4008u);
    CHECK(g_csr_reads_irq.load() >= 1 && g_csr_reads_other.load() == 0);
    sys(c, 0x73, 0, 0);  // SetVSyncFlag off
    CHECK(g_level_bad.load() == 0 && g_level_seen.load() >= 2 + 3 * 2 + 1);
    sys(c, 0x15, intc::kVblankStart);  // DisableIntc
    sys(c, 0x11, intc::kVblankStart, static_cast<uint32_t>(h));

    // A loop with no kernel call or hardware access (a lifted loop's back-edge check alone) spinning on a count a
    // handler keeps: the handler runs at the loop's back-edge, counted by its address, and not lent by the clock
    // thread 0.3 ms on. With the guest's interrupts off it waits (the back-edges unchecked) until EI.
    {
        namespace ee = qilin::rt::ee;
        kernel::set_interrupts_enabled(true);  // (ei: test_eret leaves them off for the rest)
        g_spin_count.store(0, std::memory_order_relaxed);
        const int32_t sh = sys(c, 0x10, intc::kSbus, 0x00300500, 0, 0);  // AddIntcHandler
        CHECK(sh > 0);
        sys(c, 0x14, intc::kSbus);  // EnableIntc
        const auto spin = [&](int64_t ns) {
            const int64_t until = now_ns() + ns;
            while (g_spin_count.load(std::memory_order_relaxed) == 0 && now_ns() < until) ee::back_edge(c, 0x00300604);
        };
        const kernel::Stats before = kernel::stats();
        intc::raise(intc::kSbus);
        CHECK(ee::g_attention.load() != 0);
        spin(2'000'000'000);
        const kernel::Stats after = kernel::stats();
        CHECK(g_spin_count.load(std::memory_order_relaxed) == 1);
        CHECK(after.loop_delivered == before.loop_delivered + 1);
        CHECK(after.loops[0].pc == 0x00300604 && after.loops[0].n == after.loop_delivered);
        CHECK(ee::g_attention.load() == 0);  // nothing left: the loop runs on unchecked
        kernel::set_interrupts_enabled(false);
        g_spin_count.store(0, std::memory_order_relaxed);
        intc::raise(intc::kSbus);
        CHECK(ee::g_attention.load() == 0);
        spin(1'000'000);  // a millisecond: nothing taken (nor lent: the guest's interrupts are off)
        CHECK(g_spin_count.load(std::memory_order_relaxed) == 0);
        kernel::set_interrupts_enabled(true);
        CHECK(ee::g_attention.load() != 0);
        spin(2'000'000'000);
        CHECK(g_spin_count.load(std::memory_order_relaxed) == 1);
        // Switched off (TOKYOBUS_LOOP_CHECKS=0): a raise leaves the word clear, and the clock thread lends it.
        kernel::set_loop_checks(false);
        g_spin_count.store(0, std::memory_order_relaxed);
        const uint64_t lent = kernel::stats().lent;
        intc::raise(intc::kSbus);
        CHECK(ee::g_attention.load() == 0);
        spin(2'000'000'000);
        CHECK(g_spin_count.load(std::memory_order_relaxed) == 1 && kernel::stats().lent > lent);
        kernel::set_loop_checks(true);
        sys(c, 0x15, intc::kSbus);  // DisableIntc
        sys(c, 0x11, intc::kSbus, static_cast<uint32_t>(sh));  // RemoveIntcHandler
        kernel::set_interrupts_enabled(false);  // (as the rest expects)
    }

    test_game_waits(c);

    // Terminate a waiting thread; delete it.
    const int32_t e = create_thread(c, 0x00300000, 50);
    sys(c, 0x22, static_cast<uint32_t>(e), 0);
    sys(c, 0x29, 0, 60);  // e runs (prints B) and waits on g_sema
    sys(c, 0x29, 0, 10);
    CHECK(sys(c, 0x30, static_cast<uint32_t>(e), 0) == kThsWait);
    CHECK(sys(c, 0x25, static_cast<uint32_t>(e)) == e);  // TerminateThread
    CHECK(sys(c, 0x30, static_cast<uint32_t>(e), 0) == kThsDormant);
    CHECK(sys(c, 0x21, static_cast<uint32_t>(e)) == e);  // DeleteThread
    CHECK(sys(c, 0x30, static_cast<uint32_t>(e), 0) == -1);
    CHECK(sys(c, 0x35, static_cast<uint32_t>(e)) == -1);  // CancelWakeupThread of a deleted thread: not a thread
    CHECK(sys(c, 0x37, static_cast<uint32_t>(e)) == -1 && sys(c, 0x39, static_cast<uint32_t>(e)) == -1);  // Suspend/Resume

    g_done = true;
    sys(c, 0x04, 0);  // Exit(0)
}

const FunctionEntry kFunctions[] = {
    {0x00100000, main_thread},
    {0x00107170, waiting_function<0x00107170, never_over>},
    {0x0010ae28, rpc_busy},
    {0x0012faf0, waiting_function<0x0012faf0, lines_over>},
    {0x00139180, waiting_function<0x00139180, pace_over>},
    {0x0016a760, waiting_function<0x0016a760, never_over>},
    {0x00300000, thread_b},     {0x00300100, thread_c},
    {0x00300200, thread_d},     {0x00300300, irq_handler},
    {0x00300400, alarm_handler}, {0x00300500, spin_handler},
    {0x00300700, blank_start_handler}, {0x00300800, blank_end_handler},
    {0x00300900, sleeper_thread},
    {0x00300a00, rpc_end_handler},
};

void test_scheduler() {
    Machine& m = machine();
    m.set_functions(kFunctions, std::size(kFunctions));
    constexpr uint32_t waits[] = {0x00139180, 0x0016a760, 0x00107170, 0x0010ae28, 0x0012faf0};
    m.set_port_entries(waits);
    CHECK(m.has_port_entry(0x0012faf0) && !m.has_port_entry(0x0012faf4));
    install_game_waits("tbg1");
    install_game_waits("tbg2");
    m.ports().gs_read = [](uint32_t a) -> uint64_t {
        if ((a & 0x1FF0) == 0x1000) (kernel::at_interrupt_level() ? g_csr_reads_irq : g_csr_reads_other).fetch_add(1);
        return 0x551B4008u;  // (CSR: VSINT, the FIFO empty, the GS's id)
    };
    BootImage img;
    img.entry = 0x00100000;
    img.gp = 0x00123450;
    kernel::boot(img, {"cdrom0:\\TEST.ELF;1"});
    const int code = kernel::wait_exit();
    CHECK(code == 0);
    CHECK(g_done.load());
    std::printf("scheduler: %s, %llu vblanks, %llu interrupts\n", g_failures ? "FAILED" : "ok",
                static_cast<unsigned long long>(kernel::stats().vblanks), static_cast<unsigned long long>(kernel::stats().interrupts));
}

// --- the timers ------------------------------------------------------------------------------------------------------

// A compare flag polled with the timer's interrupt off (and no clock thread to look): set when MODE is read.
void test_timer_flags() {
    timer::reset();
    Cpu c{};
    machine().init_cpu(c, nullptr);
    const auto write = [&](uint32_t a, uint32_t v) { c.bus->write(c, a, &v, 4); };
    const auto read = [&](uint32_t a) {
        uint32_t v = 0;
        c.bus->read(c, a, &v, 4);
        return v;
    };
    write(0x10000020, 15);           // T0_COMP: 16 bus cycles a period with ZRET
    write(0x10000010, 0x80u | 0x40u);  // T0_MODE: CUE, ZRET, the bus clock, no interrupt
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK((read(0x10000010) & (1u << 10)) != 0);  // EQUF
    write(0x10000010, 0x80u | 0x40u | (1u << 10));  // written 1: cleared
    CHECK((read(0x10000000) & 0xFFFFu) <= 15u);
    timer::reset();
}

// A byte or halfword store to a register whose 1s clear or toggle: the bytes it didn't reach are not written back as
// they read (a byte store to I_MASK toggled every other cause off; one to T0_MODE cleared its EQUF).
void test_narrow_register_writes() {
    intc::reset();
    timer::reset();
    Cpu c{};
    machine().init_cpu(c, nullptr);
    const auto write = [&](uint32_t a, uint32_t v, unsigned size) { c.bus->write(c, a, &v, size); };
    const auto read = [&](uint32_t a) {
        uint32_t v = 0;
        c.bus->read(c, a, &v, 4);
        return v;
    };
    write(0x1000F010, (1u << intc::kVblankStart) | (1u << intc::kTimer0), 4);  // I_MASK: two causes on
    write(0x1000F011, 1u << (intc::kTimer2 - 8), 1);                           // a byte store: timer 2 toggled on
    CHECK(intc::i_mask() == ((1u << intc::kVblankStart) | (1u << intc::kTimer0) | (1u << intc::kTimer2)));
    intc::raise(intc::kGs);
    intc::raise(intc::kVif1);
    write(0x1000F000, 1u << intc::kGs, 2);  // I_STAT: a halfword clearing GS alone
    CHECK(intc::i_stat() == (1u << intc::kVif1));
    intc::dma_done(dmac::kGif);
    write(0x1000E012, 1u << (dmac::kVif1), 2);  // D_STAT's upper half: VIF1's mask toggled on, GIF's CIS kept
    CHECK((intc::d_stat() & 0xFFFFu) == (1u << dmac::kGif) && (intc::d_stat() >> 16) == (1u << dmac::kVif1));
    write(0x10000020, 15, 4);
    write(0x10000010, 0x80u | 0x40u, 4);  // T0_MODE: CUE, ZRET
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK((read(0x10000010) & (1u << 10)) != 0);  // EQUF
    // A byte store to CLKS (now HBLANK: the next compare a millisecond away): EQUF, in the next byte, kept.
    write(0x10000010, 0x80u | 0x40u | 3u, 1);
    CHECK((read(0x10000010) & ((1u << 10) | 3u)) == ((1u << 10) | 3u));
    timer::reset();
    intc::reset();
}

// A timer's passes merging into one still pending: owed while the cause is unmasked and the guest takes interrupts,
// each take latching the next; merged as the console's latch does with the cause masked or interrupts off.
bool g_test_accepting = true;
void test_timer_owed() {
    constexpr uint32_t t0 = 1u << intc::kTimer0;
    intc::reset();
    intc::set_accepting([] { return g_test_accepting; });
    intc::write_i_mask(t0);
    intc::raise_events(intc::kTimer0, 3, now_ns());  // a look three periods late
    CHECK(intc::i_stat() == t0 && intc::owed(intc::kTimer0) == 2);
    intc::raise_events(intc::kTimer0, 1, now_ns());  // one more while the first is pending
    CHECK(intc::owed(intc::kTimer0) == 3);
    unsigned takes = 0;
    while (intc::take_intc() == t0 && takes < 10) ++takes;
    CHECK(takes == 4 && intc::i_stat() == 0 && !intc::pending());
    intc::Counts c = intc::counts();
    CHECK(c.raised[intc::kTimer0] == 4 && c.latched[intc::kTimer0] == 1 && c.taken[intc::kTimer0] == 4 && c.owed[intc::kTimer0] == 3);
    CHECK(c.late_n[intc::kTimer0] == 1);  // the latched pass's lateness, not the owed ones'
    // Masked, or the guest's interrupts off: merged.
    intc::write_i_mask(t0);
    intc::raise_events(intc::kTimer0, 5, now_ns());
    CHECK(intc::owed(intc::kTimer0) == 0);
    intc::write_i_stat(t0);
    intc::write_i_mask(t0);
    g_test_accepting = false;
    intc::raise_events(intc::kTimer0, 5, now_ns());
    CHECK(intc::owed(intc::kTimer0) == 0 && intc::take_intc() == t0 && intc::take_intc() == 0);
    g_test_accepting = true;
    // A long stall owes at most kMaxOwed; switched off, none.
    intc::raise_events(intc::kTimer0, 1000, now_ns());
    CHECK(intc::owed(intc::kTimer0) == intc::kMaxOwed);
    intc::reset();
    intc::write_i_mask(t0);
    intc::set_owing(false);
    intc::raise_events(intc::kTimer0, 3, now_ns());
    CHECK(intc::owed(intc::kTimer0) == 0 && intc::take_intc() == t0 && intc::take_intc() == 0);
    // The timer counts every pass a late look sees (a 16-cycle period, 2 ms late) and gives the first one's time.
    intc::reset();
    timer::reset();
    intc::write_i_mask(t0);
    Cpu cpu{};
    machine().init_cpu(cpu, nullptr);
    const auto write = [&](uint32_t a, uint32_t v) { cpu.bus->write(cpu, a, &v, 4); };
    write(0x10000020, 15);                                 // T0_COMP
    write(0x10000010, 0x80u | 0x40u | (1u << 8));          // CUE, ZRET, CMPE, the bus clock
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    timer::poll(now_ns());
    c = intc::counts();
    CHECK(c.raised[intc::kTimer0] > 1000 && c.latched[intc::kTimer0] == 1 && intc::owed(intc::kTimer0) == intc::kMaxOwed);
    CHECK(intc::take_intc() == t0);
    c = intc::counts();
    CHECK(c.late_n[intc::kTimer0] == 1 && c.late_max_ns[intc::kTimer0] >= 1'000'000);  // the first pass, ~2 ms before
    // ... all of it the look's (raised by the late poll, taken at once), the two parts adding up to it.
    CHECK(c.look_max_ns[intc::kTimer0] >= 1'000'000 && c.look_ms[intc::kTimer0] == 1 && c.wait_ms[intc::kTimer0] == 0);
    CHECK(c.look_sum_ns[intc::kTimer0] + c.wait_sum_ns[intc::kTimer0] == c.late_sum_ns[intc::kTimer0]);
    const timer::State ts = timer::state(0);
    CHECK(ts.comp == 15 && (ts.mode & 0x1C0u) == 0x1C0u && ts.rate == kBusClock);
    write(0x10000010, 0);
    timer::reset();
    {
        // Overflow and compare at 0 (tbg2's timer 2, MODE 0x382): the same tick, one pass a wrap (two before).
        intc::reset();
        intc::write_i_mask(t0);
        write(0x10000020, 0);
        const int64_t before = now_ns();
        write(0x10000010, 0x80u | (1u << 8) | (1u << 9));  // CUE, CMPE, OVFE, the bus clock; no zero return
        const int64_t after = now_ns();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        const int64_t at = now_ns();
        timer::poll(at);
        const intc::Counts w = intc::counts();
        const auto wraps = [](int64_t ns) { return static_cast<uint64_t>(static_cast<double>(ns) * 1e-9 * kBusClock / 65536.0); };
        CHECK(w.raised[intc::kTimer0] >= wraps(at - after) && w.raised[intc::kTimer0] <= wraps(at - before) + 1);
        CHECK(w.raised[intc::kTimer0] >= 3 && w.latched[intc::kTimer0] == 1);
        write(0x10000010, 0);
        timer::reset();
        intc::reset();
        intc::write_i_mask(t0);
    }
    intc::set_accepting(nullptr);
    // The kernel's lending is timed from the oldest pass pending and unmasked (its due time), none once taken.
    intc::reset();
    CHECK(intc::oldest_due() == -1);
    intc::raise_events(intc::kTimer1, 1, 5000);
    CHECK(intc::oldest_due() == -1);  // masked
    intc::write_i_mask(1u << intc::kTimer1);
    CHECK(intc::oldest_due() == 5000);
    intc::write_i_mask(t0);
    intc::raise_events(intc::kTimer0, 1, 4000);
    CHECK(intc::oldest_due() == 4000);
    CHECK(intc::take_intc() == (t0 | (1u << intc::kTimer1)) && intc::oldest_due() == -1);
    intc::reset();
    intc::write_i_mask(t0);
    {
        // A pass raised 0.5 ms after it fell due and taken 1.5 ms after that: the wait's part.
        const intc::Counts b = intc::counts();
        intc::raise_events(intc::kTimer0, 1, now_ns() - 500'000);
        std::this_thread::sleep_for(std::chrono::microseconds(1500));
        CHECK(intc::take_intc() == t0);
        const intc::Counts e = intc::counts();
        const uint64_t look = e.look_sum_ns[intc::kTimer0] - b.look_sum_ns[intc::kTimer0];
        const uint64_t waited = e.wait_sum_ns[intc::kTimer0] - b.wait_sum_ns[intc::kTimer0];
        CHECK(look >= 500'000 && look < 1'000'000 && waited >= 1'400'000 && e.wait_ms[intc::kTimer0] == b.wait_ms[intc::kTimer0] + 1);
    }
    intc::reset();
}

// --- the vertical blank's rate ([performance] frame_rate) ---------------------------------------------------------------

void test_vblank_rate() {
    CHECK(kernel::set_vblank_hz(60.0) == 60.0 && std::abs(kernel::vblank_hz() - 60.0) < 1e-3);
    CHECK(kernel::set_vblank_hz(59.94) == 59.94);
    // Not a pace near the console's (a 144 Hz display, nothing known): the console's 59.94 Hz.
    CHECK(kernel::set_vblank_hz(144.0) == kVblankHz && std::abs(kernel::vblank_hz() - kVblankHz) < 1e-3);
    CHECK(kernel::set_vblank_hz(0.0) == kVblankHz);
    CHECK(kernel::set_vblank_hz(std::numeric_limits<double>::quiet_NaN()) == kVblankHz);
    kernel::set_vblank_hz(kVblankHz);
}

// --- the port's natives (Machine::replace, call_game) ---------------------------------------------------------------

int g_game_calls = 0, g_native_calls = 0;
// A function as the lifter makes a port entry: the redirect check first.
void port_game(Cpu& c) {
    if (const qilin::rt::ee::GuestFn r = c.bus->redirect(0x00200000)) {
        r(c);
        return;
    }
    ++g_game_calls;
    c.gpr[2].d[0] = 1;
}
void port_native(Cpu& c) {
    ++g_native_calls;
    machine().call_game(0x00200000, c);  // the game's own, once
    c.gpr[2].d[0] += 10;
}
const FunctionEntry kPortFunctions[] = {{0x00200000, port_game}};

void test_port_entries() {
    Machine& m = machine();
    m.set_functions(kPortFunctions, std::size(kPortFunctions));
    const uint32_t entries[] = {0x00200000};
    m.set_port_entries(entries);
    Cpu c{};
    m.init_cpu(c, nullptr);
    port_game(c);
    CHECK(g_game_calls == 1 && g_native_calls == 0 && c.gpr[2].d[0] == 1);
    m.replace(0x00200000, port_native);
    port_game(c);
    CHECK(g_game_calls == 2 && g_native_calls == 1 && c.gpr[2].d[0] == 11);
    port_game(c);  // the native again: call_game's way round was for one call only
    CHECK(g_game_calls == 3 && g_native_calls == 2 && c.gpr[2].d[0] == 11);
    m.replace(0x00200000, nullptr);
    port_game(c);
    CHECK(g_game_calls == 4 && g_native_calls == 2 && c.gpr[2].d[0] == 1);
    m.set_port_entries({});
}

// --- DMA chains ------------------------------------------------------------------------------------------------------

std::vector<U128> g_gif_out;
std::vector<int> g_gif_paths;

void tag(uint32_t at, uint32_t qwc, uint32_t id, uint32_t addr, bool irq = false, uint32_t w2 = 0, uint32_t w3 = 0) {
    put32(at, qwc | (id << 28) | (irq ? 1u << 31 : 0u));
    put32(at + 4, addr);
    put32(at + 8, w2);
    put32(at + 12, w3);
}
void data(uint32_t at, uint32_t qwc, uint32_t first) {
    for (uint32_t i = 0; i < qwc * 4; ++i) put32(at + i * 4, first + i);
}

void dma_write(uint32_t a, uint32_t v) {
    Cpu c{};
    machine().init_cpu(c, nullptr);
    c.bus->write(c, a, &v, 4);
    dmac::sync();  // a VIF1 chain runs on its own thread: done before the checks look at the VIF and VU directly
}

// The SDK's kernel-mode stub (tbg2 0x111610): Status.ERL raised, a store, `mtc0 ra, $30; eret` back to its caller.
void test_eret() {
    Machine& m = machine();
    Cpu c{};
    m.init_cpu(c, nullptr);
    c.gpr[31].d[0] = 0x123450;
    c.bus->mtc0(c, 12, 0x70030C15u);  // EIE, IE and ERL
    c.bus->mtc0(c, 30, 0x123450);
    c.bus->cop0_op(c, 0x42000018u, 0x111674);
    CHECK((c.cop0[12] & 4u) == 0 && (c.cop0[12] & 0x10001u) == 0x10001u);
    c.bus->mtc0(c, 12, c.cop0[12] & ~0x10001u);  // interrupts off again, as the other tests expect
}

// The performance counters: PCR0 counting processor cycles goes up; PCR1, not counting, keeps what was written.
void test_perf_counters() {
    Machine& m = machine();
    Cpu c{};
    m.init_cpu(c, nullptr);
    c.gpr[4].d[0] = 0x8000003Eu;               // CTE; counter 0: event 1 (cycles) in all modes; counter 1 off
    c.gpr[5].d[0] = 0;
    c.gpr[6].d[0] = 77;
    c.bus->cop0_op(c, 0x4084C800u, 0x1420dc);  // mtps a0
    c.bus->cop0_op(c, 0x4085C801u, 0x1420e0);  // mtpc a1, 0
    c.bus->cop0_op(c, 0x4086C803u, 0x1420e4);  // mtpc a2, 1
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    c.bus->cop0_op(c, 0x4002C801u, 0x139174);  // mfpc v0, 0
    c.bus->cop0_op(c, 0x4003C803u, 0x139174);  // mfpc v1, 1
    CHECK(c.gpr[2].w[0] > 100000u && c.gpr[3].w[0] == 77u);
    c.bus->cop0_op(c, 0x4003C800u, 0x142100);  // mfps v1
    CHECK(c.gpr[3].w[0] == 0x8000003Eu);
    c.gpr[3].d[0] = 0;
    c.bus->cop0_op(c, 0x4083C800u, 0x142110);  // mtps v1: everything off
}

void test_dma() {
    Machine& m = machine();
    dmac::reset();
    g_gif_out.clear();
    g_gif_paths.clear();
    m.ports().gif = [](int path, std::span<const U128> q) {
        g_gif_paths.push_back(path);
        g_gif_out.insert(g_gif_out.end(), q.begin(), q.end());
    };
    dma_write(0x1000E000, 1);  // D_CTRL.DMAE
    // A chain: cnt(2) -> next -> ref(1) -> call(1) -> [cnt(1), ret(0)] -> end(1).
    data(0x200010, 2, 0x100);
    tag(0x200000, 2, 1, 0);                 // cnt: 2 qwords after it, next tag after them
    tag(0x200030, 0, 2, 0x210000);          // next -> 0x210000
    tag(0x210000, 1, 3, 0x220000);          // ref: 1 qword at 0x220000
    data(0x220000, 1, 0x200);
    tag(0x210010, 1, 5, 0x230000);          // call: 1 qword after it, then 0x230000; return to after the qword
    data(0x210020, 1, 0x300);
    tag(0x230000, 1, 1, 0);                 // cnt: 1
    data(0x230010, 1, 0x400);
    tag(0x230020, 0, 6, 0);                 // ret -> 0x210030
    tag(0x210030, 1, 7, 0);                 // end: 1 qword after it
    data(0x210040, 1, 0x500);
    dma_write(0x1000A030, 0x200000);        // TADR
    dma_write(0x1000A020, 0);               // QWC
    const uint32_t d0 = intc::d_stat();
    dma_write(0x1000A000, 0x100 | (1u << 2));  // CHCR: STR, chain
    CHECK(g_gif_paths.size() == 1 && g_gif_paths[0] == 3);
    const uint32_t want[] = {0x100, 0x104, 0x200, 0x300, 0x400, 0x500};
    CHECK(g_gif_out.size() == std::size(want));
    for (size_t i = 0; i < g_gif_out.size() && i < std::size(want); ++i) CHECK(g_gif_out[i].w[0] == want[i]);
    CHECK((dmac::regs(dmac::kGif).chcr & 0x100) == 0);
    CHECK((intc::d_stat() & (1u << 2)) && !(d0 & (1u << 2)));
    intc::write_d_stat(1u << 2);

    // IRQ with TIE stops after the tag's data.
    g_gif_out.clear();
    g_gif_paths.clear();
    tag(0x240000, 1, 1, 0, true);
    data(0x240010, 1, 0x600);
    tag(0x240020, 1, 7, 0);
    dma_write(0x1000A030, 0x240000);
    dma_write(0x1000A000, 0x100 | (1u << 2) | (1u << 7));
    CHECK(g_gif_out.size() == 1 && g_gif_out[0].w[0] == 0x600);
    CHECK(dmac::regs(dmac::kGif).tadr == 0x240020);

    // Normal mode, and SPR interleave.
    g_gif_out.clear();
    data(0x250000, 3, 0x700);
    dma_write(0x1000A010, 0x250000);
    dma_write(0x1000A020, 3);
    dma_write(0x1000A000, 0x100);
    CHECK(g_gif_out.size() == 3 && g_gif_out[2].w[3] == 0x70B);
    data(0x260000, 8, 0x800);
    dma_write(0x1000E030, (2u << 16) | 1u);  // TQWC 2, SQWC 1
    dma_write(0x1000D410, 0x260000);
    dma_write(0x1000D420, 4);
    dma_write(0x1000D480, 0);
    dma_write(0x1000D400, 0x100 | (2u << 2));  // toSPR interleave
    uint32_t s0, s2;
    std::memcpy(&s0, m.scratch() + 0, 4);
    std::memcpy(&s2, m.scratch() + 32, 4);
    CHECK(s0 == 0x800 && s2 == 0x80C);  // qwords 0,1 then (skip 2) 3,4
    m.ports().gif = nullptr;
    std::printf("dma: %s\n", g_failures ? "FAILED" : "ok");
}

void test_dma_edges() {
    Machine& m = machine();
    dmac::reset();
    // (A normal or interleave start with QWC 0, and interleave with TQWC 0, stop the game: not documented.)

    data(0x320000, 2, 0xB00);
    dma_write(0x1000E030, (2u << 16) | 2u);  // TQWC 2, SQWC 2: the whole transfer in one block
    dma_write(0x1000D410, 0x320000);
    dma_write(0x1000D420, 2);
    dma_write(0x1000D480, 0xFFFF3F01u);
    CHECK(dmac::read(0x1000D480) == 0x3F00);
    dma_write(0x1000D400, 0x100 | (2u << 2));
    uint32_t first = 0, second = 0;
    std::memcpy(&first, m.scratch() + 0x3F00, 4);
    std::memcpy(&second, m.scratch() + 0x3F10, 4);
    CHECK(first == 0xB00 && second == 0xB04 && dmac::read(0x1000D410) == 0x320040);

    // Destination-chain tags and payload are in scratchpad, with SADR wrapping at 16 KiB.
    const auto spr_word = [&](unsigned at, uint32_t value) { std::memcpy(m.scratch() + at, &value, 4); };
    spr_word(0x3FE0, 1);            // CNTS: one quadword
    spr_word(0x3FE4, 0x330000);
    spr_word(0x3FF0, 0x11223344u);
    spr_word(0, (7u << 28) | 1u);  // END: one more quadword
    spr_word(4, 0x330040);
    spr_word(0x10, 0x55667788u);
    dma_write(0x1000E000, 1 | (2u << 4));  // SPR_FROM controls the stall address
    dma_write(0x1000D080, 0x3FE0);
    dma_write(0x1000D000, 0x100 | (1u << 2));
    CHECK(get32(0x330000) == 0x11223344u && get32(0x330040) == 0x55667788u);
    CHECK(dmac::read(0x1000D080) == 0x20 && dmac::read(0x1000E060) == 0x330010);
    CHECK(!(dmac::read(0x1000D000) & 0x100) && (intc::d_stat() & (1u << dmac::kSprFrom)));

    // An interrupt at the last VIF word still stalls DMA completion.
    Vif& v = vif(0);
    v.reset();
    intc::write_d_stat(1);
    std::memset(m.host(0x340000, 32), 0, 32);
    put32(0x34000c, 0x80000000u);
    dma_write(0x10008010, 0x340000);
    dma_write(0x10008020, 1);
    dma_write(0x10008000, 0x101);
    CHECK(v.stalled() && (dmac::read(0x10008000) & 0x100) && !(intc::d_stat() & 1));
    dma_write(0x10008000, 0x1FD);
    CHECK(dmac::read(0x10008000) == 0x101);
    dma_write(0x10003810, 8);
    CHECK(!(dmac::read(0x10008000) & 0x100) && (intc::d_stat() & 1));

    // No pending words from an aborted transfer may leak into the next one.
    put32(0x340000, 0x80000000u);
    put32(0x340004, (5u << 24) | 2u);  // STMOD 2, left in the DMA buffer by the interrupt
    dma_write(0x10008010, 0x340000);
    dma_write(0x10008020, 1);
    dma_write(0x10008000, 0x101);
    CHECK(v.stalled() && v.mode == 0);
    dma_write(0x10008000, 0);
    CHECK(dmac::read(0x10008000) == 1);
    dma_write(0x10003810, 8);
    dma_write(0x10008010, 0x340010);
    dma_write(0x10008020, 1);
    dma_write(0x10008000, 0x101);
    CHECK(v.mode == 0);
}

// --- VIF UNPACK --------------------------------------------------------------------------------------------------

void test_unpack() {
    std::mt19937 rng(1234);
    alignas(16) static uint8_t mem_a[16384], mem_b[16384], code[16384];
    Vif& v = vif(1);
    int cases = 0;
    for (int iter = 0; iter < 4000; ++iter) {
        v.reset();
        v.data = mem_a;
        v.code = code;
        v.data_bytes = v.code_bytes = 16384;
        machine_test::UnpackRef ref;
        unsigned vn = rng() & 3, vl = rng() & 3;
        if (vl == 3) vn = 3;
        const bool masked = rng() & 1;
        const uint32_t cl = 1 + rng() % 4, wl = 1 + rng() % 4;
        const uint32_t num = 1 + rng() % 40;
        const uint32_t mode = rng() % 3;
        const uint32_t mask = static_cast<uint32_t>(rng());
        uint32_t row[4], col[4];
        for (unsigned k = 0; k < 4; ++k) row[k] = static_cast<uint32_t>(rng()), col[k] = static_cast<uint32_t>(rng());
        const uint32_t addr = rng() % 1024, usn = rng() & 1, flg = rng() & 1;
        for (size_t k = 0; k < sizeof mem_a; ++k) mem_a[k] = mem_b[k] = static_cast<uint8_t>(rng());

        std::vector<uint32_t> stream;
        // STCYCL, STMOD, STMASK, STROW, STCOL, BASE/OFFSET (TOPS), then UNPACK.
        stream.push_back((0x01u << 24) | (wl << 8) | cl);
        stream.push_back((0x05u << 24) | mode);
        stream.push_back(0x20u << 24);
        stream.push_back(mask);
        stream.push_back(0x30u << 24);
        stream.insert(stream.end(), row, row + 4);
        stream.push_back(0x31u << 24);
        stream.insert(stream.end(), col, col + 4);
        stream.push_back((0x03u << 24) | 0x123u);  // BASE
        stream.push_back((0x02u << 24) | 0x40u);   // OFFSET: TOPS = BASE
        const uint32_t cmd = ((0x60u | (masked ? 0x10u : 0u) | (vn << 2) | vl) << 24) | ((num & 0xFF) << 16) | (flg << 15) | (usn << 14) | addr;
        uint32_t in_vectors = num;
        if (wl > cl) in_vectors = (num / wl) * cl + std::min(num % wl, cl);
        const uint32_t bytes = in_vectors * (vl == 3 ? 2u : (vn + 1) * (4u >> vl));
        std::vector<uint32_t> payload((bytes + 3) / 4);
        for (uint32_t& w : payload) w = static_cast<uint32_t>(rng());
        stream.push_back(cmd);
        stream.insert(stream.end(), payload.begin(), payload.end());
        // Fed in pieces, as DMA tags would split it.
        size_t at = 0;
        while (at < stream.size()) {
            const size_t n = std::min<size_t>(1 + rng() % 7, stream.size() - at);
            CHECK(v.feed(std::span<const uint32_t>(stream.data() + at, n)) == n);
            at += n;
        }

        ref.cycle = (wl << 8) | cl;
        ref.mode = mode;
        ref.mask = mask;
        std::memcpy(ref.row, row, 16);
        std::memcpy(ref.col, col, 16);
        ref.tops = 0x123;
        ref.run(cmd, payload, reinterpret_cast<uint32_t*>(mem_b), 1024);
        const bool same = std::memcmp(mem_a, mem_b, sizeof mem_a) == 0 && std::memcmp(v.row, ref.row, 16) == 0;
        if (!same && g_failures < 10) {
            std::fprintf(stderr, "unpack differs: cmd %08x cycle %u/%u mode %u mask %08x\n", cmd, cl, wl, mode, mask);
        }
        CHECK(same);
        ++cases;
    }
    std::printf("unpack: %d cases, %s\n", cases, g_failures ? "FAILED" : "ok");
}

void test_dmac_registers() {
    Machine& m = machine();
    dmac::reset();
    for (const uint32_t reg : {0x1000A010u, 0x1000A030u, 0x1000A040u, 0x1000A050u}) {
        dma_write(reg, UINT32_MAX);
        CHECK(dmac::read(reg) == 0xFFFFFFF0u);
    }
    dma_write(0x1000E000, UINT32_MAX);
    CHECK(dmac::read(0x1000E000) == 0x7FFu);
    for (const uint32_t reg : {0x1000E040u, 0x1000E050u, 0x1000E060u}) {
        dma_write(reg, UINT32_MAX);
        CHECK(dmac::read(reg) == 0x7FFFFFF0u);
    }
    dma_write(0x1000E030, UINT32_MAX);
    CHECK(dmac::read(0x1000E030) == 0x00FF00FFu);

    dma_write(0x1000E000, 1);
    dma_write(0x1000E020, 0xFC00FC00u);  // global priority on, all channel priorities off
    CHECK(dmac::read(0x1000E020) == 0x80000000u);
    intc::write_d_stat(1u << dmac::kSprTo);
    put32(0x00328000, 0x11223344);
    std::memset(m.scratch(), 0, 16);
    dma_write(0x1000D410, 0x00328000);
    dma_write(0x1000D420, 1);
    dma_write(0x1000D480, 0);
    dma_write(0x1000D400, 0x100);
    CHECK((dmac::read(0x1000D400) & 0x100) && !(intc::d_stat() & (1u << dmac::kSprTo)));
    dma_write(0x1000E020, 0x80000000u | (1u << (16 + dmac::kSprTo)));
    uint32_t copied = 0;
    std::memcpy(&copied, m.scratch(), sizeof copied);
    CHECK(copied == 0x11223344 && !(dmac::read(0x1000D400) & 0x100) && (intc::d_stat() & (1u << dmac::kSprTo)));
}

void test_gif_masked_fifo() {
    Machine& m = machine();
    dmac::reset();
    Vif& v = vif(1);
    v.reset();
    g_gif_out.clear();
    m.ports().gif = [](int path, std::span<const U128> packets) {
        CHECK(path == 3);
        g_gif_out.insert(g_gif_out.end(), packets.begin(), packets.end());
    };
    const uint32_t mask[] = {0x06008000}, unmask[] = {0x06000000};
    CHECK(v.feed(mask) == 1 && v.path3_masked());
    constexpr uint32_t first = 0x00318000;
    data(first, 20, 0x100);
    const auto start = [](uint32_t address, uint32_t count) {
        intc::write_d_stat(1u << dmac::kGif);
        dma_write(0x1000A010, address);
        dma_write(0x1000A020, count);
        dma_write(0x1000A000, 0x100);
    };
    start(first, 2);
    CHECK(g_gif_out.empty() && (intc::d_stat() & (1u << dmac::kGif)));
    start(first + 32, 18);
    CHECK(g_gif_out.empty() && dmac::read(0x1000A010) == first + 16 * 16 && dmac::read(0x1000A020) == 4);
    CHECK((dmac::read(0x1000A000) & 0x100) && !(intc::d_stat() & (1u << dmac::kGif)));
    CHECK(v.feed(unmask) == 1 && !v.path3_masked());
    CHECK(!(dmac::read(0x1000A000) & 0x100) && (intc::d_stat() & (1u << dmac::kGif)));
    CHECK(g_gif_out.size() == 20);
    for (size_t i = 0; i < g_gif_out.size(); ++i) CHECK(g_gif_out[i].w[0] == 0x100 + i * 4);

    // The two mask sources are independent. CPU FIFO stores and DMA share the same retained data.
    g_gif_out.clear();
    Cpu cpu{};
    m.init_cpu(cpu, nullptr);
    dma_write(0x10003010, 5);  // M3R and intermittent flag
    CHECK(v.feed(mask) == 1);
    const U128 cpu_word{.w = {0x12345678, 0, 0, 0}};
    qilin::rt::ee::store128(cpu, 0x10006000, cpu_word);
    start(first, 2);
    const auto status = [&] { return qilin::rt::ee::load<uint32_t>(cpu, 0x10003020); };
    CHECK(g_gif_out.empty() && status() == (3u << 24 | 0x47));
    CHECK(v.feed(unmask) == 1 && g_gif_out.empty() && status() == (3u << 24 | 0x45));
    dma_write(0x10003010, 4);
    CHECK(status() == 4 && g_gif_out.size() == 3);
    CHECK(g_gif_out.size() == 3 && g_gif_out[0].w[0] == 0x12345678 &&
          g_gif_out[1].w[0] == 0x100 && g_gif_out[2].w[0] == 0x104);
    intc::write_d_stat(1u << dmac::kGif);
    m.ports().gif = {};
}

void test_vif_unpack_edges() {
    Vif v(1);
    alignas(16) uint32_t data[32] = {};
    uint8_t code[64] = {};
    v.data = reinterpret_cast<uint8_t*>(data);
    v.data_bytes = sizeof data;
    v.code = code;
    v.code_bytes = sizeof code;

    const uint32_t filling[] = {0x30000000, 11, 22, 33, 44, 0x01000001, 0x60030000, 42, 0x05000003};
    CHECK(v.feed(filling) == std::size(filling));
    CHECK(v.cycle == 1 && v.mode == 3);
    CHECK(std::all_of(data, data + 4, [](auto value) { return value == 42; }));
    CHECK(std::memcmp(data + 4, v.row, 16) == 0 && std::memcmp(data + 8, v.row, 16) == 0);

    const uint32_t update_row[] = {0x01000101, 0x6C010003, 1, 2, 3, 4};
    CHECK(v.feed(update_row) == std::size(update_row));
    const uint32_t next_row[] = {1, 2, 3, 4};
    CHECK(std::memcmp(v.row, next_row, 16) == 0 && std::memcmp(data + 12, next_row, 16) == 0);

    const uint32_t packed_color[] = {0x05000002, 0x6F010004, 0x0000801F};
    CHECK(v.feed(packed_color) == std::size(packed_color));
    const uint32_t color[] = {248, 0, 0, 128};
    CHECK(std::memcmp(data + 16, color, 16) == 0 && std::memcmp(v.row, next_row, 16) == 0);

    const uint32_t unpack[] = {0x05000000, 0x6D020006, 0x00020001, 0x00040003, 0x00060005, 0x00080007};
    CHECK(v.feed(std::span(unpack).first(2)) == 2 && v.read(0x60) == 2);
    CHECK(v.feed(std::span(unpack).subspan(2, 2)) == 2 && v.read(0x60) == 1);
    CHECK(v.feed(std::span(unpack).last(2)) == 2 && v.read(0x60) == 0);

    const uint32_t mpg[] = {0x4A020000, 0xAB, 0xCD, 0xEF, 0x12};
    CHECK(v.feed(std::span(mpg).first(1)) == 1 && v.read(0x60) == 2);
    CHECK(v.feed(std::span(mpg).subspan(1, 2)) == 2 && v.read(0x60) == 1);
    CHECK(v.feed(std::span(mpg).last(2)) == 2 && v.read(0x60) == 0);
    CHECK(code[0] == 0xAB && code[8] == 0xEF);
}

void test_vif_execution_wrap() {
    Machine& m = machine();
    uint32_t seen_pc = 0, seen_itop = 0, seen_top = 0;
    m.ports().vu_run = [&](unsigned, uint32_t pc) { seen_pc = pc; };
    m.ports().vu_tops = [&](unsigned, uint32_t itop, uint32_t top) { seen_itop = itop; seen_top = top; };
    Vif v0(0);
    const uint32_t vu0[] = {0x040003AB, 0x1400FFFF};
    CHECK(v0.feed(vu0) == 2 && seen_itop == 0xAB && seen_pc == 0x1FF);
    Vif v1(1);
    const uint32_t vu1[] = {0x040003AB, 0x030003F0, 0x02000020, 0x1400FFFF, 0x17000000};
    CHECK(v1.feed(vu1) == 5 && seen_itop == 0x3AB && seen_top == 0x10 && seen_pc == kVuContinue);
    const uint32_t next_pc[] = {0x1400FFFF};
    CHECK(v1.feed(next_pc) == 1 && seen_pc == 0x7FF);
    m.ports().vu_run = {};
    m.ports().vu_tops = {};
}

void test_interrupt_pending() {
    intc::reset();
    constexpr uint32_t gs = 1u << intc::kGs, sbus = 1u << intc::kSbus;
    intc::write_i_mask(gs | sbus);
    constexpr unsigned kRounds = 4096;
    std::atomic<unsigned> arrivals{0};
    const auto meet = [&] {
        const unsigned end = (arrivals.fetch_add(1) | 1u) + 1u;
        while (arrivals.load() < end) std::this_thread::yield();
    };
    std::thread other([&] {
        for (unsigned i = 0; i < kRounds; ++i) {
            meet();
            intc::raise(intc::kSbus);
            meet();
        }
    });
    for (unsigned i = 0; i < kRounds; ++i) {
        intc::raise(intc::kGs);
        meet();
        intc::write_i_stat(gs);
        meet();
        CHECK(intc::i_stat() == sbus && intc::pending());
        CHECK(intc::take_intc() == sbus && !intc::pending());
    }
    other.join();
    intc::reset();
}

void test_vif_control() {
    dmac::reset();
    for (unsigned unit : {0u, 1u}) {
        Vif& v = vif(unit);
        v.reset();
        const uint32_t commands[] = {0x20000000, 0xAABBCCDD, 0x05000002};
        CHECK(v.feed(std::span(commands).first(1)) == 1);
        CHECK((v.read(0) & 3) == 1);
        v.write(0x10, 4);  // STOP after the current STMASK completes
        CHECK(!v.stalled() && !(v.read(0) & (1u << 8)));
        CHECK(v.feed(std::span(commands).subspan(1)) == 1);
        CHECK(v.stalled() && (v.read(0) & (7u << 8)) == (1u << 8));
        CHECK(v.mask == commands[1] && v.mode == 0);
        v.write(0x10, 8);
        CHECK(!v.stalled() && v.feed(std::span(commands).last(1)) == 1 && v.mode == 2);

        CHECK(v.feed(std::span(commands).first(1)) == 1);
        v.write(0x10, 2);  // Force break immediately, even inside a command.
        CHECK(v.stalled() && (v.read(0) & ((7u << 8) | 3u)) == (1u << 9));
        CHECK(v.feed(std::span(commands).subspan(1)) == 0);
        v.write(0x10, 8);
        CHECK(!v.stalled() && (v.read(0) & 3) == 1);
        CHECK(v.feed(std::span(commands).subspan(1)) == 2);

        const uint32_t mark_and_irq[] = {0x07001234, 0x80000000};
        CHECK(v.feed(mark_and_irq) == 2);
        CHECK(v.stalled() && (v.read(0) & ((3u << 10) | (1u << 6))) == ((3u << 10) | (1u << 6)));
        v.write(0x10, 8);
        CHECK(!v.stalled() && (v.read(0) & ((3u << 10) | (1u << 6))) == (1u << 6));
        v.write(0x30, 0x5678);
        CHECK(v.mark == 0x5678 && !(v.read(0) & (1u << 6)));


        const uint32_t mark_irq[] = {0x87009999, 0x05000001};
        const uint32_t vif_cause = 1u << (unit == 0 ? intc::kVif0 : intc::kVif1);
        intc::write_i_stat(vif_cause);
        CHECK(v.feed(mark_irq) == 2 && !v.stalled());
        CHECK((v.read(0) & (3u << 10)) == (1u << 11));
        CHECK((intc::i_stat() & vif_cause) && v.mark == 0x9999 && v.mode == 1);
        v.write(0x10, 8);

        const uint32_t bad_command[] = {0xBF000000, 0x05000003};
        intc::write_i_stat(vif_cause);
        CHECK(v.feed(bad_command) == 1 && v.stalled());
        CHECK((v.read(0) & (1u << 13)) && !(intc::i_stat() & vif_cause));
        v.write(0x10, 8);
        CHECK(!v.stalled() && !(v.read(0) & (1u << 13)));
        v.write(0x20, 4);
        CHECK(v.feed(bad_command) == 2 && !v.stalled() && v.mode == 3);
        CHECK(!(v.read(0) & (1u << 13)));

        v.write(0x120, 0x01020304);
        v.write(0x150, 0x12345678);
        v.write(0x20, 7);
        if (unit == 1) {
            const uint32_t mskpath3[] = {0x06008000};
            CHECK(v.feed(mskpath3) == 1 && v.path3_masked());
        }
        CHECK(v.feed(std::span(commands).first(1)) == 1);
        v.write(0x10, 1);
        CHECK(v.read(0) == 0 && v.read(0x20) == 0 && !v.path3_masked());
        CHECK(v.read(0x120) == 0x01020304 && v.read(0x150) == 0x12345678);
        CHECK(v.feed(std::span(commands).last(1)) == 1 && v.mode == 2 && v.mask == 0);
    }
}

void test_vif_cpu_fifo() {
    Machine& m = machine();
    Cpu cpu{};
    m.init_cpu(cpu, nullptr);
    dmac::reset();
    for (unsigned unit : {0u, 1u}) {
        const uint32_t fifo = 0x10004000u + unit * 0x1000;
        const uint32_t stat = 0x10003800u + unit * 0x400;
        Vif& v = vif(unit);
        v.reset();
        const U128 commands{.w = {0x80000000, 0x05000001, 0x80000000, 0x05000002}};
        const U128 following{.w = {0x07001111, 0, 0, 0}};
        qilin::rt::ee::store128(cpu, fifo, commands);
        CHECK(v.stalled() && (v.read(0) >> 24) == 1 && v.mode == 0);
        qilin::rt::ee::store128(cpu, fifo, following);
        CHECK((v.read(0) >> 24) == 2 && v.mark == 0);
        dma_write(stat + 0x10, 8);
        CHECK(v.stalled() && (v.read(0) >> 24) == 2 && v.mode == 1 && v.mark == 0);
        dma_write(stat + 0x10, 8);
        CHECK(!v.stalled() && (v.read(0) >> 24) == 0 && v.mode == 2 && v.mark == 0x1111);
        qilin::rt::ee::store128(cpu, fifo, commands);
        dma_write(stat + 0x10, 1);
        CHECK(!v.stalled() && v.read(0) == 0 && v.mode == 0);
    }

    unsigned reads = 0;
    m.ports().gs_readback = [&](std::span<U128> data) -> size_t {
        CHECK(data.size() == 1);
        data[0].w[0] = 0x10203040;
        return reads++ == 0 ? 1 : 0;
    };
    constexpr uint32_t fdr = 1u << 23;
    dma_write(0x10003800, fdr);
    CHECK(!(vif(0).read(0) & fdr));
    CHECK(qilin::rt::ee::load128(cpu, 0x10005000).w[0] == 0 && reads == 0);
    dma_write(0x10003C00, fdr);
    CHECK((vif(1).read(0) & fdr) && qilin::rt::ee::load128(cpu, 0x10005000).w[0] == 0x10203040);
    CHECK(qilin::rt::ee::load128(cpu, 0x10005000).w[0] == 0 && reads == 2);
    dma_write(0x10003C00, 0);
    CHECK(!(vif(1).read(0) & fdr) && qilin::rt::ee::load128(cpu, 0x10005000).w[0] == 0 && reads == 2);
    m.ports().gs_readback = {};
}

void test_vif_reverse_dma() {
    dmac::reset();
    Machine& m = machine();
    constexpr uint32_t dst = 0x00308000;
    put32(dst + 16, 0xDEADBEEF);
    m.ports().gs_readback = [](std::span<U128> out) -> size_t {
        CHECK(out.size() == 2);
        out[0].w[0] = 0x12345678;
        return 1;
    };
    intc::write_d_stat(1u << 1);
    dma_write(0x10009010, dst);
    dma_write(0x10009020, 2);
    dma_write(0x10009000, 0x100);
    CHECK(get32(dst) == 0x12345678 && get32(dst + 16) == 0xDEADBEEF);
    CHECK(dmac::read(0x10009010) == dst + 16 && dmac::read(0x10009020) == 1);
    CHECK(!(dmac::read(0x10009000) & 0x100) && (intc::d_stat() & (1u << 1)));
    m.ports().gs_readback = {};
}

// MPG, MSCAL (with TOP/ITOP double buffering), DIRECT, and the interrupt bit's stall through a VIF1 DMA chain.
void test_vif_dma() {
    Machine& m = machine();
    dmac::reset();
    alignas(16) static uint8_t mem[16384], code[16384];
    Vif& v = vif(1);
    v.reset();
    v.data = mem;
    v.code = code;
    v.data_bytes = v.code_bytes = 16384;
    std::vector<uint32_t> runs, tops;
    m.ports().vu_run = [&](unsigned unit, uint32_t pc) {
        CHECK(unit == 1);
        runs.push_back(pc);
    };
    m.ports().vu_tops = [&](unsigned, uint32_t, uint32_t top) { tops.push_back(top); };
    uint32_t mpg_bytes = 0;
    m.ports().vu_code_written = [&](unsigned, uint32_t, uint32_t bytes) { mpg_bytes += bytes; };
    g_gif_out.clear();
    g_gif_paths.clear();
    m.ports().gif = [](int path, std::span<const U128> q) {
        g_gif_paths.push_back(path);
        g_gif_out.insert(g_gif_out.end(), q.begin(), q.end());
    };
    dma_write(0x1000E000, 1);
    // cnt tag with TTE: the tag's words 2-3 are VIF codes (NOP; BASE 0x10).
    const uint32_t t = 0x300000;
    tag(t, 4, 1, 0, false, 0, (0x03u << 24) | 0x10);
    // OFFSET 0x20, MPG 2 instructions at 0, MSCAL 0 (with the interrupt bit), MSCAL 8, DIRECT 1.
    const uint32_t words[] = {(0x02u << 24) | 0x20,
                              (0x4Au << 24) | (2u << 16) | 0, 0x11, 0x22, 0x33, 0x44,
                              (0x14u << 24) | 0 | 0x80000000u,
                              (0x14u << 24) | 8,
                              0, 0, (0x50u << 24) | 1,
                              0xAA, 0xBB, 0xCC, 0xDD, 0, 0, 0};
    static_assert(std::size(words) == 18);
    for (size_t i = 0; i < 16; ++i) put32(t + 16 + static_cast<uint32_t>(i) * 4, words[i]);
    tag(t + 80, 1, 7, 0);
    put32(t + 96, words[16]);
    put32(t + 100, words[17]);
    put32(t + 104, 0);
    put32(t + 108, 0);
    dma_write(0x10009030, t);
    dma_write(0x10009000, 0x100 | (1u << 2) | (1u << 6) | 1u);  // STR, chain, TTE, from memory
    CHECK(runs.size() == 1 && runs[0] == 0);
    CHECK(mpg_bytes == 16);
    CHECK(code[0] == 0x11 && code[12] == 0x44);
    CHECK(v.stalled());
    CHECK(intc::i_stat() & (1u << intc::kVif1));
    CHECK(dmac::regs(1).chcr & 0x100);
    intc::write_i_stat(1u << intc::kVif1);
    dma_write(0x10003C10, 8);  // FBRST.STC
    CHECK(runs.size() == 2 && runs[1] == 8);
    CHECK(tops.size() == 2 && tops[0] == 0x10 && tops[1] == 0x30);  // BASE, then BASE + OFFSET
    CHECK(g_gif_paths.size() == 1 && g_gif_paths[0] == 2 && g_gif_out.size() == 1 && g_gif_out[0].w[0] == 0xAA);
    CHECK(!(dmac::regs(1).chcr & 0x100));
    m.ports() = Ports{};
    std::printf("vif dma: %s\n", g_failures ? "FAILED" : "ok");
}

// The computer's sleep is left out of the machine's clock; a pause's time is not (it counts as it did).
std::atomic<int64_t> g_test_clock{0};
void test_clock_sleep() {
    constexpr int64_t second = 1'000'000'000;
    g_test_clock = 10 * second;
    set_host_clock_for_tests([] { return g_test_clock.load(); });
    (void)computer_slept();
    const int64_t before = now_ns();
    g_test_clock += second;
    CHECK(now_ns() - before == second);  // (a second without a reading is a second)
    g_test_clock += 3600 * second;
    const int64_t woken = now_ns();
    CHECK(woken - before >= second && woken - before < 2 * second);
    CHECK(computer_slept() && !computer_slept());
    g_test_clock += second / 2;
    CHECK(now_ns() - woken == second / 2);
    const int64_t paused_at = now_ns();
    request_pause(true);
    g_test_clock += 60 * second;
    request_pause(false);
    CHECK(now_ns() - paused_at == 60 * second);
    CHECK(!computer_slept());
    // Two threads reading through a sleep: neither sees time go back, nor the hour.
    std::atomic<bool> back{false}, stop{false};
    const int64_t first = now_ns();
    const auto reader = [&] {
        for (int64_t last = now_ns(); !stop;) {
            const int64_t now = now_ns();
            if (now < last) back = true;
            last = now;
        }
    };
    std::thread a(reader), b(reader);
    for (int i = 0; i < 200; ++i) g_test_clock += i % 20 == 19 ? 3600 * second : second / 100, std::this_thread::yield();
    stop = true;
    a.join(), b.join();
    CHECK(!back && now_ns() - first < 30 * second);
    set_host_clock_for_tests(nullptr);
    std::printf("clock and sleep: %s\n", g_failures ? "FAILED" : "ok");
}

}  // namespace

int main() {
    test_clock_sleep();  // (first: the clock starts again after it)
    test_disc_path();
    test_launch_image();
    test_port_entries();
    test_eret();
    test_perf_counters();
    test_unpack();
    test_vif_unpack_edges();
    test_vif_execution_wrap();
    test_interrupt_pending();
    test_vif_control();
    test_vif_cpu_fifo();
    test_vif_reverse_dma();
    test_vif_dma();
    test_dma();
    test_dma_edges();
    test_dmac_registers();
    test_gif_masked_fifo();
    test_timer_flags();
    test_narrow_register_writes();
    test_timer_owed();
    test_vblank_rate();
    test_wake_margin();
    test_scheduler();
    kernel::stop_clock();
    const int code = g_failures ? 1 : 0;
    if (g_failures)
        std::fprintf(stderr, "%d checks failed\n", g_failures);
    else
        std::printf("all machine tests passed\n");
    std::fflush(nullptr);
    // As the game ends (main.cpp): the scheduler test's guest threads that are still waiting stay parked on their
    // detached host threads, so the process ends without destroying the kernel's statics under them.
    std::_Exit(code);
}
