// The EE kernel's system calls, by number (kernel.hpp). The numbers the two games' libkernel stubs use were found by
// scanning their ELFs for `addiu v1, zero, N; syscall` and the calls to each stub (docs/machine.md lists them); every
// number either game calls is implemented here, anything else stops the game naming the number.
//
// A negative number is the interrupt-context variant (iSignalSema = -0x43): the same work, never a thread switch.
// Arguments a0-a3 (and t0, t1), the result in v0.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "dmac.hpp"
#include "host_profile.hpp"
#include "intc.hpp"
#include "kernel.hpp"
#include "qilin/rt/report.hpp"
#include "timer.hpp"
#include "trace.hpp"

namespace tokyobus::kernel {

namespace {

std::vector<std::string> g_argv;
uint32_t g_heap_end = 0;
uint32_t g_main_stack = 0;  // the first thread's stack base (SetupThread)
uint32_t g_osd_config = 0;  // GetOsdConfigParam: Japanese, 4:3, RGB
std::atomic<uint64_t> g_syscalls{0};
// TOKYOBUS_TRACE_SYSCALL=1 logs every system call (a development aid).
// TOKYOBUS_TRACE_SYSCALL=<number> (hex, e.g. 0x3e) adds the lifted functions on the host stack to that number's lines
// (Windows, with TOKYOBUS_HOST_SYMBOLS).
const char* const g_trace_env = std::getenv("TOKYOBUS_TRACE_SYSCALL");
const bool g_trace_syscall = g_trace_env && *g_trace_env && std::strcmp(g_trace_env, "0") != 0;
const long g_trace_stack_of = g_trace_syscall && g_trace_env[0] == '0' && g_trace_env[1] == 'x' ? std::strtol(g_trace_env, nullptr, 16) : -1;

void log_guest_stack() {
#ifdef _WIN32
    void* frames[48];
    const unsigned short n = RtlCaptureStackBackTrace(1, 48, frames, nullptr);
    std::string line = "  stack:";
    for (unsigned short i = 0; i < n; ++i) {
        const std::string place = host_place(reinterpret_cast<uintptr_t>(frames[i]));
        const size_t at = place.find("ee_");
        if (at == std::string::npos) continue;
        line += ' ';
        line += place.substr(at + 3, 8);
    }
    qilin::rt::log("%s", line.c_str());
#endif
}

// The kernel's table of system call handlers as the game can see it (SetSyscall writes it; libkernel's patches look
// for their own entries in kernel memory to find it): 256 words at kernel address 0x80002000 (RDRAM 0x2000).
constexpr uint32_t kSyscallTable = 0x00002000;
// Handlers the game installed (SetSyscall) for numbers the native kernel doesn't serve: guest functions, called as
// the kernel would call them (kernel mode is nothing special here).
uint32_t g_user_syscall[256] = {};

uint32_t arg(const Cpu& c, unsigned n) { return c.gpr[4 + n].w[0]; }
void ret(Cpu& c, int64_t v) { c.gpr[2].d[0] = static_cast<uint64_t>(v); }
void ret32(Cpu& c, int32_t v) { ret(c, v); }

uint32_t rd32(uint32_t a) {
    uint32_t v;
    uint8_t* p = machine().host(a, 4);
    if (!p) qilin::rt::fatal("kernel: a parameter block at %08x is not in RDRAM", a);
    std::memcpy(&v, p, 4);
    return v;
}
void wr32(uint32_t a, uint32_t v) {
    uint8_t* p = machine().host(a, 4);
    if (!p) qilin::rt::fatal("kernel: a result block at %08x is not in RDRAM", a);
    std::memcpy(p, &v, 4);
}

const char* syscall_name(int32_t n) {
    switch (n < 0 ? -n : n) {
        case 0x01: return "ResetEE";
        case 0x02: return "SetGsCrt";
        case 0x04: return "Exit";
        case 0x06: return "LoadExecPS2";
        case 0x07: return "ExecPS2";
        case 0x0D: return "SetVTLBRefillHandler";
        case 0x0E: return "SetVCommonHandler";
        case 0x10: return "AddIntcHandler";
        case 0x11: return "RemoveIntcHandler";
        case 0x12: return "AddDmacHandler";
        case 0x13: return "RemoveDmacHandler";
        case 0x14: return "EnableIntc";
        case 0x15: return "DisableIntc";
        case 0x16: return "EnableDmac";
        case 0x17: return "DisableDmac";
        case 0x18: return "SetAlarm";
        case 0x19: return "ReleaseAlarm";
        case 0x1A: return "iEnableIntc";
        case 0x1B: return "iDisableIntc";
        case 0x1C: return "iEnableDmac";
        case 0x1D: return "iDisableDmac";
        case 0x1E: return "iSetAlarm";
        case 0x1F: return "iReleaseAlarm";
        case 0x20: return "CreateThread";
        case 0x21: return "DeleteThread";
        case 0x22: return "StartThread";
        case 0x23: return "ExitThread";
        case 0x24: return "ExitDeleteThread";
        case 0x25: return "TerminateThread";
        case 0x29: return "ChangeThreadPriority";
        case 0x2B: return "RotateThreadReadyQueue";
        case 0x2D: return "ReleaseWaitThread";
        case 0x2F: return "GetThreadId";
        case 0x30: return "ReferThreadStatus";
        case 0x32: return "SleepThread";
        case 0x33: return "WakeupThread";
        case 0x35: return "CancelWakeupThread";
        case 0x37: return "SuspendThread";
        case 0x39: return "ResumeThread";
        case 0x3C: return "SetupThread";
        case 0x3D: return "SetupHeap";
        case 0x3E: return "EndOfHeap";
        case 0x40: return "CreateSema";
        case 0x41: return "DeleteSema";
        case 0x42: return "SignalSema";
        case 0x43: return "iSignalSema";
        case 0x44: return "WaitSema";
        case 0x45: return "PollSema";
        case 0x46: return "iPollSema";
        case 0x47: return "ReferSemaStatus";
        case 0x48: return "iReferSemaStatus";
        case 0x4A: return "SetOsdConfigParam";
        case 0x4B: return "GetOsdConfigParam";
        case 0x5C: return "EnableIntcHandler";
        case 0x5D: return "DisableIntcHandler";
        case 0x5E: return "EnableDmacHandler";
        case 0x5F: return "DisableDmacHandler";
        case 0x64: return "FlushCache";
        case 0x68: return "iFlushCache";
        case 0x70: return "GsGetIMR";
        case 0x71: return "GsPutIMR";
        case 0x73: return "SetVSyncFlag";
        case 0x74: return "SetSyscall";
        case 0x76: return "sceSifDmaStat";
        case 0x77: return "sceSifSetDma";
        case 0x78: return "sceSifSetDChain";
        case 0x79: return "sceSifSetReg";
        case 0x7A: return "sceSifGetReg";
        case 0x75: return "_print";
        case 0x7B: return "ExecOSD";
        case 0x7C: return "Deci2Call";
        case 0x7E: return "MachineType";
        case 0x7F: return "GetMemorySize";
        case 0x55: case 0x56: case 0x57: case 0x58: case 0x59: case 0x5B: case 0x82: return "(a TLB call)";
        case 0x80: return "GetGsDxDyOffset";
        case 0x6B: return "SifStopDma";
        default: return "(not implemented)";
    }
}

int32_t status_word(const Thread& t) {
    switch (t.state) {
        case ThreadState::Running: return kThsRun;
        case ThreadState::Ready: return kThsReady;
        case ThreadState::Wait: return kThsWait;
        case ThreadState::Suspend: return kThsSuspend;
        case ThreadState::WaitSuspend: return kThsWaitSuspend;
        default: return kThsDormant;
    }
}

// Wakes a waiting thread (ready, or suspended if it was suspended while waiting), giving its wait `result`.
void release(Scheduler& s, Thread* t, int32_t result) {
    s.unqueue(t);
    t->wait_result = result;
    if (t->state == ThreadState::WaitSuspend) {
        t->state = ThreadState::Suspend;
        t->wait = WaitKind::None;
    } else {
        s.make_ready(t);
    }
}

[[noreturn]] void exit_self(std::unique_lock<std::mutex>& lk, Scheduler& s, Thread* self, bool remove) {
    self->state = ThreadState::Dormant;
    if (remove) s.free_thread(self);
    s.leave(lk, self);  // the core goes to another; this host thread ends (a StartThread makes a new one)
    lk.unlock();
    throw ThreadExit{};
}

// Exit and ExecOSD: the game ends. The calling thread leaves the core first and the end is asked for last: once
// wait_exit returns, the host may end the process (its statics with it, the clock's and the end's condition variables
// among them), so after request_exit this host thread touches nothing of the kernel's; it only unwinds and ends.
[[noreturn]] void end_game(Scheduler& s, Thread* self, int32_t code) {
    if (self) {
        std::unique_lock lk(s.m);
        self->state = ThreadState::Dormant;
        s.leave(lk, self);  // the core goes to another thread (or the clock is told it's idle)
    }
    request_exit(code);
    throw ThreadExit{};
}

// TOKYOBUS_TRACE's Leave for a kernel call, however the call ends (a return, a thread's exit unwinding through it).
struct CallTrace {
    uint32_t key;
    ~CallTrace() { trace::note(trace::Kind::Leave, key); }
};

}  // namespace

const char* syscall_trace_name(uint32_t key) {
    if (key & trace::kRpc) return nullptr;
    const char* name = syscall_name(static_cast<int32_t>(key));
    return std::strcmp(name, "(not implemented)") == 0 ? nullptr : name;
}

void set_boot_args(const std::vector<std::string>& argv) { g_argv = argv; }
uint64_t syscall_count() { return g_syscalls.load(std::memory_order_relaxed); }

void syscall(Cpu& c, uint32_t pc) {
    const int32_t n = c.gpr[3].sw[0];
    g_syscalls.fetch_add(1, std::memory_order_relaxed);
    Machine& m = machine();
    Scheduler& s = scheduler();
    const bool irq = in_interrupt(c);
    Thread* self = irq ? nullptr : Scheduler::self();
    if (self && s.current() != self) self = nullptr;  // (a runtime host thread calling in: no switches)
    const uint32_t a0 = arg(c, 0), a1 = arg(c, 1), a2 = arg(c, 2), a3 = arg(c, 3);
    const uint32_t trace_key = static_cast<uint32_t>(n < 0 ? -n : n);
    trace::note(trace::Kind::Enter, trace_key, a0);
    const CallTrace leave{trace_key};
    if (g_trace_syscall) {
        qilin::rt::log("syscall %s0x%x (%08x %08x %08x %08x) pc %08x ra %08x thread %d", n < 0 ? "-" : "",
                       static_cast<unsigned>(n < 0 ? -n : n), a0, a1, a2, a3, pc, c.gpr[31].w[0],
                       self ? self->id : -1);
        if (n == g_trace_stack_of) log_guest_stack();
    }
    if (self) {
        if (m.ports().iop_poll) m.ports().iop_poll();
        delivery_point(c);
    }

    switch (n) {
        // --- the machine ---
        case 0x01:  // ResetEE(mask)
            ret32(c, 0);
            return;
        case 0x02:  // SetGsCrt(interlace, mode, field)
            if (!m.ports().set_crt) qilin::rt::fatal("SetGsCrt: the GS (part F) is not linked");
            m.ports().set_crt(static_cast<int>(a0), static_cast<int>(a1), static_cast<int>(a2));
            return;
        case 0x04:  // Exit(code)
            qilin::rt::log("kernel: the game called Exit(%d)", static_cast<int32_t>(a0));
            // (TOKYOBUS_RAM_AT_EXIT is written once, at the end of the run in main.cpp: here it was written a first
            // time too, unchecked and through a narrow path that fails for non-ASCII names on Windows.)
            end_game(s, self, static_cast<int32_t>(a0));
        case 0x06:  // LoadExecPS2(file, argc, argv)
            qilin::rt::fatal("LoadExecPS2(\"%s\"): running another executable is not implemented", m.guest_string(a0));
        case 0x07:
            qilin::rt::fatal("ExecPS2(%08x): running another executable is not implemented", a0);
        case 0x0D:  // SetVTLBRefillHandler(cause, handler): TLB misses never happen here
        case 0x0E:  // SetVCommonHandler(cause, handler): nor do the other exceptions it is for
            qilin::rt::log("kernel: %s(%u, %08x): recorded, never called (no TLB or exception here)", syscall_name(n), a0, a1);
            ret32(c, 0);
            return;
        case 0x10:
        case 0x12:  // AddIntcHandler / AddDmacHandler(cause, handler, next, arg)
            ret32(c, add_handler(n == 0x12, a0, a1, static_cast<int32_t>(a2), a3, c.gpr[28].w[0]));
            return;
        case 0x11:
        case 0x13:
            ret32(c, remove_handler(n == 0x13, a0, static_cast<int32_t>(a1)));
            return;
        case 0x14: case -0x1A: case 0x15: case -0x1B: {  // (i)EnableIntc / (i)DisableIntc(cause)
            if (a0 >= intc::kCauseCount) { ret32(c, 0); return; }
            const bool on = (n == 0x14 || n == -0x1A);
            const bool was = (intc::i_mask() >> a0) & 1u;
            intc::set_mask_bit(a0, on);
            ret32(c, was != on ? 1 : 0);
            break;
        }
        case 0x16: case -0x1C: case 0x17: case -0x1D: {  // (i)EnableDmac / (i)DisableDmac(channel)
            if (a0 >= 10) { ret32(c, 0); return; }
            const bool on = (n == 0x16 || n == -0x1C);
            const bool was = (intc::d_stat() >> (16 + a0)) & 1u;
            intc::set_dma_mask_bit(a0, on);
            ret32(c, was != on ? 1 : 0);
            break;
        }
        case 0x18: case -0x1E:  // (i)SetAlarm(hsyncs, handler, arg)
            ret32(c, set_alarm(a0, a1, a2, c.gpr[28].w[0]));
            return;
        case 0x19: case -0x1F:
            ret32(c, release_alarm(static_cast<int32_t>(a0)));
            return;
        case 0x5C: case -0x5C: case 0x5D: case -0x5D:  // (i)Enable/DisableIntcHandler(cause, id)
            ret32(c, enable_handler(false, a0, static_cast<int32_t>(a1), n == 0x5C || n == -0x5C));
            return;
        case 0x5E: case -0x5E: case 0x5F: case -0x5F:
            ret32(c, enable_handler(true, a0, static_cast<int32_t>(a1), n == 0x5E || n == -0x5E));
            return;
        case 0x64: case -0x68:  // FlushCache / iFlushCache: the host's memory is coherent; code the game changed
            m.check_code();     // is checked (and its patched entries redirected) here
            ret32(c, 0);
            return;
        case 0x70: case -0x70:
            ret(c, static_cast<int64_t>(gs_imr()));
            return;
        case 0x71: case -0x71:
            set_gs_imr(c.gpr[4].d[0]);
            return;
        case 0x73:  // SetVSyncFlag(flag, csr)
            set_vsync_flag(a0, a1);
            return;
        case 0x74:  // SetSyscall(number, address): the game patching the kernel
            if (a0 < 256) {
                wr32(kSyscallTable + a0 * 4, a1);
                g_user_syscall[a0] = a1;
                qilin::rt::log("kernel: SetSyscall(0x%02x, %08x)%s", a0, a1,
                               std::strcmp(syscall_name(static_cast<int32_t>(a0)), "(not implemented)") != 0 ? ": the native kernel keeps serving it" : "");
            }
            return;
        case 0x5B:  // (libkernel's TLB patch) the address of a TLB routine of its patch code: never called here
            ret32(c, static_cast<int32_t>(0x80075000u + a0 * 0x10u));
            return;
        case 0x55: case -0x55: case 0x56: case -0x56: case 0x57: case -0x57: case 0x58: case -0x58: case 0x59: case -0x59:
            // The TLB entries (libkernel's _InitTLB writes the console's standard map, PutTLBEntry): the map here is
            // fixed and is that one (ram_offset: RDRAM, its uncached mirrors, the scratchpad).
            ret32(c, static_cast<int32_t>(a0));
            return;
        case 0x82:  // _InitTLB (newer kernels): likewise
            ret32(c, 0);
            return;
        case 0x80: {  // GetGsDxDyOffset(mode, &dx, &dy, &dw, &dh): no offsets
            for (uint32_t ptr : {a1, a2, a3, c.gpr[8].w[0]})
                if (ptr) wr32(ptr, 0);
            ret32(c, 0);
            return;
        }
        case 0x6B:  // SifStopDma (sceSifResetIop before rebooting the IOP): SIF transfers are never in flight here
            ret32(c, 0);
            return;
        case 0x76: case -0x76:
            if (!m.ports().sif_dma_stat) qilin::rt::fatal("sceSifDmaStat: SIF (part G) is not linked");
            ret32(c, m.ports().sif_dma_stat(a0));
            return;
        case 0x77: case -0x77: case 0x78: case -0x78:  // sceSifSetDma(desc, count) / sceSifSetDChain
            if (n == 0x78 || n == -0x78) {
                // SIF0's chain armed: its channel reads as running (libkernel looks at D5_CHCR.STR).
                dmac::regs(dmac::kSif0).chcr |= 0x100u;
                if (!m.ports().sif_set_dchain) qilin::rt::fatal("sceSifSetDChain: SIF (part G) is not linked");
                m.ports().sif_set_dchain();
                ret32(c, 0);
                return;
            }
            if (!m.ports().sif_set_dma) qilin::rt::fatal("sceSifSetDma: SIF (part G) is not linked");
            ret32(c, static_cast<int32_t>(m.ports().sif_set_dma(a0, a1)));
            return;
        case 0x79:
            if (!m.ports().sif_set_reg) qilin::rt::fatal("sceSifSetReg: SIF (part G) is not linked");
            m.ports().sif_set_reg(a0, a1);
            ret32(c, 0);
            return;
        case 0x7A:
            if (!m.ports().sif_get_reg) qilin::rt::fatal("sceSifGetReg: SIF (part G) is not linked");
            ret32(c, static_cast<int32_t>(m.ports().sif_get_reg(a0)));
            return;
        case 0x75:  // _print(text): the kernel's debug output
            qilin::rt::log("EE kernel print: %s", m.guest_string(a0));
            return;
        case 0x7B:  // ExecOSD: back to the console's menu: the game ends
            qilin::rt::log("kernel: the game called ExecOSD");
            end_game(s, self, 0);
        case 0x7C:  // Deci2Call: no debugger
            ret32(c, -1);
            return;
        case 0x7E:  // MachineType: a retail console
            ret32(c, 0);
            return;
        case 0x7F:
            ret32(c, static_cast<int32_t>(qilin::rt::ee::kRamSize));
            return;
        case 0x4A:  // SetOsdConfigParam(config)
            g_osd_config = rd32(a0);
            return;
        case 0x4B:  // GetOsdConfigParam(config)
            wr32(a0, g_osd_config);
            return;

        // --- memory and the first thread ---
        case 0x3C: {  // SetupThread(gp, stack, stack_size, args, root)
            const uint32_t size = a2;
            // (A size past RDRAM would wrap the stack's base round: the first thread's stack would be somewhere else.)
            if (size > qilin::rt::ee::kRamSize)
                qilin::rt::fatal("SetupThread(gp %08x, stack %08x, size %08x): a stack larger than RDRAM", a0, a1, size);
            const uint32_t base = a1 == 0xFFFFFFFFu ? qilin::rt::ee::kRamSize - size : a1;
            if (!m.host(base, size))
                qilin::rt::fatal("SetupThread(gp %08x, stack %08x, size %08x): the stack is not in RDRAM or the scratchpad", a0, a1, size);
            g_main_stack = base;
            if (self) {
                const std::lock_guard lk(s.m);
                self->stack = base;
                self->stack_size = size;
                self->gp = a0;
            }
            if (a3) {
                // struct { int argc; char* argv[16]; char payload[256]; }: argc counts the arguments that fit (an
                // argv[i] past them was left unset, and argc said it was there).
                constexpr uint32_t kBlock = 4 + 16 * 4 + 256;
                uint8_t* const block = m.host(a3, kBlock);
                if (!block) qilin::rt::fatal("SetupThread: its argument block at %08x is not in RDRAM", a3);
                const uint32_t most = static_cast<uint32_t>(std::min<size_t>(g_argv.size(), 16));
                uint32_t argc = 0, at = 4 + 16 * 4;  // (offsets in the block)
                for (; argc < most; ++argc) {
                    const std::string& a = g_argv[argc];
                    if (a.size() + 1 > kBlock - at) break;
                    std::memcpy(block + at, a.c_str(), a.size() + 1);
                    wr32(a3 + 4 + argc * 4, a3 + at);
                    at += static_cast<uint32_t>(a.size() + 1);
                }
                wr32(a3, argc);
            }
            ret32(c, static_cast<int32_t>(base + size - kThreadContextBytes));
            return;
        }
        case 0x3D:  // SetupHeap(start, size)
            g_heap_end = static_cast<int32_t>(a1) == -1 ? g_main_stack : a0 + a1;
            ret32(c, static_cast<int32_t>(g_heap_end));
            return;
        case 0x3E:
            ret32(c, static_cast<int32_t>(g_heap_end));
            return;

        // --- threads ---
        case 0x20: {  // CreateThread(param)
            const uint32_t func = rd32(a0 + 4), stack = rd32(a0 + 8), size = rd32(a0 + 12), gp = rd32(a0 + 16);
            const int32_t prio = static_cast<int32_t>(rd32(a0 + 20));
            const uint32_t attr = rd32(a0 + 28), option = rd32(a0 + 32);
            // A priority outside 0-127 is refused, as ChangeThreadPriority refuses it (one past 127 made a thread no
            // other could ever preempt or one that never ran). The kernel keeps a thread's context at the top of its
            // stack: a stack smaller than that, or not in memory, would have it written somewhere else at the start.
            if (prio < 0 || prio > 127) {
                ret32(c, -1);
                return;
            }
            if (size < kThreadContextBytes || !m.host(stack, size))
                qilin::rt::fatal("CreateThread(entry %08x): its stack %08x of %08x bytes is %s", func, stack, size,
                                 size < kThreadContextBytes ? "smaller than the thread's context (0x2a0 bytes)" : "not in RDRAM or the scratchpad");
            const std::lock_guard lk(s.m);
            Thread* t = s.new_thread();
            if (!t) {
                ret32(c, -1);
                return;
            }
            t->entry = func, t->stack = stack, t->stack_size = size, t->gp = gp;
            t->priority = t->init_priority = prio;
            t->attr = attr, t->option = option;
            ret32(c, t->id);
            return;
        }
        case 0x21: {  // DeleteThread(id)
            const std::lock_guard lk(s.m);
            Thread* t = s.thread(static_cast<int32_t>(a0));
            if (!t || t == self || t->state != ThreadState::Dormant) {
                ret32(c, -1);
                return;
            }
            s.free_thread(t);
            ret32(c, static_cast<int32_t>(a0));
            return;
        }
        case 0x22: {  // StartThread(id, arg)
            std::unique_lock lk(s.m);
            Thread* t = s.thread(static_cast<int32_t>(a0));
            if (!t || t->state != ThreadState::Dormant) {
                ret32(c, -1);
                return;
            }
            m.init_cpu(t->cpu, t);
            t->cpu.gpr[4].d[0] = a1;
            t->cpu.gpr[28].d[0] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(t->gp)));
            t->cpu.gpr[29].d[0] = t->stack + t->stack_size - kThreadContextBytes;
            t->priority = t->init_priority;
            t->wakeups = 0;
            s.start(lk, t);
            ret32(c, static_cast<int32_t>(a0));
            s.reschedule(lk, self);
            return;
        }
        case 0x23:    // ExitThread
        case 0x24: {  // ExitDeleteThread
            std::unique_lock lk(s.m);
            if (!self) qilin::rt::fatal("%s outside a thread", syscall_name(n));
            exit_self(lk, s, self, n == 0x24);
        }
        case 0x25: case -0x26: {  // (i)TerminateThread(id)
            std::unique_lock lk(s.m);
            Thread* t = s.thread(static_cast<int32_t>(a0));
            if (!t || t == self || t->state == ThreadState::Dormant || t->state == ThreadState::Free) {
                ret32(c, -1);
                return;
            }
            s.terminate(t);
            ret32(c, static_cast<int32_t>(a0));
            return;
        }
        case 0x29: case -0x2A: {  // (i)ChangeThreadPriority(id, priority)
            std::unique_lock lk(s.m);
            Thread* t = a0 == 0 ? self : s.thread(static_cast<int32_t>(a0));
            if (!t || t->state == ThreadState::Free || static_cast<int32_t>(a1) < 0 || a1 > 127) {
                ret32(c, -1);
                return;
            }
            const int32_t old = t->priority;
            t->priority = static_cast<int32_t>(a1);
            if (t->state == ThreadState::Ready) s.make_ready(t);  // at the back of its new priority
            ret32(c, old);
            s.reschedule(lk, self);
            return;
        }
        case 0x2B: case -0x2C: {  // (i)RotateThreadReadyQueue(priority)
            std::unique_lock lk(s.m);
            const int32_t prio = static_cast<int32_t>(a0);
            ret32(c, prio);
            if (self && self->priority == prio && self->state == ThreadState::Running) {
                s.make_ready(self);  // to the back: the next of the same priority runs
                // A ready self: block() hands the core to the best ready thread (perhaps self again) and waits its turn.
                s.block(lk, self);
                return;
            }
            Thread* first = nullptr;
            for (int id = 1; id < kMaxThreads; ++id) {
                Thread* t = s.thread(id);
                if (t && t->state == ThreadState::Ready && t->priority == prio && (!first || t->seq < first->seq)) first = t;
            }
            if (first) s.make_ready(first);
            return;
        }
        case 0x2D: case -0x2E: {  // (i)ReleaseWaitThread(id)
            std::unique_lock lk(s.m);
            Thread* t = s.thread(static_cast<int32_t>(a0));
            if (!t || (t->state != ThreadState::Wait && t->state != ThreadState::WaitSuspend)) {
                ret32(c, -1);
                return;
            }
            release(s, t, -1);
            ret32(c, static_cast<int32_t>(a0));
            s.reschedule(lk, self);
            return;
        }
        case 0x2F: {  // GetThreadId
            Thread* t = self ? self : s.current();
            ret32(c, t && t != Scheduler::kInterrupt ? t->id : 0);
            return;
        }
        case 0x30: case -0x31: {  // (i)ReferThreadStatus(id, info)
            const std::lock_guard lk(s.m);
            Thread* t = a0 == 0 ? self : s.thread(static_cast<int32_t>(a0));
            if (!t || t->state == ThreadState::Free) {
                ret32(c, -1);
                return;
            }
            const int32_t st = status_word(*t);
            if (a1) {
                const uint32_t words[12] = {static_cast<uint32_t>(st), t->entry, t->stack, t->stack_size, t->gp,
                                            static_cast<uint32_t>(t->init_priority), static_cast<uint32_t>(t->priority), t->attr, t->option,
                                            t->wait == WaitKind::Sleep ? 1u : t->wait == WaitKind::Sema ? 2u : 0u,
                                            static_cast<uint32_t>(t->wait_id), static_cast<uint32_t>(t->wakeups)};
                for (unsigned i = 0; i < 12; ++i) wr32(a1 + i * 4, words[i]);
            }
            ret32(c, st);
            return;
        }
        case 0x32: {  // SleepThread
            std::unique_lock lk(s.m);
            if (!self) qilin::rt::fatal("SleepThread outside a thread");
            if (self->wakeups > 0) {
                --self->wakeups;
                ret32(c, self->id);
                return;
            }
            self->state = ThreadState::Wait;
            self->wait = WaitKind::Sleep;
            self->wait_id = 0;
            self->wait_result = self->id;
            trace::note(trace::Kind::Wait, 0);
            ret32(c, s.block(lk, self));
            trace::note(trace::Kind::Wake, 0);
            return;
        }
        case 0x33: case -0x34: {  // (i)WakeupThread(id)
            std::unique_lock lk(s.m);
            Thread* t = s.thread(static_cast<int32_t>(a0));
            if (!t || t == self || t->state == ThreadState::Dormant || t->state == ThreadState::Free) {
                ret32(c, -1);
                return;
            }
            if ((t->state == ThreadState::Wait || t->state == ThreadState::WaitSuspend) && t->wait == WaitKind::Sleep) release(s, t, t->id);
            else ++t->wakeups;
            ret32(c, static_cast<int32_t>(a0));
            s.reschedule(lk, self);
            return;
        }
        case 0x35: case -0x36: {  // (i)CancelWakeupThread(id)
            const std::lock_guard lk(s.m);
            Thread* t = a0 == 0 ? self : s.thread(static_cast<int32_t>(a0));
            if (!t || t->state == ThreadState::Free) {  // (a deleted thread's slot: not a thread)
                ret32(c, -1);
                return;
            }
            ret32(c, t->wakeups);
            t->wakeups = 0;
            return;
        }
        case 0x37: case -0x38: {  // (i)SuspendThread(id)
            const std::lock_guard lk(s.m);
            Thread* t = s.thread(static_cast<int32_t>(a0));
            if (!t || t == self) {
                ret32(c, -1);
                return;
            }
            if (t->state == ThreadState::Ready) t->state = ThreadState::Suspend;
            else if (t->state == ThreadState::Wait) t->state = ThreadState::WaitSuspend;
            else {
                ret32(c, -1);
                return;
            }
            ret32(c, static_cast<int32_t>(a0));
            return;
        }
        case 0x39: case -0x3A: {  // (i)ResumeThread(id)
            std::unique_lock lk(s.m);
            Thread* t = s.thread(static_cast<int32_t>(a0));
            if (!t) {
                ret32(c, -1);
                return;
            }
            if (t->state == ThreadState::Suspend) s.make_ready(t);
            else if (t->state == ThreadState::WaitSuspend) t->state = ThreadState::Wait;
            else {
                ret32(c, -1);
                return;
            }
            ret32(c, static_cast<int32_t>(a0));
            s.reschedule(lk, self);
            return;
        }

