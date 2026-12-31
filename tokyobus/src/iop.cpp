// The native IOP: the SIF command/RPC protocol, the server registry, the module loader (loadfile), the IOP heap,
// reboots (iop.hpp, docs/iop.md).
#include "iop.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <system_error>
#include <tuple>

#include "cdvd.hpp"
#include "disc_wait.hpp"
#include "fileio.hpp"
#include "iop_lgdev.hpp"
#include "memcard.hpp"
#include "pad.hpp"
#include "qilin/host/writes_under_way.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus::iop {

namespace rt = qilin::rt;

// ---- RpcCall ----

uint32_t RpcCall::arg(uint32_t offset) const {
    if (offset + 4 > send.size())
        rt::fatal("IOP: RPC server 0x%08x function 0x%x read its argument at +0x%x past the %zu bytes sent", server, fn,
                  offset, send.size());
    return rd32(send.data() + offset);
}

std::string RpcCall::str(uint32_t offset, uint32_t max) const {
    std::string s;
    for (uint32_t i = 0; i < max && offset + i < send.size(); ++i) {
        const char c = static_cast<char>(send[offset + i]);
        if (c == 0) break;
        s.push_back(c);
    }
    return s;
}

void RpcCall::ret(uint32_t offset, uint32_t value) {
    if (offset + 4 > recv.size())
        rt::fatal("IOP: RPC server 0x%08x function 0x%x answered at +0x%x past the EE's %zu-byte receive buffer", server,
                  fn, offset, recv.size());
    wr32(recv.data() + offset, value);
}

void RpcCall::ee_write(uint32_t ee_address, std::span<const uint8_t> bytes) {
    iop.ee_ptr(ee_address, static_cast<uint32_t>(bytes.size()));  // checks the range now, not at delivery
    ee_writes.emplace_back(ee_address, std::vector<uint8_t>(bytes.begin(), bytes.end()));
}

void RpcCall::ee_write32(uint32_t ee_address, uint32_t value) {
    uint8_t b[4];
    wr32(b, value);
    ee_write(ee_address, b);
}

HostTask& RpcCall::host_task() {
    if (!task) {
        task = std::make_shared<HostTask>();
        task->server = server;
        task->fn = fn;
    }
    return *task;
}

void RpcCall::ee_write_host(uint32_t ee_address, uint32_t size, std::function<bool(std::span<uint8_t>)> read,
                            std::string failure) {
    iop.ee_ptr(ee_address, size);  // checks the range now, not at delivery
    host_task().fills.push_back({false, ee_writes.size(), size, std::move(read), std::move(failure), {}});
    ee_writes.emplace_back(ee_address, std::vector<uint8_t>());  // (its bytes come with the task)
}

void RpcCall::iop_write_host(uint32_t iop_address, uint32_t size, std::function<bool(std::span<uint8_t>)> read,
                             std::string failure) {
    iop.iop_ptr(iop_address, size);
    host_task().fills.push_back({true, iop_writes.size(), size, std::move(read), std::move(failure), {}});
    iop_writes.emplace_back(iop_address, std::vector<uint8_t>());
}

void RpcCall::host_then(std::function<bool(HostTask&)> work, std::function<void(std::span<uint8_t> recv, bool ok)> after) {
    HostTask& t = host_task();
    if (t.work || t.after) rt::fatal("IOP: RPC server 0x%08x function 0x%x gave the host two pieces of work", server, fn);
    t.work = std::move(work);
    t.after = std::move(after);
}

// ---- The console's clock ----

bool console_time(std::time_t t, int zone_minutes, std::tm& out) {
    const std::time_t local = t + static_cast<std::time_t>(zone_minutes) * 60;
    out = {};
#if defined(_WIN32)
    return gmtime_s(&out, &local) == 0;
#else
    return gmtime_r(&local, &out) != nullptr;
#endif
}

// ---- Names ----

