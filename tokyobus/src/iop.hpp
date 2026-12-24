// The IOP, provided natively: the IOP's processor is not executed. What the EE sees of it -- the SIF registers and
// DMA (sif.hpp), the SIF command and RPC protocol, and the services behind the RPC server ids its libraries bind
// (fileio, loadfile, the IOP heap, cdvd, padman, mcserv, ...) -- is answered here in C++, so the games' own lifted
// EE libraries (libkernel's sifcmd/sifrpc, libcdvd, libpad, libmc, ...) run unmodified. docs/iop.md has what each
// game uses and the protocols as read from the boot ELFs.
//
// The machine (part I) owns the clock, the EE's memory and the interrupt controller; it calls Iop for
//   - the SIF registers (0x1000F200..) and the SIF syscalls (sceSifSetDma, sceSifDmaStat, sceSifSetDChain,
//     sceSifGetReg, sceSifSetReg),
//   - poll(), often (between guest blocks, and while every guest thread waits): it hands the EE the packets that
//     are due, one per DMAC channel 5 interrupt (Host::sif0_irq),
//   - vsync(), once a frame: padman's report to the EE.
// The sound part (H) registers its modules (register_module) and RPC servers (add_server) here.
//
// Not thread-safe: call it from the guest's context (one guest thread runs at a time), except Pads::set_input.
// Runtime code: no std::format here.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "sif.hpp"

namespace tokyobus::iop {

inline constexpr uint32_t kIopRamSize = 2u << 20;
inline constexpr uint32_t kIopCmdBuffer = 0x0001F000;    // where the EE sends its packets (SMCOM)
inline constexpr uint32_t kIopServerArea = 0x00020000;   // RPC server records and their receive buffers
inline constexpr uint32_t kIopServerAreaEnd = 0x00100000;
inline constexpr uint32_t kIopHeapBase = 0x00100000;     // sceSifAllocIopHeap
inline constexpr uint32_t kIopHeapEnd = 0x001F0000;

inline constexpr uint64_t kEeHz = 294'912'000;

enum class Game { kTbg1, kTbg2 };

struct Config {
    Game game = Game::kTbg1;
    std::filesystem::path disc;          // the ISO image (empty: no disc; any read is fatal)
    std::filesystem::path memory_cards;  // the save folder: one subfolder per card (card0 in port 1)
    bool instant_cd = false;             // reads complete at once instead of at the drive's speed
    uint64_t reboot_cycles = kEeHz / 1000;  // how long an IOP reboot takes (EE cycles)
    // The console's clock, in minutes from UTC (settings' [console] time_zone; 540: Japan, as these games' consoles
    // keep it): sceCdReadClock's time and the memory cards' file dates.
    int time_zone = 540;
    // The host's part of the answers (disc reads, saves made durable: HostTask) on the IOP's host thread while the
    // guest runs on, each answer delivered at its time or, if the host is slower than the drive, when its work is done
    // (TOKYOBUS_IOP_HOST_THREAD=0: false, the work done inside the call on the guest's thread, as before).
    bool host_thread = true;
    // An answer whose time has come waits for its host work there and then (TOKYOBUS_IOP_HOST_WAIT=1, and the tests):
    // every answer at its own time, whatever the host's speed.
    bool host_wait = false;
};

// `t` (seconds since 1970, UTC) as the console's clock shows it, `zone_minutes` from UTC. False if the host can't say.
bool console_time(std::time_t t, int zone_minutes, std::tm& out);

// What the machine gives the IOP side.
struct Host {
    uint8_t* ee_ram = nullptr;                    // the EE's 32 MiB
    void (*sif0_irq)(void* user) = nullptr;       // latch the DMAC channel 5 interrupt (only latch: called from syscalls)
    uint64_t (*now)(void* user) = nullptr;        // the EE's clock (cycles)
    void* user = nullptr;
};

class Iop;

// One RPC call to a native server.
struct RpcCall {
    Iop& iop;
    uint32_t server = 0;
    uint32_t fn = 0;
    std::span<const uint8_t> send;  // what the EE sent (in IOP memory: the server's buffer)
    std::vector<uint8_t> recv;      // what goes back to the EE's receive buffer (its size, zeroed)
    uint64_t delay = 0;             // EE cycles until the answer is delivered
    bool reply = true;              // false: no end packet, the call stays pending on the EE
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> ee_writes;  // EE memory written with the answer, before recv
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> iop_writes;  // IOP memory written at the same completion
    std::shared_ptr<HostTask> task;  // the host's part (ee_write_host, iop_write_host, host_then), if any

