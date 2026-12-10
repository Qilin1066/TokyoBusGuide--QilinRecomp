// The native IOP (iop.hpp) against a fake EE that speaks the SIF command protocol as the games' libkernel does
// (packets through sceSifSetDma to the IOP's command buffer, answers into its receive buffer one per channel 5
// interrupt), a synthetic ISO 9660 image for cdvd and fileio, and a memory card folder.
// Usage: iop_test <work folder> (made and emptied by the test).
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include "cdvd.hpp"
#include "iop.hpp"
#include "iop_lgdev.hpp"
#include "memcard.hpp"
#include "pad.hpp"

using namespace tokyobus::iop;
namespace fs = std::filesystem;

namespace {

int failures = 0;
void check(bool ok, const char* what, int line) {
    if (ok) return;
    std::fprintf(stderr, "iop_test:%d: %s\n", line, what);
    ++failures;
}
#define CHECK(x) check((x), #x, __LINE__)

// ---- A fake EE: libkernel's sifcmd/sifrpc reduced to what the tests need ----

struct FakeEe {
    std::vector<uint8_t> ram = std::vector<uint8_t>(32u << 20);
    uint64_t clock = 0;
    bool irq = false;
    std::unique_ptr<Iop> iop;

    static constexpr uint32_t kRx = 0x00100000;      // the receive buffer
    static constexpr uint32_t kPacket = 0x00100100;  // where packets are built
    static constexpr uint32_t kList = 0x00100200;    // the sceSifDmaData list
    static constexpr uint32_t kSend = 0x00110000;    // RPC send data
    static constexpr uint32_t kRecv = 0x00120000;    // RPC receive data
    static constexpr uint32_t kClient = 0x00100400;

    std::vector<std::vector<uint8_t>> got;  // packets received

    explicit FakeEe(Config config) {
        Host h;
        h.ee_ram = ram.data();
        h.user = this;
        h.sif0_irq = [](void* u) { static_cast<FakeEe*>(u)->irq = true; };
        h.now = [](void* u) { return static_cast<FakeEe*>(u)->clock; };
        iop = std::make_unique<Iop>(std::move(config), h);
    }
    uint32_t r32(uint32_t a) const { return rd32(ram.data() + a); }
    void w32(uint32_t a, uint32_t v) { wr32(ram.data() + a, v); }

    // sceSifSendCmd: optional extra data (EE src -> IOP dest), then the packet to the IOP's command buffer.
    void send(uint32_t cid, std::vector<uint8_t> packet, uint32_t src = 0, uint32_t dest = 0, uint32_t size = 0) {
        packet.resize((packet.size() + 15) & ~size_t{15});
        wr32(packet.data(), static_cast<uint32_t>(packet.size()) | size << 8);
        wr32(packet.data() + 4, dest);
        wr32(packet.data() + 8, cid);
        std::memcpy(ram.data() + kPacket, packet.data(), packet.size());
        uint32_t n = 0;
        if (size) {
            w32(kList, src), w32(kList + 4, dest), w32(kList + 8, size), w32(kList + 12, 0);
            n = 1;
        }
        const uint32_t cmd = iop->sif_get_reg(kRegSoftware | 0);
        w32(kList + n * 16, kPacket), w32(kList + n * 16 + 4, cmd), w32(kList + n * 16 + 8,
                                                                         static_cast<uint32_t>(packet.size()));
        w32(kList + n * 16 + 12, 0x44);
        iop->sif_set_dma(kList, n + 1);
    }
    // The channel 5 handler: take the packet, re-arm.
    bool pump() {
        iop->poll();
        if (!irq) return false;
        irq = false;
        const uint32_t size = ram[kRx];
        got.emplace_back(ram.begin() + kRx, ram.begin() + kRx + size);
        ram[kRx] = 0;
        iop->sif_set_dchain();
        return true;
    }
    // Pump until a packet with this command (and, for RPC ends, this request command) arrives.
    std::vector<uint8_t> wait(uint32_t cid, uint32_t end_cid = 0, int max = 64) {
        for (int i = 0; i < max; ++i) {
            if (pump()) {
                const auto p = got.back();
                if (rd32(p.data() + 8) == cid && (end_cid == 0 || rd32(p.data() + 0x20) == end_cid)) return p;
            } else {
                clock += 100000;
            }
        }
        return {};
    }

    void boot() {
        // sceSifInitCmd: the IOP's command buffer from SMCOM once SMFLG says so.
        CHECK(iop->sif_get_reg(kRegSmflg) & kSmflgCmdInit);
        iop->sif_set_reg(kRegSoftware | 0, iop->sif_get_reg(kRegSmcom));
        std::vector<uint8_t> p(0x14);
        wr32(p.data() + 0x10, kRx | 0x20000000);
        send(kCmdInitCmd, p);
        iop->sif_set_dchain();
        // sceSifInitRpc: INIT_CMD opt 1, then wait for the IOP to set software register 0.
        std::vector<uint8_t> q(0x10);
        wr32(q.data() + 12, 1);
        send(kCmdInitCmd, q);
        const auto r = wait(kCmdSetSreg);
        CHECK(!r.empty() && rd32(r.data() + 0x10) == 0 && rd32(r.data() + 0x14) == 1);
    }