std::string module_name_of(std::string_view path) {
    const size_t colon = path.find(':');
    if (colon != std::string_view::npos) path.remove_prefix(colon + 1);
    const size_t slash = path.find_last_of("\\/");
    if (slash != std::string_view::npos) path.remove_prefix(slash + 1);
    const size_t semi = path.find(';');
    if (semi != std::string_view::npos) path = path.substr(0, semi);
    const size_t dot = path.rfind('.');
    if (dot != std::string_view::npos) path = path.substr(0, dot);
    std::string s(path);
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// The sound part's modules (H): known to belong there, so an unregistered one says so.
static bool is_sound_module(std::string_view n) {
    static constexpr std::string_view kSound[] = {"LIBSD", "SDRDRV", "MODHSYN", "MODMIDI", "MODMSIN", "MODSEIN",
                                                  "MODSESQ", "MODSSYN", "MODMONO", "MODDELAY", "SDHD", "LIBSND",
                                                  "LIBSND2", "LIBSTM", "LIBPCM", "SSD", "CDVDSTM"};
    return std::ranges::find(kSound, n) != std::end(kSound);
}

// ---- Construction ----

Iop::Iop(Config config, Host host) : config_(std::move(config)), host_(host), ram_(new uint8_t[kIopRamSize]()) {
    if (!host_.ee_ram || !host_.now) rt::fatal("IOP: the machine gave no EE memory or clock");
    cdvd_ = std::make_unique<Cdvd>(*this);
    fileio_ = std::make_unique<FileIo>(*this);
    pads_ = std::make_unique<Pads>(*this);
    memcards_ = std::make_unique<MemoryCards>(*this);
    lgdev_ = std::make_unique<LgDev>(*this);

    // The modules the two games load (docs/iop.md). Sound modules are the sound part's: it registers them itself.
    register_module("SIO2MAN", "sio2man", nullptr);
    register_module("PADMAN", "padman", [](Iop& iop, std::string_view) { iop.pads().install(); });
    register_module("MCMAN", "mcman", nullptr);
    register_module("MCSERV", "mcserv", [](Iop& iop, std::string_view) { iop.memory_cards().install_mcserv(); });
    register_module("MCXMAN", "mcxman", nullptr);
    register_module("MCXSERV", "mcxserv", [](Iop& iop, std::string_view) { iop.memory_cards().install_mcxserv(); });
    register_module("USBD", "USB_driver", nullptr);  // the USB stack: no RPC of its own
    register_module("LGDEV", "LgDev_tb_rb_Driver", [](Iop& iop, std::string_view) { iop.lgdev().install(); });

    sif_.smcom = kIopCmdBuffer;
    sif_.smflg = kSmflgSifInit | kSmflgCmdInit | kSmflgBootEnd;  // the IOP booted before the game's ELF ran
    heap_.push_back({kIopHeapBase, kIopHeapEnd - kIopHeapBase, false});
    boot_services();
}

Iop::~Iop() {
    {
        const std::lock_guard lock(host_lock_);
        host_stop_ = true;
        host_cv_.notify_all();
    }
    if (host_thread_.joinable()) host_thread_.join();  // (a save in progress finishes: the card stays whole)
}

uint64_t Iop::now() const { return host_.now(host_.user); }

void Iop::boot_services() {
    // What the IOP's ROM (and the IOPRP image) starts by itself: sifcmd/sifrpc, loadfile, fileio, the heap, cdvdfsv.
    install_loadfile();
    install_iopheap();
    fileio_->install();
    cdvd_->install();
}

// ---- Memory ----

bool Iop::iop_range(uint32_t address, uint32_t size) {
    const uint32_t a = address & 0x1FFFFF;  // the IOP's RAM mirrors through its kseg0/kseg1 windows
    return (address & 0x1FFFFFFF) < kIopRamSize * 4 && a + uint64_t{size} <= kIopRamSize;
}

uint8_t* Iop::iop_ptr(uint32_t address, uint32_t size) {
    if (!iop_range(address, size))
        rt::fatal("IOP: access to IOP memory 0x%08x (+%u bytes) outside its 2 MiB", address, size);
    return ram_.get() + (address & 0x1FFFFF);
}

uint32_t Iop::ee_physical(uint32_t address) {
    const uint32_t seg = address >> 28;
    // (0x3's addresses were masked with 0x1FFFFFFF too: 0x30100000, uncached accelerated RAM, read as 0x10100000 and
    // refused as outside RDRAM.)
    return address & (seg == 0x2 || seg == 0x3 ? 0x0FFFFFFFu : 0x1FFFFFFFu);
}

bool Iop::ee_range(uint32_t address, uint32_t size) {
    return ee_physical(address) + uint64_t{size} <= (32u << 20);
}

bool Iop::ee_overlap(uint32_t address, uint32_t size, uint32_t other, uint32_t other_size) {
    const uint64_t start = ee_physical(address), other_start = ee_physical(other);
    return size && other_size && start < other_start + other_size && other_start < start + size;
}

uint8_t* Iop::ee_ptr(uint32_t address, uint32_t size) {
    if (!ee_range(address, size))
        rt::fatal("IOP: transfer to EE address 0x%08x (+%u bytes) outside its 32 MiB", address, size);
    return host_.ee_ram + ee_physical(address);
}

uint32_t Iop::heap_alloc(uint32_t size) {
    if (size > kIopHeapEnd - kIopHeapBase) return 0;
    size = (size + 63) & ~63u;
    if (size == 0) size = 64;
    for (size_t i = 0; i < heap_.size(); ++i) {
        HeapBlock& b = heap_[i];
        if (b.used || b.size < size) continue;
        const uint32_t address = b.address;
        if (b.size > size) heap_.insert(heap_.begin() + static_cast<std::ptrdiff_t>(i) + 1,
                                        {address + size, b.size - size, false});
        heap_[i].size = size;
        heap_[i].used = true;
        return address;
    }
    return 0;
}

int32_t Iop::heap_free(uint32_t address) {
    for (size_t i = 0; i < heap_.size(); ++i) {
        if (heap_[i].address != address || !heap_[i].used) continue;
        heap_[i].used = false;
        if (i + 1 < heap_.size() && !heap_[i + 1].used) {
            heap_[i].size += heap_[i + 1].size;
            heap_.erase(heap_.begin() + static_cast<std::ptrdiff_t>(i) + 1);
        }
        if (i > 0 && !heap_[i - 1].used) {
            heap_[i - 1].size += heap_[i].size;
            heap_.erase(heap_.begin() + static_cast<std::ptrdiff_t>(i));
        }
        return 0;
    }
    return -1;
}

uint32_t Iop::server_alloc(uint32_t size) {
    const uint32_t a = server_top_;
    server_top_ += (size + 63) & ~63u;
    if (server_top_ > kIopServerAreaEnd) rt::fatal("IOP: the RPC servers' buffers outgrew their area");
    return a;
}

// ---- Registers and syscalls ----

uint32_t Iop::sif_reg_read(uint32_t address) {
    switch (address) {
    case kSifRegMscom: return sif_.mscom;
    case kSifRegSmcom: return sif_.smcom;
    case kSifRegMsflg: return sif_.msflg;
    case kSifRegSmflg: service_actions(); return sif_.smflg;
    case kSifRegCtrl: return sif_.ctrl;
    case kSifRegBd6: return sif_.bd6;
    default: rt::fatal("IOP: read of unknown SIF register 0x%08x", address);
    }
}

void Iop::sif_reg_write(uint32_t address, uint32_t value) {
    switch (address) {
    case kSifRegMscom: sif_.mscom = value; return;
    case kSifRegSmcom: return;  // the IOP's register: the EE can't change it
    case kSifRegMsflg: sif_.msflg |= value; return;
    case kSifRegSmflg: sif_.smflg &= ~value; return;  // the EE acknowledges by writing ones
    case kSifRegCtrl: sif_.ctrl = value; return;
    case kSifRegBd6: sif_.bd6 = value; return;
    default: rt::fatal("IOP: write of 0x%08x to unknown SIF register 0x%08x", value, address);
    }
}

uint32_t Iop::sif_get_reg(uint32_t reg) {
    if (reg & kRegSoftware) {
        if ((reg & 0x7FFFFFFF) >= sif_.sreg.size()) rt::fatal("IOP: sceSifGetReg(0x%08x): no such software register", reg);
        return sif_.sreg[reg & 0x7FFFFFFF];
    }
    switch (reg) {
    case kRegMscom: return sif_reg_read(kSifRegMscom);
    case kRegSmcom: return sif_reg_read(kSifRegSmcom);
    case kRegMsflg: return sif_reg_read(kSifRegMsflg);
    case kRegSmflg: return sif_reg_read(kSifRegSmflg);
    default: rt::fatal("IOP: sceSifGetReg(%u): unknown register", reg);
    }
}

void Iop::sif_set_reg(uint32_t reg, uint32_t value) {
    if (reg & kRegSoftware) {
        if ((reg & 0x7FFFFFFF) >= sif_.sreg.size()) rt::fatal("IOP: sceSifSetReg(0x%08x): no such software register", reg);
        sif_.sreg[reg & 0x7FFFFFFF] = value;
        return;
    }
    switch (reg) {
    case kRegMscom: sif_reg_write(kSifRegMscom, value); return;
    case kRegMsflg: sif_reg_write(kSifRegMsflg, value); return;
    case kRegSmflg: sif_reg_write(kSifRegSmflg, value); return;
    default: rt::fatal("IOP: sceSifSetReg(%u, 0x%08x): unknown register", reg, value);
    }
}

// TOKYOBUS_TRACE_RPC=1 (a development aid): every SIF transfer from the EE and RPC call in the log.
static bool trace_rpc() {
    static const bool on = [] {
        const char* e = std::getenv("TOKYOBUS_TRACE_RPC");
        return e && *e && *e != '0';
    }();
    return on;
}

// ---- TOKYOBUS_IOP_TIMES ----

bool host_times_on() {
    static const bool on = [] {
        const char* e = std::getenv("TOKYOBUS_IOP_TIMES");
        return e && *e && *e != '0';
    }();
    return on;
}

namespace {
struct HostTime {
    uint64_t calls = 0, over_ms = 0;
    int64_t total_ns = 0, max_ns = 0;
};
std::mutex g_times_lock;
std::map<std::tuple<std::string, uint32_t, uint32_t>, HostTime>& host_times() {
    static std::map<std::tuple<std::string, uint32_t, uint32_t>, HostTime> times;
    return times;
}
}  // namespace

void host_times_note(const char* kind, uint32_t server, uint32_t fn, int64_t host_ns) {
    if (!host_times_on()) return;
    try {  // (on the host thread after a task: a count that can't be stored is dropped, not the program)
        const std::lock_guard lock(g_times_lock);
        HostTime& t = host_times()[{kind, server, fn}];
        ++t.calls;
        t.total_ns += host_ns;
        t.max_ns = std::max(t.max_ns, host_ns);
        if (host_ns >= 1'000'000) ++t.over_ms;
    } catch (const std::exception&) {
        return;
    }
    if (host_ns >= 1'000'000)
        rt::log("iop times: %s server %08x fn %x: %.2f ms", kind, server, fn, static_cast<double>(host_ns) / 1e6);
}

void host_times_report() {
    if (!host_times_on()) return;
    const std::lock_guard lock(g_times_lock);
    rt::log("iop times: %zu kinds of work (calls, of them 1 ms or more, total ms, longest ms):", host_times().size());
    for (const auto& [key, t] : host_times())
        rt::log("iop times:   %-14s %08x fn %-5x %7llu %5llu %9.2f %8.2f", std::get<0>(key).c_str(), std::get<1>(key),
                std::get<2>(key), static_cast<unsigned long long>(t.calls), static_cast<unsigned long long>(t.over_ms),
                static_cast<double>(t.total_ns) / 1e6, static_cast<double>(t.max_ns) / 1e6);
}

int32_t Iop::sif_set_dma(uint32_t list, uint32_t count) {
    if (count == 0 || count > 32) rt::fatal("IOP: sceSifSetDma with %u transfers", count);
    const uint8_t* l = ee_ptr(list, count * 16);
    for (uint32_t i = 0; i < count; ++i) {
        const SifDmaTransfer t{rd32(l + i * 16), rd32(l + i * 16 + 4), rd32(l + i * 16 + 8), rd32(l + i * 16 + 12)};
        if (t.size == 0) continue;
        if (trace_rpc()) rt::log("sif: dma %u bytes from EE %08x to IOP %08x (attr %x)", t.size, t.data, t.addr, t.attr);
        {
            std::lock_guard lock(memory_lock_);
            std::memcpy(iop_ptr(t.addr, t.size), ee_ptr(t.data, t.size), t.size);
        }
        const uint32_t at = t.addr & 0x1FFFFF;
        // Callbacks can change the subscription list. Use the observers subscribed for this transfer.
        std::vector<DmaWatch> observers;
        for (const Watch& watch : watches_)
            if (at < watch.end && at + t.size > watch.begin) observers.push_back(watch.on_dma);
        for (const auto& observer : observers) observer(at, t.size);
        if (at == kIopCmdBuffer) {
            if (t.size < 16 || t.size > kMaxPacket) rt::fatal("IOP: SIF command packet of %u bytes", t.size);
            uint8_t packet[kMaxPacket] = {};
            std::memcpy(packet, iop_ptr(t.addr, t.size), t.size);
            handle_packet(packet);
        }
    }
    const int32_t id = sif_.next_dma_id;
    sif_.next_dma_id = sif_.next_dma_id == 0x7FFFFFFF ? 1 : sif_.next_dma_id + 1;
    return id;
}

int32_t Iop::sif_dma_stat(int32_t) const { return -1; }

void Iop::sif_set_dchain() { sif_.sif0_armed = true; }

// ---- Delivery ----

static void put_header(SifReply& r, uint32_t size, uint32_t cid);

void Iop::queue(SifReply reply) { sif_.replies.push_back(std::move(reply)); }

void Iop::service_actions() {
    if (timed_.empty()) return;
    const uint64_t t = now();
    for (size_t i = 0; i < timed_.size();) {
        if (timed_[i].due <= t) {
            auto action = std::move(timed_[i].action);
            timed_.erase(timed_.begin() + static_cast<std::ptrdiff_t>(i));
            action();
        } else {
            ++i;
        }
    }
}

void Iop::poll() {
    apply_async_writes();
    service_actions();
    const uint64_t t = now();
    while (!sif_.replies.empty() && sif_.replies.front().due <= t) {
        SifReply& r = sif_.replies.front();
        if (r.task) {
            // Its time has come: delivered once the host's part is done (later in the guest's time if the host is
            // slower than the drive; at once with host_wait, which waits for it here).
            if (!r.task->done.load(std::memory_order_acquire)) {
                if (!config_.host_wait) return;
                std::unique_lock lock(host_lock_);
                host_idle_cv_.wait(lock, [&] { return r.task->done.load(std::memory_order_acquire); });
            }
            // (The game was ended while the disc couldn't be read: that answer never comes. Told of it, a sound module
            // stopped the closing game with an error.)
            if (disc_wait().gave_up()) return;
            land(r);
        }
        if (r.size != 0 && (!sif_.sif0_armed || sif_.ee_rx == 0)) return;
        for (const auto& [address, bytes] : r.iop_writes) iop_write_async(address, bytes);
        for (const auto& [address, bytes] : r.writes)
            std::memcpy(ee_ptr(address, static_cast<uint32_t>(bytes.size())), bytes.data(), bytes.size());
        const bool packet = r.size != 0;
        if (packet) {
            std::memcpy(ee_ptr(sif_.ee_rx, r.size), r.packet.data(), r.size);
            sif_.sif0_armed = false;
        }
        sif_.replies.pop_front();
        if (packet) {
            if (host_.sif0_irq) host_.sif0_irq(host_.user);
            return;  // one packet per interrupt: the EE's handler re-arms the channel
        }
    }
}

std::optional<uint64_t> Iop::next_due() const {
    std::optional<uint64_t> due;
    if (!sif_.replies.empty()) {
        const SifReply& r = sif_.replies.front();
        due = r.due;
        // Due, its host work not done: asked again in half a millisecond (not "overdue", which would have a running
        // guest thread lend it the clock thread at once).
        if (r.task && !config_.host_wait && (!r.task->done.load(std::memory_order_acquire) || disc_wait().gave_up()))
            due = std::max(r.due, now() + kEeHz / 2000);
    }
    for (const Timed& t : timed_)
        if (!due || t.due < *due) due = t.due;
    return due;
}

void Iop::vsync() {
    apply_async_writes();
    pads_->vsync();
    lgdev_->vsync();
}

// ---- Talking to the EE outside an RPC answer ----

void Iop::ee_write_now(uint32_t ee_address, std::span<const uint8_t> bytes) {
    std::memcpy(ee_ptr(ee_address, static_cast<uint32_t>(bytes.size())), bytes.data(), bytes.size());
}

void Iop::ee_write32_now(uint32_t ee_address, uint32_t value) {
    uint8_t b[4];
    wr32(b, value);
    ee_write_now(ee_address, b);
}

void Iop::ee_write_async(uint32_t ee_address, std::span<const uint8_t> bytes) {
    ee_ptr(ee_address, static_cast<uint32_t>(bytes.size()));  // checks the range now
    std::lock_guard lock(async_lock_);
    async_writes_.emplace_back(ee_address, std::vector<uint8_t>(bytes.begin(), bytes.end()));
}

void Iop::apply_async_writes() {
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> writes;
    {
        std::lock_guard lock(async_lock_);
        if (async_writes_.empty()) return;
        writes.swap(async_writes_);
    }
    for (const auto& [address, bytes] : writes) ee_write_now(address, bytes);
}

void Iop::iop_read_async(uint32_t iop_address, std::span<uint8_t> bytes) {
    const uint8_t* p = iop_ptr(iop_address, static_cast<uint32_t>(bytes.size()));
    std::lock_guard lock(memory_lock_);
    if (!bytes.empty()) std::memcpy(bytes.data(), p, bytes.size());
}

void Iop::iop_write_async(uint32_t iop_address, std::span<const uint8_t> bytes) {
    uint8_t* p = iop_ptr(iop_address, static_cast<uint32_t>(bytes.size()));
    std::lock_guard lock(memory_lock_);
    if (!bytes.empty()) std::memcpy(p, bytes.data(), bytes.size());
}

void Iop::ee_write_later(uint32_t ee_address, std::span<const uint8_t> bytes, uint64_t delay_cycles) {
    ee_ptr(ee_address, static_cast<uint32_t>(bytes.size()));
    SifReply r;
    r.writes.emplace_back(ee_address, std::vector<uint8_t>(bytes.begin(), bytes.end()));
    r.due = now() + delay_cycles;
    if (!sif_.replies.empty()) r.due = std::max(r.due, sif_.replies.back().due);
    queue(std::move(r));
}

void Iop::send_command(uint32_t cid, std::span<const uint8_t> payload, uint32_t opt,
                       std::vector<std::pair<uint32_t, std::vector<uint8_t>>> writes, uint64_t delay_cycles,
                       std::shared_ptr<HostTask> task) {
    if (payload.size() > kMaxPacket - 16)
        rt::fatal("IOP: SIF command 0x%08x to the EE with %zu bytes (at most %u)", cid, payload.size(), kMaxPacket - 16);
    for (const auto& [address, bytes] : writes) ee_ptr(address, static_cast<uint32_t>(bytes.size()));
    SifReply r;
    const uint32_t size = 16 + ((static_cast<uint32_t>(payload.size()) + 15) & ~15u);
    put_header(r, size, cid);
    wr32(r.packet.data() + 12, opt);
    if (!payload.empty()) std::memcpy(r.packet.data() + 16, payload.data(), payload.size());
    r.writes = std::move(writes);
    if (task) {
        if (task->after) rt::fatal("IOP: SIF command 0x%08x carries host work that wants a receive buffer", cid);
        submit(task);
        r.task = std::move(task);
    }
    r.due = now() + delay_cycles;
    if (!sif_.replies.empty()) r.due = std::max(r.due, sif_.replies.back().due);
    queue(std::move(r));
}

void Iop::watch_dma(uint32_t iop_begin, uint32_t iop_end, DmaWatch on_dma) {
    if (iop_end <= iop_begin) rt::fatal("IOP: SIF DMA watch of an empty range at 0x%08x", iop_begin);
    const uint32_t size = iop_end - iop_begin;
    iop_ptr(iop_begin, size);  // inside the IOP's 2 MiB
    iop_begin &= 0x1FFFFF;
    unwatch_dma(iop_begin);
    watches_.push_back({iop_begin, iop_begin + size, std::move(on_dma)});
}

void Iop::unwatch_dma(uint32_t iop_begin) {
    iop_begin &= 0x1FFFFF;
    std::erase_if(watches_, [&](const Watch& w) { return w.begin == iop_begin; });
}

// ---- The host thread ----

void Iop::submit(const std::shared_ptr<HostTask>& task) {
    if (config_.host_thread) {
        const std::lock_guard lock(host_lock_);
        if (!host_thread_.joinable()) {
            // A system that won't give the thread (out of threads or memory): the work is done in the calls, as with
            // TOKYOBUS_IOP_HOST_THREAD=0, rather than the exception ending the program from inside an RPC.
            try {
                host_thread_ = std::thread([this] { host_main(); });
            } catch (const std::system_error& e) {
                rt::log("IOP: the host thread can't be started (%s): disc reads and saves are done inside the calls", e.what());
                config_.host_thread = false;
            }
        }
        if (config_.host_thread) {
            // (A crash waits for it, fault.cpp's end_report: it may be a memory card save.)
            qilin::host::write_posted();
            host_queue_.push_back(task);
            ++host_busy_;
            ++host_submitted_;
            host_cv_.notify_one();
            return;
        }
    }
    const auto t0 = std::chrono::steady_clock::now();
    task->run();
    host_times_note(task->what, task->server, task->fn,
                    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
}

void Iop::host_main() {
    DiscWait::goes_on();  // (the saves queued behind a disc read are still written as the game ends)
    std::unique_lock lock(host_lock_);
    for (;;) {
        host_cv_.wait(lock, [this] { return host_stop_ || !host_queue_.empty(); });
        if (host_queue_.empty()) return;  // (stopping, and nothing left: every task given is run)
        const std::shared_ptr<HostTask> task = std::move(host_queue_.front());
        host_queue_.pop_front();
        lock.unlock();
        const auto t0 = std::chrono::steady_clock::now();
        {
            const qilin::host::WriteRunning running;
            task->run();
        }
        host_times_note(task->what, task->server, task->fn,
                        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        lock.lock();
        --host_busy_;
        ++host_finished_;
        host_idle_cv_.notify_all();
    }
}

void Iop::wait_host_idle() {
    std::unique_lock lock(host_lock_);
    host_idle_cv_.wait(lock, [this] { return host_busy_ == 0; });
}

bool Iop::wait_host_done(std::chrono::milliseconds limit) {
    std::unique_lock lock(host_lock_);
    // (On the host thread itself, a fatal stop in its own work: nothing to wait for that could finish.)
    if (host_thread_.joinable() && host_thread_.get_id() == std::this_thread::get_id()) return host_busy_ == 0;
    const uint64_t want = host_submitted_;
    return host_idle_cv_.wait_for(lock, limit, [&] { return host_finished_ >= want; });
}

size_t Iop::host_tasks_pending() const {
    const std::lock_guard lock(host_lock_);
    return host_busy_;
}

void Iop::land(SifReply& r) {
    const std::shared_ptr<HostTask> task = std::move(r.task);
    for (HostTask::Fill& f : task->fills) {
        if (task->failed_fill != SIZE_MAX && &f == &task->fills[task->failed_fill])
            rt::fatal("%s%s%s", f.failure.c_str(), task->error[0] ? ": " : "", task->error);
        auto& writes = f.iop ? r.iop_writes : r.writes;
        if (f.index >= writes.size()) rt::fatal("IOP: a host read's place among its answer's writes is gone");
        writes[f.index].second = std::move(f.bytes);
    }
    if (!task->late_writes.empty()) {
        const bool has_recv = r.recv_write < r.writes.size();
        const size_t at = has_recv ? r.recv_write : r.writes.size(), n = task->late_writes.size();
        for (const auto& [address, bytes] : task->late_writes) ee_ptr(address, static_cast<uint32_t>(bytes.size()));
        r.writes.insert(r.writes.begin() + static_cast<std::ptrdiff_t>(at), std::make_move_iterator(task->late_writes.begin()),
                        std::make_move_iterator(task->late_writes.end()));
        task->late_writes.clear();
        if (has_recv) r.recv_write += n;
    }
    if (task->error[0])
        rt::log("IOP: the host's work for server %08x function 0x%x (%s) failed: %s; the call answers with its error",
                task->server, task->fn, task->what, task->error);
    if (task->after) {
        std::span<uint8_t> recv;
        if (r.recv_write < r.writes.size()) recv = r.writes[r.recv_write].second;
        task->after(recv, task->ok);
    }
}

// ---- Commands ----

static void put_header(SifReply& r, uint32_t size, uint32_t cid) {
    r.size = size;
    wr32(r.packet.data(), size);  // packet size in the low byte, no extra data
    wr32(r.packet.data() + 4, 0);
    wr32(r.packet.data() + 8, cid);
    wr32(r.packet.data() + 12, 0);
}

void Iop::rpc_end(const uint8_t* request, uint32_t cid, uint32_t client, const Server* server, SifReply reply) {
    put_header(reply, 0x40, kCmdRpcEnd);
    uint8_t* p = reply.packet.data();
    std::memcpy(p + 0x10, request + 0x10, 12);  // rec_id, pkt_addr, rpc_id: the EE matches its request by them
    wr32(p + 0x1C, client);
    wr32(p + 0x20, cid);
    wr32(p + 0x24, server ? server->record : 0);
    wr32(p + 0x28, server ? server->buff : 0);
    wr32(p + 0x2C, server ? server->cbuff : 0);
    if (reply.due == 0) reply.due = now();
    queue(std::move(reply));
}

void Iop::handle_packet(const uint8_t* p) {
    const uint32_t cid = rd32(p + 8);
    switch (cid) {
    case kCmdChangeSaddr:
        sif_.ee_rx = rd32(p + 0x10);
        return;
    case kCmdSetSreg:
        return;  // the IOP's own software registers: nothing native reads them
    case kCmdInitCmd:
        if (rd32(p + 12) == 0) {
            sif_.ee_rx = rd32(p + 0x10);
        } else {
            // sceSifInitRpc waits for the EE's software register 0 to be set by the IOP.
            SifReply r;
            put_header(r, 0x18, kCmdSetSreg);
            wr32(r.packet.data() + 0x10, 0);
            wr32(r.packet.data() + 0x14, 1);
            r.due = now();
            queue(std::move(r));
        }
        return;
    case kCmdReset: {
        const uint32_t len = std::min<uint32_t>(rd32(p + 0x10), kMaxPacket - 0x18);
        reset(std::string_view(reinterpret_cast<const char*>(p + 0x18), len));
        return;
    }
    case kCmdRpcBind: {
        const uint32_t sid = rd32(p + 0x20);
        const auto it = servers_.find(sid);
        if (it == servers_.end())
            rt::fatal("IOP: the game binds RPC server 0x%08x, which no loaded module provides natively", sid);
        rpc_end(p, kCmdRpcBind, rd32(p + 0x1C), &it->second, {});
        return;
    }
    case kCmdRpcCall: {
        const uint32_t record = rd32(p + 0x34);
        const auto r = records_.find(record);
        if (r == records_.end()) rt::fatal("IOP: RPC call to unknown server record 0x%08x", record);
        Server& s = servers_.at(r->second);
        const uint32_t send_size = rd32(p + 0x24), receive = rd32(p + 0x28), recv_size = rd32(p + 0x2C);
        if (send_size > s.server.buffer_size)
            rt::fatal("IOP: RPC call to server 0x%08x sends %u bytes, more than its %u-byte buffer", s.server.id,
                      send_size, s.server.buffer_size);
        // The receive buffer is the EE's: checked before its size is allocated (a corrupt request would otherwise ask
        // for up to 4 GiB here and stop the program with no message).
        if ((receive != 0 || recv_size > (32u << 20)) && !ee_range(receive, recv_size))
            rt::fatal("IOP: RPC call to server 0x%08x function 0x%x answers into EE 0x%08x (+%u bytes), outside the EE's "
                      "32 MiB", s.server.id, rd32(p + 0x20), receive, recv_size);
        RpcCall call{*this, s.server.id, rd32(p + 0x20), std::span<const uint8_t>(iop_ptr(s.buff, send_size), send_size),
                     std::vector<uint8_t>(recv_size), 0, true, {}, {}, {}};
        if (trace_rpc()) {
            uint32_t w[4] = {0, 0, 0, 0};
            std::memcpy(w, call.send.data(), std::min<size_t>(call.send.size(), sizeof w));
            static const auto t0 = std::chrono::steady_clock::now();
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            rt::log("rpc: %8.3f s: server %08x fn %x, %u bytes: %08x %08x %08x %08x", t, s.server.id, call.fn, send_size, w[0],
                    w[1], w[2], w[3]);
        }
        if (host_times_on()) {
            const auto t0 = std::chrono::steady_clock::now();
            s.server.handler(call);
            host_times_note("rpc", s.server.id, call.fn,
                            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        } else {
            s.server.handler(call);
        }
        if (!call.reply) return;
        SifReply reply;
        reply.writes = std::move(call.ee_writes);
        reply.iop_writes = std::move(call.iop_writes);
        if (recv_size != 0 && receive != 0) {
            ee_ptr(receive, recv_size);
            reply.recv_write = reply.writes.size();
            reply.writes.emplace_back(receive, std::move(call.recv));
        }
        if (call.task) {
            submit(call.task);
            reply.task = std::move(call.task);
        }
        reply.due = now() + call.delay;
        // Queued in order: a delayed answer holds back later ones, as the IOP's single RPC thread would.
        if (!sif_.replies.empty()) reply.due = std::max(reply.due, sif_.replies.back().due);
        rpc_end(p, kCmdRpcCall, rd32(p + 0x1C), &s, std::move(reply));
        return;
    }
    case kCmdRpcRdata: {
        const uint32_t src = rd32(p + 0x20), dest = rd32(p + 0x24), size = rd32(p + 0x28);
        SifReply reply;
        const uint8_t* from = iop_ptr(src, size);
        ee_ptr(dest, size);
        reply.writes.emplace_back(dest, std::vector<uint8_t>(from, from + size));
        rpc_end(p, kCmdRpcRdata, rd32(p + 0x1C), nullptr, std::move(reply));
        return;
    }
    default:
        rt::fatal("IOP: unknown SIF command 0x%08x from the EE", cid);
    }
}

void Iop::reset(std::string_view args) {
    while (!args.empty() && (args.back() == 0 || args.back() == ' ')) args.remove_suffix(1);
    std::string image;
    if (!args.empty()) {
        constexpr std::string_view kUdnl = "rom0:UDNL ";
        if (!args.starts_with(kUdnl))
            rt::fatal("IOP: reboot with \"%.*s\": only rom0:UDNL <IOPRP image> is known", static_cast<int>(args.size()),
                      args.data());
        image = module_name_of(args.substr(kUdnl.size()));
        const char* expected = config_.game == Game::kTbg1 ? "IOPRP213" : "IOPRP300";
        if (image != expected)
            rt::fatal("IOP: reboot with image %s; this game's disc has %s", image.c_str(), expected);
    }
    rt::log("IOP: reboot%s%s", image.empty() ? "" : " with ", image.c_str());
    wait_host_idle();  // (the answers it would have filled are dropped below; a save in progress is finished)
    ioprp_ = image;
    for (auto& hook : reset_hooks_) hook();
    {
        const std::lock_guard lock(async_lock_);
        async_writes_.clear();
    }
    servers_.clear();
    records_.clear();
    server_top_ = kIopServerArea;
    loaded_.clear();
    heap_.assign(1, {kIopHeapBase, kIopHeapEnd - kIopHeapBase, false});
    sif_.replies.clear();
    sif_.ee_rx = 0;
    sif_.smflg &= ~(kSmflgSifInit | kSmflgCmdInit | kSmflgBootEnd);
    pads_->reset();
    memcards_->reset();
    fileio_->reset();
    lgdev_->reset();
    watches_.clear();
    timed_.clear();
    boot_services();
    timed_.push_back({now() + config_.reboot_cycles, [this] {
                          sif_.smcom = kIopCmdBuffer;
                          sif_.smflg |= kSmflgSifInit | kSmflgCmdInit | kSmflgBootEnd;
                      }});
}

// ---- Servers ----

void Iop::add_server(IopServer server) {
    if (servers_.contains(server.id)) rt::fatal("IOP: RPC server 0x%08x registered twice", server.id);
    Server s{std::move(server), 0, 0, 0};
    s.record = server_alloc(0x40);
    s.buff = server_alloc(std::max<uint32_t>(s.server.buffer_size, 16));
    s.cbuff = server_alloc(0x40);
    records_[s.record] = s.server.id;
    const uint32_t id = s.server.id;
    servers_.emplace(id, std::move(s));
}

void Iop::remove_server(uint32_t id) {
    const auto it = servers_.find(id);
    if (it == servers_.end()) return;
    records_.erase(it->second.record);
    servers_.erase(it);
}

bool Iop::has_server(uint32_t id) const { return servers_.contains(id); }

void Iop::rpc_call(uint32_t id, uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> recv) {
    const auto it = servers_.find(id);
    if (it == servers_.end()) rt::fatal("IOP: direct call to RPC server 0x%08x, which isn't registered", id);
    Server& s = it->second;
    if (send.size() > s.server.buffer_size) rt::fatal("IOP: direct call sends more than server 0x%08x takes", id);
    uint8_t* buff = iop_ptr(s.buff, static_cast<uint32_t>(send.size()));
    if (!send.empty()) std::memcpy(buff, send.data(), send.size());
    RpcCall call{*this, id, fn, std::span<const uint8_t>(buff, send.size()), std::vector<uint8_t>(recv.size()), 0, true,
                 {}, {}, {}};
    s.server.handler(call);
    if (call.task) {
        // No SIF, no delay: the host's part done here and now.
        SifReply r;
        call.task->run();
        r.task = std::move(call.task);
        r.writes = std::move(call.ee_writes);
        r.iop_writes = std::move(call.iop_writes);
        r.recv_write = r.writes.size();
        r.writes.emplace_back(0, std::move(call.recv));
        land(r);
        call.recv = std::move(r.writes.back().second);
        r.writes.pop_back();
        call.ee_writes = std::move(r.writes);
        call.iop_writes = std::move(r.iop_writes);
    }
    for (const auto& [address, bytes] : call.iop_writes) iop_write_async(address, bytes);
    for (const auto& [address, bytes] : call.ee_writes)
        if (!bytes.empty()) std::memcpy(ee_ptr(address, static_cast<uint32_t>(bytes.size())), bytes.data(), bytes.size());
    if (!recv.empty()) std::memcpy(recv.data(), call.recv.data(), recv.size());
}

// ---- Modules ----

void Iop::register_module(std::string name, std::string iopmod, ModuleStart start) {
    known_modules_[std::move(name)] = Module{std::move(iopmod), std::move(start)};
}

void Iop::add_reset_hook(std::function<void()> hook) { reset_hooks_.push_back(std::move(hook)); }

bool Iop::module_loaded(std::string_view name) const { return std::ranges::find(loaded_, name) != loaded_.end(); }

int Iop::start_module(const std::string& name, std::string_view args) {
    const auto it = known_modules_.find(name);
    if (it == known_modules_.end()) {
        if (is_sound_module(name))
            rt::fatal("IOP: the game loads the sound module %s, which the sound part hasn't provided", name.c_str());
        rt::fatal("IOP: the game loads IOP module %s, which has no native implementation", name.c_str());
    }
    if (module_loaded(name)) rt::fatal("IOP: module %s loaded twice", name.c_str());
    rt::log("IOP: module %s", name.c_str());
    loaded_.push_back(name);
    if (it->second.start) it->second.start(*this, args);
    return next_module_id_++;
}

int Iop::load_module(std::string_view path, std::string_view args) {
    return start_module(module_name_of(path), args);
}

int Iop::load_module_buffer(uint32_t iop_address, std::string_view args) {
    // An IRX in IOP memory: find its .iopmod section (type 0x70000080) and the module name in it.
    const uint8_t* elf = iop_ptr(iop_address, 0x34);
    if (rd32(elf) != 0x464C457F) rt::fatal("IOP: sceSifLoadModuleBuffer(0x%08x): not an IRX", iop_address);
    const uint32_t shoff = rd32(elf + 0x20);
    const uint16_t shentsize = rd16(elf + 0x2E), shnum = rd16(elf + 0x30);
    for (uint32_t i = 0; i < shnum; ++i) {
        const uint8_t* sh = iop_ptr(iop_address + shoff + i * shentsize, 0x28);
        if (rd32(sh + 4) != 0x70000080) continue;
        const uint32_t off = rd32(sh + 16), size = rd32(sh + 20);
        const uint8_t* mod = iop_ptr(iop_address + off, size);
        std::string iopmod;
        for (uint32_t k = 0x1A; k < size && mod[k]; ++k) iopmod.push_back(static_cast<char>(mod[k]));
        for (const auto& [name, m] : known_modules_)
            if (m.iopmod == iopmod) return start_module(name, args);
        rt::fatal("IOP: sceSifLoadModuleBuffer: module \"%s\" has no native implementation", iopmod.c_str());
    }
    rt::fatal("IOP: sceSifLoadModuleBuffer(0x%08x): no .iopmod section", iop_address);
}

// ---- loadfile (0x80000006) and the IOP heap (0x80000003) ----

void Iop::install_loadfile() {
    add_server({0x80000006, 0x200, [](RpcCall& c) {
                    switch (c.fn) {
                    case 0x00:  // sceSifLoadModule: {arg_len, modres, path[252], args[252]}
                    case 0x06: {  // sceSifLoadModuleBuffer: {iop_address, arg_len, unused[252], args[252]}
                        if (c.recv.size() < 4) return;
                        constexpr uint32_t kInvalidArg = static_cast<uint32_t>(-0xD606);  // PS2SDK E_LIB_INVALID_ARG
                        constexpr size_t kArgsOffset = 0x104, kFieldSize = 252;
                        c.ret(0, kInvalidArg);
                        if (c.send.size() < 8) return;
                        const bool from_buffer = c.fn == 0x06;
                        const uint32_t arg_len = c.arg(from_buffer ? 4 : 0);
                        if (arg_len > kFieldSize || (arg_len && c.send.size() < kArgsOffset + arg_len)) return;
                        std::string_view args;
                        if (arg_len) args = {reinterpret_cast<const char*>(c.send.data() + kArgsOffset), arg_len};
                        int id;
                        if (from_buffer) {
                            id = c.iop.load_module_buffer(c.arg(0), args);
                        } else {
                            const auto path = c.send.subspan(8).first(std::min(kFieldSize, c.send.size() - 8));
                            const auto end = std::ranges::find(path, uint8_t{0});
                            if (end == path.begin() || end == path.end()) return;
                            id = c.iop.load_module({reinterpret_cast<const char*>(path.data()),
                                                    static_cast<size_t>(end - path.begin())}, args);
                        }
                        c.ret(0, static_cast<uint32_t>(id));
                        if (c.recv.size() >= 8) c.ret(4, 0);  // the module's start result: resident
                        return;
                    }
                    case 0xFF: {  // sceSifLoadFileInit: the LOADFILE module's version, 4 ASCII digits, which the EE's
                        // library compares with its own ("2130" for the libraries of IOPRP213, "3000" for IOPRP300's).
                        // An IOPRP image's modules have its release's version: IOPRPnnn is "nnn0".
                        const std::string& image = c.iop.ioprp_;
                        if (image.size() != 8 || !image.starts_with("IOPRP") ||
                            !std::all_of(image.begin() + 5, image.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
                            rt::fatal("IOP: loadfile's version asked with %s booted: its LOADFILE version is not known",
                                      image.empty() ? "the ROM's modules" : image.c_str());
                        if (c.recv.size() < 4) rt::fatal("IOP: loadfile's version asked with a %zu-byte reply", c.recv.size());
                        const char version[4] = {image[5], image[6], image[7], '0'};
                        std::memcpy(c.recv.data(), version, 4);
                        return;
                    }
                    default: rt::fatal("IOP: loadfile function 0x%x is not implemented", c.fn);
                    }
                }, "loadfile"});
}

void Iop::install_iopheap() {
    add_server({0x80000003, 0x100, [](RpcCall& c) {
                    switch (c.fn) {
                    case 1: c.ret(0, c.iop.heap_alloc(c.arg(0))); return;  // sceSifAllocIopHeap(size)
                    case 2: c.ret(0, static_cast<uint32_t>(c.iop.heap_free(c.arg(0)))); return;  // sceSifFreeIopHeap
                    default: rt::fatal("IOP: IOP heap function 0x%x is not implemented", c.fn);
                    }
                }, "iopheap"});
}

}  // namespace tokyobus::iop