    uint32_t arg(uint32_t offset) const;               // a word of `send` (fatal past its end)
    std::string str(uint32_t offset, uint32_t max) const;  // a NUL-terminated string in `send`
    void ret(uint32_t offset, uint32_t value);         // a word of `recv` (fatal past its end)
    void ee_write(uint32_t ee_address, std::span<const uint8_t> bytes);
    void ee_write32(uint32_t ee_address, uint32_t value);
    // `size` bytes the host reads (a disc's sectors): `read` fills them on the IOP's host thread (false: the program
    // stops with `failure`, on the guest's thread), and they are written to EE memory at `ee_address` (IOP memory at
    // `iop_address`) in this place among the answer's writes. `read` touches only what it captures, never the Iop.
    void ee_write_host(uint32_t ee_address, uint32_t size, std::function<bool(std::span<uint8_t>)> read,
                       std::string failure);
    void iop_write_host(uint32_t iop_address, uint32_t size, std::function<bool(std::span<uint8_t>)> read,
                        std::string failure);
    // `work` on the host thread after the reads (a save made durable; false: it failed; EE memory it writes goes in
    // HostTask::late_writes), then `after` on the guest's thread as the answer is delivered, with its receive buffer
    // and work's result. One per call.
    void host_then(std::function<bool(HostTask&)> work, std::function<void(std::span<uint8_t> recv, bool ok)> after);
    HostTask& host_task();  // made at first use
};
using RpcHandler = std::function<void(RpcCall&)>;

struct IopServer {
    uint32_t id = 0;
    uint32_t buffer_size = 0x1000;  // the most the EE may send in one call
    RpcHandler handler;
    const char* module = "";        // for messages
};

using ModuleStart = std::function<void(Iop&, std::string_view args)>;

class Cdvd;
class FileIo;
class Pads;
class MemoryCards;
class LgDev;

class Iop {
public:
    Iop(Config config, Host host);
    ~Iop();
    Iop(const Iop&) = delete;
    Iop& operator=(const Iop&) = delete;

    // ---- The machine's side of the SIF ----
    uint32_t sif_reg_read(uint32_t address);
    void sif_reg_write(uint32_t address, uint32_t value);
    uint32_t sif_get_reg(uint32_t reg);
    void sif_set_reg(uint32_t reg, uint32_t value);
    // sceSifSetDma: `count` sceSifDmaData at EE address `list`. Done at once: returns the transfer id.
    int32_t sif_set_dma(uint32_t list, uint32_t count);
    int32_t sif_dma_stat(int32_t id) const;  // < 0: finished (always: transfers are immediate)
    void sif_set_dchain();                   // the EE's channel 5 chain is (re)armed
    // Deliver what is due: timed IOP events, and at most one packet (if the channel is armed).
    void poll();
    // When the next queued thing becomes due (EE cycles), if anything is queued.
    std::optional<uint64_t> next_due() const;
    void vsync();

    // ---- Services ----
    void add_server(IopServer server);
    void remove_server(uint32_t id);
    bool has_server(uint32_t id) const;
    // Direct calls, as the EE would make them (tests, and the parts' own use): no SIF, no delay.
    void rpc_call(uint32_t id, uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> recv);