        // --- semaphores ---
        case 0x40: {  // CreateSema(param)
            const int32_t count = static_cast<int32_t>(rd32(a0)), max = static_cast<int32_t>(rd32(a0 + 4)),
                          init = static_cast<int32_t>(rd32(a0 + 8));
            const uint32_t attr = rd32(a0 + 16), option = rd32(a0 + 20);
            const std::lock_guard lk(s.m);
            const int id = s.new_sema();
            if (id < 0) {
                ret32(c, -1);
                return;
            }
            Sema* sm = s.sema(id);
            sm->count = init, sm->max = max, sm->init = init, sm->attr = attr, sm->option = option;
            (void)count;
            ret32(c, id);
            return;
        }
        case 0x41: case -0x49: {  // (i)DeleteSema(id)
            std::unique_lock lk(s.m);
            Sema* sm = s.sema(static_cast<int32_t>(a0));
            if (!sm) {
                ret32(c, -1);
                return;
            }
            while (!sm->waiters.empty()) {
                Thread* t = sm->waiters.front();
                release(s, t, -1);
            }
            sm->used = false;
            ret32(c, static_cast<int32_t>(a0));
            s.reschedule(lk, self);
            return;
        }
        case 0x42: case -0x43: {  // (i)SignalSema(id)
            std::unique_lock lk(s.m);
            Sema* sm = s.sema(static_cast<int32_t>(a0));
            if (!sm) {
                ret32(c, -1);
                return;
            }
            if (!sm->waiters.empty()) {
                release(s, sm->waiters.front(), static_cast<int32_t>(a0));
            } else if (sm->count < sm->max || sm->max <= 0) {
                ++sm->count;
            } else {
                ret32(c, -1);  // already at its maximum
                return;
            }
            ret32(c, static_cast<int32_t>(a0));
            s.reschedule(lk, self);
            return;
        }
        case 0x44: {  // WaitSema(id)
            std::unique_lock lk(s.m);
            Sema* sm = s.sema(static_cast<int32_t>(a0));
            if (!sm) {
                ret32(c, -1);
                return;
            }
            if (sm->count > 0) {
                --sm->count;
                ret32(c, static_cast<int32_t>(a0));
                return;
            }
            if (!self) qilin::rt::fatal("WaitSema(%d) would wait, outside a thread (an interrupt handler?)", static_cast<int32_t>(a0));
            self->state = ThreadState::Wait;
            self->wait = WaitKind::Sema;
            self->wait_id = static_cast<int32_t>(a0);
            sm->waiters.push_back(self);
            trace::note(trace::Kind::Wait, a0);
            ret32(c, s.block(lk, self));
            trace::note(trace::Kind::Wake, a0);
            return;
        }
        case 0x45: case -0x46: {  // (i)PollSema(id)
            const std::lock_guard lk(s.m);
            Sema* sm = s.sema(static_cast<int32_t>(a0));
            if (!sm || sm->count <= 0) {
                ret32(c, -1);
                return;
            }
            --sm->count;
            ret32(c, static_cast<int32_t>(a0));
            return;
        }
        case 0x47: case -0x48: {  // (i)ReferSemaStatus(id, info)
            const std::lock_guard lk(s.m);
            Sema* sm = s.sema(static_cast<int32_t>(a0));
            if (!sm) {
                ret32(c, -1);
                return;
            }
            const uint32_t words[6] = {static_cast<uint32_t>(sm->count), static_cast<uint32_t>(sm->max), static_cast<uint32_t>(sm->init),
                                       static_cast<uint32_t>(sm->waiters.size()), sm->attr, sm->option};
            // (No block given: the status alone. Written at 0 it went over the kernel's own memory there.)
            if (a1)
                for (unsigned i = 0; i < 6; ++i) wr32(a1 + i * 4, words[i]);
            ret32(c, static_cast<int32_t>(a0));
            return;
        }

        default:
            if (n > 0 && n < 256 && g_user_syscall[n]) {
                // A handler the game installed.
                const GuestFn f = m.find(g_user_syscall[n]);
                if (!f)
                    qilin::rt::fatal("EE kernel call 0x%x at %08x: the game installed a handler at %08x for it (SetSyscall), which isn't lifted",
                                     static_cast<unsigned>(n), pc, g_user_syscall[n]);
                const uint64_t ra = c.gpr[31].d[0];
                f(c);
                c.gpr[31].d[0] = ra;
                return;
            }
            qilin::rt::fatal("EE kernel call %d (0x%x, %s) at %08x is not implemented (a0 %08x a1 %08x a2 %08x a3 %08x)", n,
                             static_cast<unsigned>(n < 0 ? -n : n), syscall_name(n), pc, a0, a1, a2, a3);
    }

    // The calls that changed what may interrupt: deliver what is pending now (a thread calling in).
    if (!irq) delivery_point(c);
}

}  // namespace tokyobus::kernel
