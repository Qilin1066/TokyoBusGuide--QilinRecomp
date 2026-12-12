// The machine's tests (no game data, no other part): the scheduler's semantics through the kernel's calls, interrupt
// handlers and alarms, DMA chain walking, VIF UNPACK against a separately written reference (machine_vif_ref.hpp).
//
// The "guest functions" here are C++ functions of the lifted functions' shape at made-up addresses.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "dmac.hpp"
#include "intc.hpp"
#include "kernel.hpp"
#include "machine.hpp"
#include "machine_vif_ref.hpp"
#include "thread.hpp"
#include "vif.hpp"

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

void put32(uint32_t a, uint32_t v) { std::memcpy(machine().host(a, 4), &v, 4); }
uint32_t get32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, machine().host(a, 4), 4);
    return v;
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

int32_t irq_handler_signal(Cpu& c) {
    g_irq_count.fetch_add(1);
    sys(c, -0x43, static_cast<uint32_t>(g_sema2));  // iSignalSema
    return 0;
}
void irq_handler(Cpu& c) { c.gpr[2].d[0] = static_cast<uint64_t>(irq_handler_signal(c)); }

void alarm_handler(Cpu& c) {
    g_alarm_count.fetch_add(1);
    sys(c, -0x43, static_cast<uint32_t>(g_sema2));
    c.gpr[2].d[0] = 0;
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

    // An interrupt handler (VBLANK start) signals a semaphore main waits on.
    const int32_t h = sys(c, 0x10, intc::kVblankStart, 0x00300300, 0, 0);  // AddIntcHandler
    CHECK(h > 0);
    sys(c, 0x14, intc::kVblankStart);  // EnableIntc
    for (int i = 0; i < 3; ++i) sys(c, 0x44, static_cast<uint32_t>(g_sema2));
    CHECK(g_irq_count.load() >= 3);
    sys(c, 0x15, intc::kVblankStart);  // DisableIntc
    sys(c, 0x11, intc::kVblankStart, static_cast<uint32_t>(h));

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

    g_done = true;
    sys(c, 0x04, 0);  // Exit(0)
}

const FunctionEntry kFunctions[] = {
    {0x00100000, main_thread}, {0x00300000, thread_b}, {0x00300100, thread_c},
    {0x00300200, thread_d},    {0x00300300, irq_handler}, {0x00300400, alarm_handler},
};

void test_scheduler() {
    Machine& m = machine();
    m.set_functions(kFunctions, std::size(kFunctions));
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

}  // namespace

int main() {
    test_port_entries();
    test_eret();
    test_perf_counters();
    test_unpack();
    test_vif_dma();
    test_dma();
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