    // A module the games may load: `name` as the file is called (PADMAN.IRX -> "PADMAN"), `iopmod` as its
    // .iopmod section calls itself (for sceSifLoadModuleBuffer). A null `start` is a known module with no service.
    void register_module(std::string name, std::string iopmod, ModuleStart start);
    // sceSifLoadModule by path ("cdrom0:\MODULES\PADMAN.IRX;1"): the module's id. Unknown modules are fatal.
    int load_module(std::string_view path, std::string_view args);
    int load_module_buffer(uint32_t iop_address, std::string_view args);
    bool module_loaded(std::string_view name) const;
    void add_reset_hook(std::function<void()> hook);
    // Every host task handed to the host thread so far done (their answers may still wait for their time).
    void wait_host_idle();
    // Host tasks not yet done.
    size_t host_tasks_pending() const;
    // Until every host task handed over so far is done (a save being made durable: the process is about to end, which
    // would cut it off), at most `limit`; tasks handed over meanwhile aren't waited for. False if they weren't all done.
    bool wait_host_done(std::chrono::milliseconds limit);

    // ---- Memory ----
    uint8_t* ram() { return ram_.get(); }
    static bool iop_range(uint32_t address, uint32_t size);
    uint8_t* iop_ptr(uint32_t address, uint32_t size);  // fatal outside the IOP's 2 MiB
    // An EE address's RDRAM offset: kuseg's uncached mirrors 0x2/0x3 (the kernel's TLB) the low 28 bits, kseg0/1 29.
    static uint32_t ee_physical(uint32_t address);
    static bool ee_range(uint32_t address, uint32_t size);
    static bool ee_overlap(uint32_t address, uint32_t size, uint32_t other, uint32_t other_size);
    uint8_t* ee_ptr(uint32_t address, uint32_t size);   // fatal outside the EE's RDRAM
    uint32_t heap_alloc(uint32_t size);                 // 0 when full
    int32_t heap_free(uint32_t address);

    // ---- For services that talk to the EE outside an RPC answer (docs/iop.md, "For the sound part") ----
    // EE memory written by the IOP at once (as if its SIF0 DMA had already landed): status blocks the EE polls.
    // Call from the guest's context (a handler, a timed action, vsync), not from another thread.
    void ee_write_now(uint32_t ee_address, std::span<const uint8_t> bytes);
    void ee_write32_now(uint32_t ee_address, uint32_t value);
    // From another thread (the sound mixer's timers): EE memory written at the next poll() (or vsync()), in the order
    // given, as the IOP's DMA would land between the EE's instructions. Thread-safe.
    void ee_write_async(uint32_t ee_address, std::span<const uint8_t> bytes);
    // IOP memory from another thread, without racing a SIF DMA into it (sif_set_dma copies under the same lock).
    void iop_read_async(uint32_t iop_address, std::span<uint8_t> bytes);
    void iop_write_async(uint32_t iop_address, std::span<const uint8_t> bytes);
    // EE memory written later, in order with the RPC answers (a write queued after a delayed answer waits for it).
    void ee_write_later(uint32_t ee_address, std::span<const uint8_t> bytes, uint64_t delay_cycles);
    // A SIF command packet to the EE (to a handler its libraries registered with sceSifAddCmdHandler): `payload`
    // follows the 16-byte header (at most 0x60 bytes), `writes` land in EE memory before it, `opt` is the header's
    // word 3. Queued in order with the RPC answers, one packet per channel 5 interrupt. `task`: a call's host work
    // whose fills are among `writes` (an RPC's ee_writes moved here whole, RpcCall::task with them): it is handed to
    // the host thread and the packet waits for it.
    void send_command(uint32_t cid, std::span<const uint8_t> payload, uint32_t opt = 0,
                      std::vector<std::pair<uint32_t, std::vector<uint8_t>>> writes = {}, uint64_t delay_cycles = 0,
                      std::shared_ptr<HostTask> task = {});
    // Told of every SIF DMA (sceSifSetDma) that lands in [iop_begin, iop_end): the data is already in IOP memory
    // (iop_ptr) when `on_dma(iop_address, size)` runs. One watch per range owner; dropped at a reboot.
    using DmaWatch = std::function<void(uint32_t iop_address, uint32_t size)>;
    void watch_dma(uint32_t iop_begin, uint32_t iop_end, DmaWatch on_dma);
    void unwatch_dma(uint32_t iop_begin);