    struct Client { uint32_t server = 0, buff = 0; };
    Client bind(uint32_t sid) {
        std::vector<uint8_t> p(0x40);
        wr32(p.data() + 0x18, 7);  // rpc_id
        wr32(p.data() + 0x1C, kClient);
        wr32(p.data() + 0x20, sid);
        send(kCmdRpcBind, p);
        const auto r = wait(kCmdRpcEnd, kCmdRpcBind);
        if (r.empty()) return {};
        CHECK(rd32(r.data() + 0x1C) == kClient && rd32(r.data() + 0x18) == 7);
        return {rd32(r.data() + 0x24), rd32(r.data() + 0x28)};
    }
    std::vector<uint8_t> call(const Client& c, uint32_t fn, const std::vector<uint8_t>& data, uint32_t recv_size,
                              bool* delivered_late = nullptr) {
        std::memcpy(ram.data() + kSend, data.data(), data.size());
        std::memset(ram.data() + kRecv, 0xCC, recv_size);
        std::vector<uint8_t> p(0x40);
        wr32(p.data() + 0x1C, kClient);
        wr32(p.data() + 0x20, fn);
        wr32(p.data() + 0x24, static_cast<uint32_t>(data.size()));
        wr32(p.data() + 0x28, kRecv);
        wr32(p.data() + 0x2C, recv_size);
        wr32(p.data() + 0x30, 1);
        wr32(p.data() + 0x34, c.server);
        send(kCmdRpcCall, p, kSend, c.buff, static_cast<uint32_t>(data.size()));
        if (delivered_late) *delivered_late = !pump();
        const auto r = (delivered_late && !*delivered_late) ? got.back() : wait(kCmdRpcEnd, kCmdRpcCall);
        CHECK(!r.empty());
        return std::vector<uint8_t>(ram.begin() + kRecv, ram.begin() + kRecv + recv_size);
    }
};

std::vector<uint8_t> words(std::initializer_list<uint32_t> w, size_t size) {
    std::vector<uint8_t> v(std::max(size, w.size() * 4));
    size_t i = 0;
    for (uint32_t x : w) wr32(v.data() + 4 * i++, x);
    return v;
}
void put_str(std::vector<uint8_t>& v, size_t off, const std::string& s) { std::memcpy(v.data() + off, s.c_str(), s.size() + 1); }

// ---- A synthetic ISO 9660 image ----

void dir_record(std::vector<uint8_t>& sec, size_t& off, uint32_t lsn, uint32_t size, bool dir, const std::string& name) {
    const size_t len = 33 + name.size() + (name.size() % 2 == 0 ? 1 : 0);
    uint8_t* r = sec.data() + off;
    r[0] = static_cast<uint8_t>(len);
    wr32(r + 2, lsn);
    wr32(r + 10, size);
    const uint8_t date[7] = {101, 7, 4, 12, 30, 15, 36};  // 2001-07-04 12:30:15
    std::memcpy(r + 18, date, 7);
    r[25] = dir ? 2 : 0;
    r[32] = static_cast<uint8_t>(name.size());
    std::memcpy(r + 33, name.data(), name.size());
    off += len;
}

fs::path make_iso(const fs::path& dir) {
    std::vector<uint8_t> img(30 * kSectorSize);
    auto sec = [&](uint32_t n) { return img.data() + n * kSectorSize; };
    uint8_t* pvd = sec(16);
    pvd[0] = 1;
    std::memcpy(pvd + 1, "CD001", 5);
    pvd[6] = 1;
    wr32(pvd + 80, 30);
    std::vector<uint8_t> root(kSectorSize), mods(kSectorSize);
    size_t off = 0;
    dir_record(root, off, 20, kSectorSize, true, std::string(1, '\0'));
    dir_record(root, off, 20, kSectorSize, true, std::string(1, '\1'));
    dir_record(root, off, 22, 5000, false, "DATA.BIN;1");
    dir_record(root, off, 21, kSectorSize, true, "MODULES");
    off = 0;
    dir_record(mods, off, 21, kSectorSize, true, std::string(1, '\0'));
    dir_record(mods, off, 20, kSectorSize, true, std::string(1, '\1'));
    dir_record(mods, off, 25, 100, false, "PADMAN.IRX;1");
    size_t poff = 156 - 0;
    std::vector<uint8_t> rootrec(kSectorSize);
    off = 0;
    dir_record(rootrec, off, 20, kSectorSize, true, std::string(1, '\0'));
    std::memcpy(pvd + poff, rootrec.data(), 34);
    sec(17)[0] = 255;
    std::memcpy(sec(17) + 1, "CD001", 5);
    std::memcpy(sec(20), root.data(), kSectorSize);
    std::memcpy(sec(21), mods.data(), kSectorSize);
    for (uint32_t i = 0; i < 5000; ++i) sec(22)[i] = static_cast<uint8_t>(i * 7);
    const fs::path p = dir / "disc.iso";
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
    return p;
}

void test_disc(const fs::path& iso) {
    Disc d;
    CHECK(d.open(iso));
    CHECK(d.sectors() == 30);
    const auto f = d.find("cdrom0:\\data.bin;1");
    CHECK(f && f->lsn == 22 && f->size == 5000 && !f->directory);
    const auto m = d.find("\\MODULES\\PADMAN.IRX");
    CHECK(m && m->lsn == 25);
    CHECK(!d.find("\\NOPE.BIN"));
    CHECK(!d.find("\\DATA.BIN\\X"));
}

void test_protocol(const fs::path& iso, const fs::path& work) {
    Config cfg;
    cfg.game = Game::kTbg1;
    cfg.disc = iso;
    cfg.memory_cards = work / "save";
    FakeEe ee(cfg);
    ee.boot();

    // loadfile: load PADMAN by path, then padman answers.
    const auto lf = ee.bind(0x80000006);
    CHECK(lf.server != 0);
    std::vector<uint8_t> load(0x200);
    put_str(load, 8, "cdrom0:\\MODULES\\PADMAN.IRX");
    const auto lr = ee.call(lf, 0, load, 4);
    CHECK(static_cast<int32_t>(rd32(lr.data())) > 0);
    CHECK(ee.iop->module_loaded("PADMAN"));

    const auto pad = ee.bind(0x80000100);
    CHECK(pad.server != 0);
    auto r = ee.call(pad, 1, words({0x12}, 0x80), 0x80);
    CHECK(rd32(r.data() + 0xC) == 0x402);
    constexpr uint32_t kPadBuf = 0x00200000;
    r = ee.call(pad, 1, words({0x01, 0, 0, 0, kPadBuf}, 0x80), 0x80);
    CHECK(rd32(r.data() + 0xC) == 1 && rd32(r.data() + 0x14) != 0);
    tokyobus::PadState in;
    in.buttons = tokyobus::kPs2Cross | tokyobus::kPs2Start;
    in.left_x = 0;
    in.pressure[tokyobus::kPressCross] = 200;
    ee.iop->pads().set_input(0, in);
    ee.iop->vsync();
    auto newest = [&] {
        const uint32_t f0 = ee.r32(kPadBuf + Pads::kFrame), f1 = ee.r32(kPadBuf + 0x80 + Pads::kFrame);
        return kPadBuf + (f0 < f1 ? 0x80u : 0u);
    };
    uint32_t h = newest();
    CHECK(ee.ram[h + 1] == 0x41 && ee.r32(h + Pads::kLength) == 4);
    CHECK((ee.ram[h + 2] | ee.ram[h + 3] << 8) == static_cast<uint16_t>(~in.buttons));
    CHECK(ee.ram[h + Pads::kState] == 6 && ee.ram[h + Pads::kCurrentTask] == 1);
    ee.call(pad, 1, words({0x06, 0, 0, 1, 3}, 0x80), 0x80);  // analog, locked
    ee.iop->vsync();
    h = newest();
    CHECK(ee.ram[h + 1] == 0x73 && ee.ram[h + 6] == 0 && ee.r32(h + Pads::kLength) == 8);
    ee.call(pad, 1, words({0x0A, 0, 0, 0xFFF}, 0x80), 0x80);  // pressures on
    ee.iop->vsync();
    h = newest();
    CHECK(ee.ram[h + 1] == 0x79 && ee.r32(h + Pads::kLength) == 20 && ee.ram[h + 8 + tokyobus::kPressCross] == 200);

    // cdvd: search a file, then read it; the read's answer waits for the drive.
    const auto search = ee.bind(0x80000597);
    std::vector<uint8_t> s(0x124);
    put_str(s, 0x20, "\\DATA.BIN;1");
    wr32(s.data() + 0x120, 0x00130000);
    r = ee.call(search, 0, s, 4);
    CHECK(rd32(r.data()) == 1 && ee.r32(0x00130000) == 22 && ee.r32(0x00130004) == 5000);
    CHECK(rd16(ee.ram.data() + 0x00130000 + 0x1E) == 2001);
    const auto ncmd = ee.bind(0x80000595);
    std::vector<uint8_t> rd(0x18);
    wr32(rd.data(), 22), wr32(rd.data() + 4, 3), wr32(rd.data() + 8, 0x00140000), wr32(rd.data() + 0x10, 0x00150000);
    bool late = false;
    ee.call(ncmd, 1, rd, 0, &late);
    CHECK(late);  // not at once: 6 KiB at the drive's speed
    CHECK(ee.ram[0x00140000 + 4999] == static_cast<uint8_t>(4999 * 7));

    // fileio: cdrom0: open, seek, read, close.
    const auto fio = ee.bind(0x80000001);
    std::vector<uint8_t> o(0x408);
    wr32(o.data(), 1);
    put_str(o, 8, "cdrom0:\\DATA.BIN;1");
    r = ee.call(fio, 0, o, 4);
    const uint32_t fd = rd32(r.data());
    CHECK(static_cast<int32_t>(fd) >= 0);
    r = ee.call(fio, 4, words({fd, 4000, 0}, 0xC), 4);
    CHECK(rd32(r.data()) == 4000);
    r = ee.call(fio, 2, words({fd, 0x00160000, 2000, 0x00170000}, 0x10), 4);
    CHECK(rd32(r.data()) == 1000 && ee.ram[0x00160000 + 999] == static_cast<uint8_t>(4999 * 7));
    r = ee.call(fio, 1, words({fd}, 4), 4);
    CHECK(rd32(r.data()) == 0);
    std::vector<uint8_t> o2(0x408);
    wr32(o2.data(), 1);
    put_str(o2, 8, "host0:DATA\\X");
    r = ee.call(fio, 0, o2, 4);
    CHECK(static_cast<int32_t>(rd32(r.data())) < 0);

    // The IOP heap.
    const uint32_t a = ee.iop->heap_alloc(1000), b = ee.iop->heap_alloc(1000);
    CHECK(a >= kIopHeapBase && b == a + 1024);  // (padman took its actuator records first)
    ee.iop->heap_free(a);
    CHECK(ee.iop->heap_alloc(512) == a);

    // sceSifGetOtherData: IOP memory to the EE.
    std::memcpy(ee.iop->iop_ptr(0x00180000, 4), "IOP!", 4);
    std::vector<uint8_t> od(0x40);
    wr32(od.data() + 0x1C, 0x00100500), wr32(od.data() + 0x20, 0x00180000), wr32(od.data() + 0x24, 0x00190000);
    wr32(od.data() + 0x28, 4);
    ee.send(kCmdRpcRdata, od);
    CHECK(!ee.wait(kCmdRpcEnd, kCmdRpcRdata).empty() && std::memcmp(ee.ram.data() + 0x00190000, "IOP!", 4) == 0);

    // A reboot with the game's IOPRP image: the flags drop, then come back; loaded modules are gone.
    std::vector<uint8_t> reset(0x68);
    const std::string arg = "rom0:UDNL cdrom0:\\MODULES\\IOPRP213.IMG";
    wr32(reset.data() + 0x10, static_cast<uint32_t>(arg.size() + 1));
    put_str(reset, 0x18, arg);
    ee.send(kCmdReset, reset);
    ee.iop->sif_set_reg(kRegSmflg, kSmflgSifInit | kSmflgCmdInit);
    CHECK(!(ee.iop->sif_get_reg(kRegSmflg) & kSmflgBootEnd));
    ee.clock += kEeHz;
    CHECK(ee.iop->sif_get_reg(kRegSmflg) & kSmflgCmdInit);
    CHECK(!ee.iop->has_server(0x80000100) && ee.iop->has_server(0x80000001) && !ee.iop->module_loaded("PADMAN"));
    ee.boot();
    CHECK(ee.bind(0x80000595).server != 0);
    // loadfile's version after the reboot: IOPRP213's LOADFILE, "2130" (what tbg1's libsif compares with).
    const auto lf2 = ee.bind(0x80000006);
    const auto version = ee.call(lf2, 0xFF, std::vector<uint8_t>(0x10), 4);
    CHECK(version.size() >= 4 && std::memcmp(version.data(), "2130", 4) == 0);
}

void test_memcard(const fs::path& work) {
    Config cfg;
    cfg.memory_cards = work / "cards";
    FakeEe ee(cfg);
    ee.iop->load_module("cdrom0:\\MODULES\\MCSERV.IRX", "");
    auto call = [&](uint32_t fn, const std::vector<uint8_t>& send) {
        std::vector<uint8_t> recv(0xC);
        ee.iop->rpc_call(0x80000400, fn, send, recv);
        return static_cast<int32_t>(rd32(recv.data()));
    };
    auto name = [](uint32_t port, uint32_t flags, const std::string& n, uint32_t table = 0, uint32_t maxent = 0) {
        auto v = words({port, 0, flags, maxent, table}, 0x414);
        put_str(v, 0x14, n);
        return v;
    };
    std::vector<uint8_t> init(0x30);
    std::vector<uint8_t> recv(0xC);
    ee.iop->rpc_call(0x80000400, 0xFE, init, recv);
    CHECK(rd32(recv.data() + 4) >= 0x20A && rd32(recv.data() + 8) >= 0x20E);

    constexpr uint32_t kRecord = 0x00200000;
    CHECK(call(1, words({0, 0, 0, 1, 1, 1, 0, kRecord}, 0x30)) == kMcChangedCard);
    CHECK(call(1, words({0, 0, 0, 1, 1, 1, 0, kRecord}, 0x30)) == kMcOk);
    CHECK(ee.r32(kRecord) == 2 && ee.r32(kRecord + 0x90) == 1);
    const uint32_t free0 = ee.r32(kRecord + 4);
    CHECK(free0 == MemoryCards::kTotalClusters);
    CHECK(call(1, words({0, 1, 0, 1, 1, 1, 0, kRecord}, 0x30)) == kMcNoCard);

    CHECK(call(2, name(0, 0x40, "/BISLPM-65982")) == kMcOk);
    CHECK(call(2, name(0, 0x40, "/BISLPM-65982")) == kMcNoEntry);
    const int32_t fd = call(2, name(0, 0x200 | 3, "/BISLPM-65982/SAVE.DAT"));
    CHECK(fd > 0);
    // Write 3000 bytes: 5 in the request's head, the rest from EE memory.
    for (uint32_t i = 0; i < 3000; ++i) ee.ram[0x00210000 + i] = static_cast<uint8_t>(i * 13);
    auto w = words({static_cast<uint32_t>(fd), 0, 0, 2995, 0, 5, 0x00210005, 0}, 0x30);
    std::memcpy(w.data() + 0x20, ee.ram.data() + 0x00210000, 5);
    CHECK(call(6, w) == 3000);
    CHECK(call(4, words({static_cast<uint32_t>(fd), 0, 0, 0, 10, 0}, 0x30)) == 10);
    CHECK(call(5, words({static_cast<uint32_t>(fd), 0, 0, 100, 0, 0, 0x00220000, 0x00230000}, 0x30)) == 100);
    CHECK(ee.ram[0x00220000] == static_cast<uint8_t>(10 * 13) && ee.ram[0x00220000 + 99] == static_cast<uint8_t>(109 * 13));
    CHECK(call(3, words({static_cast<uint32_t>(fd)}, 0x30)) == kMcOk);
    CHECK(fs::file_size(work / "cards" / "card0" / "BISLPM-65982" / "SAVE.DAT") == 3000);

    // GetDir: the directory's entries, with "." and "..", 64 bytes each.
    CHECK(call(0xD, name(0, 0, "/BISLPM-65982/*", 0x00240000, 8)) == 3);
    CHECK(std::string(reinterpret_cast<const char*>(ee.ram.data() + 0x00240000 + 0x20)) == ".");
    CHECK(std::string(reinterpret_cast<const char*>(ee.ram.data() + 0x00240000 + 128 + 0x20)) == "SAVE.DAT");
    CHECK(ee.r32(0x00240000 + 128 + 0x10) == 3000 && rd16(ee.ram.data() + 0x00240000 + 128 + 0x14) == 0x8497);
    CHECK(call(0xD, name(0, 0, "/BISLPM*", 0x00240000, 8)) == 1);
    CHECK(rd16(ee.ram.data() + 0x00240000 + 0x14) == 0x8427);
    CHECK(call(0xD, name(0, 0, "/*", 0x00240000, 1)) == 1);  // in two calls: mode 1 continues
    CHECK(call(0xD, name(0, 1, "/*", 0x00240000, 1)) == 0);

    call(1, words({0, 0, 0, 1, 1, 1, 0, kRecord}, 0x30));
    CHECK(ee.r32(kRecord + 4) < free0);
    CHECK(call(0xF, name(0, 0, "/BISLPM-65982")) == kMcNotEmpty);

    // Rename through SetFileInfo (flag 0x10): the new name in the EE's table entry.
    std::memset(ee.ram.data() + 0x00250000, 0, 64);
    std::memcpy(ee.ram.data() + 0x00250000 + 0x20, "SAVE2.DAT", 10);
    CHECK(call(0xE, name(0, 0x10, "/BISLPM-65982/SAVE.DAT", 0x00250000)) == kMcOk);
    CHECK(fs::exists(work / "cards" / "card0" / "BISLPM-65982" / "SAVE2.DAT"));
    // ChDir and relative names.
    CHECK(call(0xC, name(0, 0, "/BISLPM-65982", 0x00260000)) == kMcOk);
    CHECK(std::string(reinterpret_cast<const char*>(ee.ram.data() + 0x00260000)) == "/");
    CHECK(call(0xF, name(0, 0, "SAVE2.DAT")) == kMcOk);
    CHECK(call(0xF, name(0, 0, "../BISLPM-65982")) == kMcOk);
    CHECK(fs::is_empty(work / "cards" / "card0"));
}

void test_lgdev() {
    Config cfg;
    cfg.game = Game::kTbg2;
    FakeEe ee(cfg);
    ee.iop->load_module("cdrom0:\\MODULES\\LGDEV.IRX;1", "");
    LgDev& lg = ee.iop->lgdev();
    std::vector<uint8_t> buf(0x240), recv(0x240);
    auto call = [&](uint32_t fn) {
        ee.iop->rpc_call(LgDev::kServer, fn, buf, recv);
        return rd32(recv.data());
    };
    constexpr uint32_t kHint = 0x001E0000;
    // No wheel: init answers the version, enumeration and open say "no device".
    wr32(buf.data() + 0x5C, kHint | 0x20000000);
    CHECK(call(0xC) == 0 && rd32(recv.data() + 4) == LgDev::kVersion);
    CHECK(ee.r32(kHint) == 0);
    CHECK(call(0x1) & 0x80000000u);
    CHECK(call(0x2) & 0x80000000u);

    // A wheel arrives: the hint word says so at the next vsync; enumerate, open, properties.
    tokyobus::WheelState w;
    w.connected = true;
    w.steering = -0.5f;
    w.accelerator = 1.0f;
    w.brake = 0.25f;
    w.buttons = tokyobus::kPs2Cross | tokyobus::kPs2Up | tokyobus::kPs2Right | tokyobus::kPs2Start;
    w.extra = 1;
    lg.set_input(w);
    ee.iop->vsync();
    CHECK(ee.r32(kHint) == 1);
    ee.w32(kHint, 0);
    ee.iop->vsync();
    CHECK(ee.r32(kHint) == 0);  // once
    wr32(buf.data() + 4, 0);
    CHECK(call(0x1) == 0 && rd32(recv.data() + 0x70) == LgDev::kDeviceType);
    wr32(buf.data() + 4, 1);
    CHECK(call(0x1) & 0x80000000u);  // one device
    wr32(buf.data() + 4, 0);
    CHECK(call(0x2) == 0 && rd32(recv.data() + 8) == LgDev::kHandle);
    wr32(buf.data() + 8, LgDev::kHandle);
    wr32(buf.data() + 0x58, 5), wr32(buf.data() + 0x5C, 1);
    CHECK(call(0x5) == 0);
    wr32(buf.data() + 0x5C, 0);
    CHECK(call(0x4) == 0 && rd32(recv.data() + 0x5C) == 1);
    wr32(buf.data() + 0x58, 99);
    CHECK(call(0x5) == LgDev::kBadParameter);

    // Read: the position as the game decodes it.
    CHECK(call(0x6) == 0);
    const uint8_t* pos = recv.data() + 0x70;
    CHECK(static_cast<int16_t>(rd16(pos + 2)) == -16384 && rd16(pos + 0xE) == 65535 && rd16(pos + 0x10) == 16384);
    CHECK(pos[0x12] == 1);  // up-right
    CHECK(rd32(pos + 0x14) == (0x10000u | 0x100000u | 0x10000000u));  // cross, start, extra 1
    wr32(buf.data() + 0x5C, 2), wr32(buf.data() + 0xC, LgDev::kHandle);
    CHECK(call(0xE) == 0 && static_cast<int16_t>(rd16(recv.data() + 0x70 + 0x18 + 2)) == -16384);
    wr32(buf.data() + 0x5C, 0);

    // Force: the game's condition (its centring spring) and a sine bump, as tbg2 downloads them.
    CHECK(lg.force() == tokyobus::WheelForce{});
    std::fill(buf.begin() + 0x70, buf.begin() + 0xAC, uint8_t{0});
    buf[0x70] = 7;
    wr32(buf.data() + 0x74, 0xFFFFFFFF);  // forever
    wr32(buf.data() + 0x70 + 0x14, 0x80), wr32(buf.data() + 0x70 + 0x18, 0x80);  // coefficients
    wr32(buf.data() + 0x70 + 0x1C, 0xFF), wr32(buf.data() + 0x70 + 0x20, 0xFF);  // saturations
    CHECK(call(0x7) == 0);
    const uint32_t spring = rd32(recv.data() + 0x18);
    std::fill(buf.begin() + 0x70, buf.begin() + 0xAC, uint8_t{0});
    buf[0x70] = 3;
    wr32(buf.data() + 0x74, 500), wr32(buf.data() + 0x70 + 0xC, 255), wr32(buf.data() + 0x70 + 0x10, 90);
    wr32(buf.data() + 0x70 + 0x18, 90), wr32(buf.data() + 0x70 + 0x28, 400);  // phase 90: starts at its peak
    CHECK(call(0x7) == 0);
    const uint32_t sine = rd32(recv.data() + 0x18);
    CHECK(sine != spring);
    CHECK(lg.force() == tokyobus::WheelForce{});  // not started
    wr32(buf.data() + 0x18, spring);
    CHECK(call(0x8) == 0);
    wr32(buf.data() + 0x18, sine);
    CHECK(call(0x8) == 0);
    tokyobus::WheelForce f = lg.force();
    CHECK(f.spring_active && std::abs(f.spring - 128.0f / 255.0f) < 1e-4f && f.spring_saturation == 1.0f);
    CHECK(f.constant_active && std::abs(f.constant - 90.0f / 255.0f) < 0.01f);
    ee.clock += kEeHz;  // a second: the bump is over, the spring stays
    f = lg.force();
    CHECK(f.spring_active && !f.constant_active && f.constant == 0.0f);
    wr32(buf.data() + 0x18, spring);
    CHECK(call(0x9) == 0);
    CHECK(lg.force() == tokyobus::WheelForce{});
    CHECK(call(0xA) == 0 && call(0x8) == LgDev::kBadParameter);  // destroyed

    // The wheel goes: the hint again, and the device with it.
    lg.set_input({});
    ee.iop->vsync();
    CHECK(ee.r32(kHint) == 1);
    wr32(buf.data() + 8, LgDev::kHandle);
    CHECK(call(0x6) & 0x80000000u);
    CHECK(call(0x11) == 0);
}

// tbg2's libkernl "3000" fileio: requests accepted at once, results by SIF command 0x80000011 into the completion
// area; rom0:ROMVER for libgraph's date check.
void test_fileio_3000(const fs::path& iso) {
    Config cfg;
    cfg.game = Game::kTbg2;
    cfg.disc = iso;
    FakeEe ee(cfg);
    ee.boot();
    const auto fio = ee.bind(0x80000001);
    constexpr uint32_t kArea = 0x00209A00, kResult = 0x00170000;
    auto r = ee.call(fio, 0xFF, words({kArea}, 0x10), 8);
    CHECK(std::memcmp(r.data(), "3000", 4) == 0 && rd32(r.data() + 4) == 0);
    auto request = [&](uint32_t fn, std::vector<uint8_t> send) {
        wr32(send.data(), 0x33), wr32(send.data() + 4, kResult), wr32(send.data() + 8, 4);
        ee.got.clear();
        const auto ack = ee.call(fio, fn, send, 4);
        CHECK(rd32(ack.data()) == 1);
        bool completed = false;
        for (const auto& p : ee.got) completed = completed || rd32(p.data() + 8) == 0x80000011;
        CHECK(completed);
        CHECK(ee.r32(kArea) == 0x33 && ee.r32(kArea + 4) == fn && ee.r32(kArea + 8) == kResult);
        return static_cast<int32_t>(ee.r32(kArea + 0x10));
    };
    std::vector<uint8_t> o(0x418);
    wr32(o.data() + 0xC, 1);
    put_str(o, 0x14, "rom0:ROMVER");
    const int32_t rom = request(0, o);
    CHECK(rom >= 0);
    const int32_t n = request(2, words({0, 0, 0, static_cast<uint32_t>(rom), 0x00180000, 64}, 0x20));
    CHECK(n == 16 && std::memcmp(ee.ram.data() + 0x00180000, "0170JC20030206\n", 15) == 0);
    CHECK(request(1, words({0, 0, 0, static_cast<uint32_t>(rom)}, 0x14)) == 0);
    put_str(o, 0x14, "cdrom0:\\DATA.BIN;1");
    const int32_t fd = request(0, o);
    CHECK(fd >= 0);
    CHECK(request(4, words({0, 0, 0, static_cast<uint32_t>(fd), 2, 2}, 0x1C)) == 5002 - 0);
    CHECK(request(4, words({0, 0, 0, static_cast<uint32_t>(fd), 4000, 0}, 0x1C)) == 4000);
    CHECK(request(2, words({0, 0, 0, static_cast<uint32_t>(fd), 0x00190000, 2000}, 0x20)) == 1000);
    CHECK(ee.ram[0x00190000 + 999] == static_cast<uint8_t>(4999 * 7));
    CHECK(request(1, words({0, 0, 0, static_cast<uint32_t>(fd)}, 0x14)) == 0);
    CHECK(request(1, words({0, 0, 0, static_cast<uint32_t>(fd)}, 0x14)) < 0);
}

// The cdvd calls found at boot: tbg2's sceCdDiskReady (0x8000059C), tbg1's 0x80000596, tbg1's sceCdReadChain.
void test_cdvd_extras(const fs::path& iso) {
    Config cfg;
    cfg.disc = iso;
    FakeEe ee(cfg);
    ee.boot();
    std::vector<uint8_t> recv(4);
    ee.iop->rpc_call(0x8000059C, 0, words({0}, 4), recv);
    CHECK(rd32(recv.data()) == 2);
    std::vector<uint8_t> none;
    std::vector<uint8_t> nothing;
    ee.iop->rpc_call(0x80000596, 1, none, nothing);
    // ReadChain: two links, one into IOP memory (bit 0), then the end.
    const auto ncmd = ee.bind(0x80000595);
    auto chain = words({22, 1, 0x001A0000, 23, 1, 0x00030001, 0xFFFFFFFF}, 0x314);
    bool late = false;
    ee.call(ncmd, 0xF, chain, 0, &late);
    CHECK(late);
    CHECK(ee.ram[0x001A0000 + 100] == static_cast<uint8_t>(100 * 7));
    CHECK(ee.iop->iop_ptr(0x00030000, 4)[4] == static_cast<uint8_t>((kSectorSize + 4) * 7));
}

// For the sound modules: SIF DMA watches, EE writes from another thread, later and with a command.
void test_sound_hooks() {
    FakeEe ee(Config{});
    ee.boot();
    uint32_t seen_at = 0, seen_size = 0;
    ee.iop->watch_dma(0x00040000, 0x00040400, [&](uint32_t at, uint32_t size) { seen_at = at, seen_size = size; });
    std::memcpy(ee.ram.data() + 0x00110000, "watched!", 8);
    auto dma = [&] {  // one transfer, data only (sceSifSetDma as LIBSND2's EE side sends its command buffer)
        ee.w32(FakeEe::kList, 0x00110000), ee.w32(FakeEe::kList + 4, 0x00040010), ee.w32(FakeEe::kList + 8, 8);
        ee.w32(FakeEe::kList + 12, 0);
        ee.iop->sif_set_dma(FakeEe::kList, 1);
    };
    dma();
    CHECK(seen_at == 0x00040010 && seen_size == 8);
    CHECK(std::memcmp(ee.iop->iop_ptr(0x00040010, 8), "watched!", 8) == 0);
    seen_at = 0;
    ee.iop->unwatch_dma(0x00040000);
    dma();
    CHECK(seen_at == 0);

    const uint8_t bytes[4] = {1, 2, 3, 4};
    std::thread([&] { ee.iop->ee_write_async(0x00300000, bytes); }).join();
    CHECK(ee.r32(0x00300000) == 0);  // not before the IOP's next poll
    ee.iop->poll();
    CHECK(ee.r32(0x00300000) == 0x04030201);
    uint8_t back[4] = {};
    std::thread([&] { ee.iop->iop_write_async(0x00050000, bytes), ee.iop->iop_read_async(0x00050000, back); }).join();
    CHECK(std::memcmp(back, bytes, 4) == 0);

    ee.iop->ee_write_later(0x00300010, bytes, 1000);
    ee.iop->poll();
    CHECK(ee.r32(0x00300010) == 0);
    ee.clock += 1000;
    ee.iop->poll();
    CHECK(ee.r32(0x00300010) == 0x04030201);

    ee.got.clear();
    ee.iop->send_command(0x80000013, std::vector<uint8_t>{9, 0, 0, 0}, 0, {{0x00300020, {5, 6, 7, 8}}});
    const auto p = ee.wait(0x80000013);
    CHECK(!p.empty() && p.size() >= 0x14 && p[0x10] == 9 && ee.r32(0x00300020) == 0x08070605);
}

// tbg1 and tbg2's pad mode: the wheel as the DualShock 2.
void test_wheel_pad() {
    FakeEe ee(Config{});
    ee.boot();
    ee.iop->load_module("cdrom0:\\MODULES\\PADMAN.IRX", "");
    const auto pad = ee.bind(0x80000100);
    constexpr uint32_t kPadBuf = 0x00200000;
    ee.call(pad, 1, words({0x01, 0, 0, 0, kPadBuf}, 0x80), 0x80);
    ee.call(pad, 1, words({0x06, 0, 0, 1, 3}, 0x80), 0x80);
    ee.call(pad, 1, words({0x0A, 0, 0, 0xFFF}, 0x80), 0x80);
    tokyobus::WheelState w;
    w.connected = true;
    w.steering = 1.0f;
    w.accelerator = 0.5f;
    ee.iop->pads().set_input(0, tokyobus::PadState{});
    ee.iop->pads().set_wheel(0, w);
    ee.iop->vsync();
    const uint32_t f0 = ee.r32(kPadBuf + Pads::kFrame), f1 = ee.r32(kPadBuf + 0x80 + Pads::kFrame);
    const uint32_t h = kPadBuf + (f0 < f1 ? 0x80u : 0u);
    CHECK(ee.ram[h + 1] == 0x79);
    CHECK(ee.ram[h + 6] == 255);                                                  // left stick x: full right
    CHECK(!((ee.ram[h + 2] | ee.ram[h + 3] << 8) & tokyobus::kPs2Circle));        // circle held (active low)
    CHECK(ee.ram[h + 8 + tokyobus::kPressCircle] > 120 && ee.ram[h + 8 + tokyobus::kPressCircle] < 135);
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path work = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "iop_test_work";
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work);
    const fs::path iso = make_iso(work);
    CHECK(module_name_of("cdrom0:\\MODULES\\PADMAN.IRX;1") == "PADMAN");
    CHECK(module_name_of("rom0:SIO2MAN") == "SIO2MAN");
    test_disc(iso);
    test_protocol(iso, work);
    test_memcard(work);
    test_lgdev();
    test_fileio_3000(iso);
    test_cdvd_extras(iso);
    test_sound_hooks();
    test_wheel_pad();
    if (failures) {
        std::fprintf(stderr, "iop_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("iop_test: all passed\n");
    return 0;
}