    uint64_t now() const;
    const Config& config() const { return config_; }
    Cdvd& cdvd() { return *cdvd_; }
    FileIo& fileio() { return *fileio_; }
    Pads& pads() { return *pads_; }
    MemoryCards& memory_cards() { return *memcards_; }
    LgDev& lgdev() { return *lgdev_; }

    // ---- Introspection (tests) ----
    const SifState& sif() const { return sif_; }

private:
    struct Server {
        IopServer server;
        uint32_t record = 0, buff = 0, cbuff = 0;
    };
    struct Module {
        std::string iopmod;
        ModuleStart start;
    };
    struct HeapBlock {
        uint32_t address, size;
        bool used;
    };

    // The IOPRP image the IOP was last rebooted with ("IOPRP213"; empty: the ROM's own modules). Its LOADFILE's version
    // is what loadfile's version call (fn 0xFF) answers.
    std::string ioprp_;

    void handle_packet(const uint8_t* packet);
    void rpc_end(const uint8_t* request, uint32_t cid, uint32_t client, const Server* server, SifReply reply);
    void reset(std::string_view args);
    void boot_services();
    uint32_t server_alloc(uint32_t size);
    void queue(SifReply reply);
    void service_actions();
    void install_loadfile();
    void install_iopheap();
    int start_module(const std::string& name, std::string_view args);

    Config config_;
    Host host_;
    std::unique_ptr<uint8_t[]> ram_;
    SifState sif_;
    std::map<uint32_t, Server> servers_;     // by id
    std::map<uint32_t, uint32_t> records_;   // server record address -> id
    uint32_t server_top_ = kIopServerArea;
    std::map<std::string, Module, std::less<>> known_modules_;
    std::vector<std::string> loaded_;
    int next_module_id_ = 32;
    std::vector<HeapBlock> heap_;
    std::vector<std::function<void()>> reset_hooks_;
    struct Timed {
        uint64_t due;
        std::function<void()> action;
    };
    std::vector<Timed> timed_;
    struct Watch {
        uint32_t begin, end;
        DmaWatch on_dma;
    };
    std::vector<Watch> watches_;
    void apply_async_writes();
    std::mutex async_lock_;   // async_writes_
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> async_writes_;
    std::mutex memory_lock_;  // IOP memory against SIF DMA, for the *_async readers

    // The host thread (Config::host_thread): its tasks in the order given.
    void submit(const std::shared_ptr<HostTask>& task);
    void host_main();
    void land(SifReply& reply);  // a done task's bytes into the answer, its `after` run
    std::thread host_thread_;
    mutable std::mutex host_lock_;
    std::condition_variable host_cv_, host_idle_cv_;
    std::deque<std::shared_ptr<HostTask>> host_queue_;
    size_t host_busy_ = 0;  // queued or running
    uint64_t host_submitted_ = 0, host_finished_ = 0;  // handed to the host thread, and run by it
    bool host_stop_ = false;

    std::unique_ptr<Cdvd> cdvd_;
    std::unique_ptr<FileIo> fileio_;
    std::unique_ptr<Pads> pads_;
    std::unique_ptr<MemoryCards> memcards_;
    std::unique_ptr<LgDev> lgdev_;
};

// "cdrom0:\MODULES\PADMAN.IRX;1" -> "PADMAN"
std::string module_name_of(std::string_view path);

// TOKYOBUS_IOP_TIMES=1 (a development aid, docs/machine.md): how long the IOP's work holds the thread it runs on.
// Every RPC handler is timed on the guest's thread; one of 1 ms or more is logged as it happens, and the report (in
// the log at the end) gives each server function's calls, total and longest time. `kind` names other waits (the
// guest's SIF calls and the clock thread's polls waiting for the IOP's lock, the host worker's reads and saves).
bool host_times_on();
void host_times_note(const char* kind, uint32_t server, uint32_t fn, int64_t host_ns);
void host_times_report();

}  // namespace tokyobus::iop
