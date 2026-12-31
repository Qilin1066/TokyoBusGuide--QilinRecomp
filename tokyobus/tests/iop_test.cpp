// The native IOP (iop.hpp) against a fake EE that speaks the SIF command protocol as the games' libkernel does
// (packets through sceSifSetDma to the IOP's command buffer, answers into its receive buffer one per channel 5
// interrupt), a synthetic ISO 9660 image for cdvd and fileio, and a memory card folder.
// Usage: iop_test <work folder> (made and emptied by the test).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "cdvd.hpp"
#include "disc_wait.hpp"
#include "iop.hpp"
#include "iop_lgdev.hpp"
#include "memcard.hpp"
#include "pad.hpp"
#include "qilin/host/writes_under_way.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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

    // The host thread's work is waited for at each answer's time (Config::host_wait), so the tests' answers come when
    // they would whatever the host's speed; test_host_thread runs it without.
    explicit FakeEe(Config config, bool host_wait = true) {
        config.host_wait = host_wait;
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
    void send_call(const Client& c, uint32_t fn, const std::vector<uint8_t>& data, uint32_t recv_size) {
        if (!data.empty()) std::memcpy(ram.data() + kSend, data.data(), data.size());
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
    }

    std::vector<uint8_t> call(const Client& c, uint32_t fn, const std::vector<uint8_t>& data, uint32_t recv_size,
                              bool* delivered_late = nullptr) {
        send_call(c, fn, data, recv_size);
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
    for (unsigned i = 0; i < 4; ++i) {
        r[2 + i] = r[9 - i] = static_cast<uint8_t>(lsn >> (8 * i));
        r[10 + i] = r[17 - i] = static_cast<uint8_t>(size >> (8 * i));
    }
    const uint8_t date[7] = {101, 7, 4, 12, 30, 15, 36};  // 2001-07-04 12:30:15
    std::memcpy(r + 18, date, 7);
    r[25] = dir ? 2 : 0;
    r[32] = static_cast<uint8_t>(name.size());
    std::memcpy(r + 33, name.data(), name.size());
    off += len;
}

fs::path make_iso(const fs::path& dir, bool raw_mode2 = false) {
    std::vector<uint8_t> img(30 * kSectorSize);
    auto sec = [&](uint32_t n) { return img.data() + n * kSectorSize; };
    std::memcpy(sec(16) + 1, "CD001", 5);
    sec(16)[6] = 1;  // boot record followed by the primary descriptor
    uint8_t* pvd = sec(17);
    pvd[0] = 1;
    std::memcpy(pvd + 1, "CD001", 5);
    pvd[6] = 1;
    pvd[129] = pvd[130] = 8;
    wr32(pvd + 80, 30);
    std::vector<uint8_t> root(kSectorSize), mods(kSectorSize);
    size_t off = 0;
    dir_record(root, off, 20, kSectorSize, true, std::string(1, '\0'));
    dir_record(root, off, 20, kSectorSize, true, std::string(1, '\1'));
    dir_record(root, off, 22, 5000, false, "DATA.BIN;1");
    dir_record(root, off, 29, 13, false, "DATA.BIN;2");
    dir_record(root, off, 21, kSectorSize, true, "MODULES");
    off = 0;
    dir_record(mods, off, 21, kSectorSize, true, std::string(1, '\0'));
    dir_record(mods, off, 20, kSectorSize, true, std::string(1, '\1'));
    dir_record(mods, off, 25, 100, false, "PADMAN.IRX;1");
    dir_record(mods, off, 25, 100, false, "NOVER.BIN");  // written without a version
    size_t poff = 156 - 0;
    std::vector<uint8_t> rootrec(kSectorSize);
    off = 0;
    dir_record(rootrec, off, 19, kSectorSize, true, std::string(1, '\0'));
    rootrec[1] = 1;
    std::memcpy(pvd + poff, rootrec.data(), 34);
    sec(18)[0] = 255;
    std::memcpy(sec(18) + 1, "CD001", 5);
    sec(18)[6] = 1;
    std::memcpy(sec(20), root.data(), kSectorSize);
    std::memcpy(sec(21), mods.data(), kSectorSize);
    for (uint32_t i = 0; i < 5000; ++i) sec(22)[i] = static_cast<uint8_t>(i * 7);
    const fs::path p = dir / (raw_mode2 ? "disc.bin" : "disc.iso");
    std::ofstream file(p, std::ios::binary);
    if (raw_mode2) {
        std::array<uint8_t, 2352> sector{};
        std::fill_n(sector.begin() + 1, 10, uint8_t{0xff});
        sector[15] = 2;
        for (std::size_t offset = 0; offset < img.size(); offset += kSectorSize) {
            std::copy_n(img.data() + offset, kSectorSize, sector.data() + 24);
            file.write(reinterpret_cast<const char*>(sector.data()), static_cast<std::streamsize>(sector.size()));
        }
    } else {
        file.write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
    }
    return p;
}

// The disc image away for a while (its drive asleep, unplugged): the read waits, is asked about, and gets its bytes from the
// same disc when it is back; another disc in its place doesn't count. (disc_wait.hpp; the folder stands in for the drive.)
void test_disc_away(const fs::path& work) {
    using namespace std::chrono_literals;
    const auto soon = [](const auto& f) {
        for (const auto until = std::chrono::steady_clock::now() + 20s; std::chrono::steady_clock::now() < until; std::this_thread::sleep_for(1ms))
            if (f()) return true;
        return false;
    };
    {
        tokyobus::DiscWait wait(5ms, 1ms);
        CHECK(!wait.read([] { return false; }) && !wait.trouble());  // nobody to ask: given up
        int tries = 0;
        CHECK(wait.read([&] { return ++tries == 2; }) && tries == 2);
        wait.ask_player();
        std::atomic<bool> there{false}, got{false}, done{false};
        std::thread reader([&] { got = wait.read([&] { return there.load(); }), done = true; });
        CHECK(soon([&] { return wait.wanted(); }) && wait.trouble());
        wait.again();
        std::this_thread::sleep_for(20ms);
        CHECK(!done && soon([&] { return wait.wanted(); }));  // too early: asked again
        there = true;
        wait.again();
        reader.join();
        CHECK(got && !wait.wanted() && !wait.trouble());
        // The game ended while a thread waits that has saves to write yet: let go, without its bytes.
        std::thread last([&] {
            tokyobus::DiscWait::goes_on();
            got = wait.read([] { return false; });
        });
        CHECK(soon([&] { return wait.wanted(); }));
        while (wait.wanted()) wait.end(), std::this_thread::sleep_for(1ms);
        last.join();
        CHECK(!got && wait.ended() && wait.gave_up());
        // A disc that can be read still is, as the game ends: the thread that reads may hold what the end waits for.
        std::thread fine([&] {
            tokyobus::DiscWait::goes_on();
            got = wait.read([] { return true; });
        });
        fine.join();
        CHECK(got && !wait.trouble());
    }
    {
        // The first reading of all is no trouble by itself. One the system doesn't answer is, though nothing has failed.
        tokyobus::DiscWait wait(20ms, 1ms);
        bool troubled = true;
        CHECK(wait.read([&] { return troubled = wait.trouble(), true; }) && !troubled && !wait.gave_up());
        {
            const tokyobus::DiscWait::Reading hangs(wait);
            CHECK(!wait.trouble() && soon([&] { return wait.trouble(); }));
        }
        CHECK(!wait.trouble());
    }
    {
        // Begun before there was a window to ask in, and still failing when there is one: asked, not given up.
        tokyobus::DiscWait wait(200ms, 1ms);
        std::atomic<bool> there{false}, got{false};
        std::thread reader([&] { got = wait.read([&] { return there.load(); }); });
        CHECK(soon([&] { return wait.trouble(); }));
        wait.ask_player();
        CHECK(soon([&] { return wait.wanted(); }));
        there = true;
        wait.again();
        reader.join();
        CHECK(got);
    }
    const fs::path drive = work / "drive";
    fs::create_directories(drive);
    const fs::path iso = make_iso(drive), aside = drive / "aside.iso";
    Disc d;
    CHECK(d.open(iso));
    std::vector<uint8_t> want(kSectorSize), got(kSectorSize);
    CHECK(d.try_read(22, 1, want.data()));
    // (Before each cut a read from the image's start: the C library may keep the last piece read, macOS's does, and
    // answer from it without looking at the file.)
    CHECK(d.try_read(0, 1, got.data()));
    // Cut short under the open file: the read fails, and works once the whole image is back.
    fs::copy_file(iso, aside);
    fs::resize_file(iso, 20 * kSectorSize);
    std::thread back([&] {
        std::this_thread::sleep_for(300ms);
        const auto whole = fs::file_size(aside);
        std::ifstream from(aside, std::ios::binary);
        std::vector<char> bytes(whole);
        from.read(bytes.data(), static_cast<std::streamsize>(whole));
        std::fstream(iso, std::ios::in | std::ios::out | std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(whole));
    });
    CHECK(d.try_read(22, 1, got.data()) && got == want);
    back.join();
    CHECK(d.try_read(0, 1, got.data()));
    // Another disc of the same size in its place: not read from.
    fs::resize_file(iso, 20 * kSectorSize);
    std::thread swap([&] {
        std::this_thread::sleep_for(300ms);
        {
            std::fstream other(iso, std::ios::in | std::ios::out | std::ios::binary);
            other.seekp(17 * kSectorSize + 40);
            other.write("ANOTHER", 7);
        }
        fs::resize_file(iso, 30 * kSectorSize);
    });
    CHECK(!d.try_read(22, 1, got.data()));
    swap.join();
    CHECK(!d.try_read(29, 2, got.data()));  // past the end: at once
}

// The game closed while the host thread's work waits for the disc: the call it was for is never answered (told of the failure, a
// sound module stopped the closing program with an error), and work queued behind it, a save, is still done. The last test:
// the program's own wait has ended after it.
void test_end_without_disc() {
    static constexpr uint32_t kRead = 0x0BAD0003, kSave = 0x0BAD0004;
    Config cfg;
    FakeEe ee(cfg, false);
    std::atomic<bool> saved{false};
    bool told = false;
    ee.iop->add_server({kRead, 0x40, [&](RpcCall& c) {
                            c.host_then([](HostTask&) { return tokyobus::disc_wait().read([] { return false; }); },
                                        [&](std::span<uint8_t>, bool) { told = true; });
                        }, "test"});
    ee.iop->add_server({kSave, 0x40, [&](RpcCall& c) { c.host_then([&](HostTask&) { return saved = true, true; }, {}); }, "test"});
    ee.boot();
    const auto read = ee.bind(kRead), save = ee.bind(kSave);
    tokyobus::disc_wait().ask_player();
    ee.send_call(read, 0, {}, 4);
    ee.send_call(save, 0, {}, 4);
    ee.clock += 1'000'000;
    CHECK(!ee.pump() && !saved);
    for (int k = 0; k < 200 && !ee.iop->wait_host_done(std::chrono::milliseconds(50)); ++k) tokyobus::disc_wait().end();
    CHECK(saved && ee.iop->host_tasks_pending() == 0);
    CHECK(!ee.pump() && !ee.pump() && !told);
    const auto due = ee.iop->next_due();
    CHECK(due && *due > ee.clock);  // (nor does it keep the clock's thread busy)
}

void test_disc(const fs::path& iso) {
    Disc d;
    CHECK(d.open(iso));
    CHECK(d.sectors() == 30);
    const auto root = d.find("/");
    CHECK(root.has_value());
    if (root) {
        auto short_dir = *root;
        short_dir.size = 68;  // just the two dot entries of the same extent
        CHECK(d.list(short_dir).empty());
        CHECK(d.list(*root).size() == 3);
    }
    // The root's zero padding skips to the next sector while a partial final record is invalid.
    if (root) {
        auto two_sectors = *root;
        two_sectors.size = 2 * kSectorSize;
        CHECK(d.list(two_sectors).size() == 5);  // the root's three and the next sector's two files
        two_sectors.size = kSectorSize + 69;
        CHECK(d.list(two_sectors).empty());
    }
    const auto f = d.find("cdrom0:\\data.bin;1");
    CHECK(f && f->lsn == 22 && f->size == 5000 && !f->directory);
    const auto f2 = d.find("cdrom0:\\DATA.BIN;2");
    CHECK(f2 && f2->lsn == 29 && f2->size == 13 && f2->version == 2);
    CHECK(!d.find("cdrom0:\\DATA.BIN;3") && !d.find("cdrom0:\\DATA.BIN;1/other"));
    const auto m = d.find("\\MODULES\\PADMAN.IRX");
    CHECK(m && m->lsn == 25);
    CHECK(d.find("\\MODULES\\NOVER.BIN;1") && d.find("cdrom0:\\MODULES\\NOVER.BIN") && !d.find("\\MODULES\\NOVER.BIN;2"));
    CHECK(!d.find("\\NOPE.BIN"));
    CHECK(!d.find("\\DATA.BIN\\X"));
    CHECK(!d.find("\\DATA.BIN\\"));
    CHECK(d.find("\\MODULES\\") && d.find("\\MODULES\\")->directory);
    CHECK(!d.open(iso.parent_path() / "missing-disc.iso") && !d.is_open() && d.sectors() == 0);
    CHECK(d.open(iso) && d.sectors() == 30 && d.find("DATA.BIN"));
    const fs::path invalid = iso.parent_path() / "invalid-disc.iso";
    {
        const std::string empty_sectors(kSectorSize * 17, '\0');
        std::ofstream(invalid, std::ios::binary).write(empty_sectors.data(), static_cast<std::streamsize>(empty_sectors.size()));
    }
    CHECK(!d.open(invalid) && !d.is_open() && d.sectors() == 0);
    const fs::path truncated = iso.parent_path() / "truncated-disc.iso";
    fs::copy_file(iso, truncated);
    fs::resize_file(truncated, kSectorSize * 19);
    CHECK(!d.open(truncated) && !d.is_open() && d.sectors() == 0);
    {
        std::fstream bad(invalid, std::ios::in | std::ios::out | std::ios::binary | std::ios::trunc);
        std::ifstream original(iso, std::ios::binary);
        bad << original.rdbuf();
        bad.seekp(17 * kSectorSize + 156 + 9);
        bad.put(18);  // only the big-endian copy of the root extent disagrees
        CHECK(bad.good());
    }
    CHECK(!d.open(invalid) && !d.is_open() && d.sectors() == 0);
    CHECK(d.open(iso) && d.sectors() == 30 && d.find("DATA.BIN"));
    // A read longer than one piece (Disc::try_read lets its lock go every 64 sectors): every byte in its place, from an
    // odd start across three pieces' edges; the end still refused.
    const fs::path big = iso.parent_path() / "big-disc.iso";
    {
        std::ifstream original(iso, std::ios::binary);
        std::ofstream out(big, std::ios::binary | std::ios::trunc);
        out << original.rdbuf();
        std::vector<char> more(size_t{200} * kSectorSize);
        for (size_t i = 0; i < more.size(); ++i) more[i] = static_cast<char>((i / kSectorSize) * 31 + i % 251);
        out.write(more.data(), static_cast<std::streamsize>(more.size()));
    }
    CHECK(d.open(big) && d.sectors() == 230);
    {
        std::vector<uint8_t> got(size_t{150} * kSectorSize);
        CHECK(d.try_read(33, 150, got.data()));
        bool same = true;
        for (size_t i = 0; i < got.size(); ++i) {
            const size_t at = size_t{3} * kSectorSize + i;  // (byte `at` of the added sectors)
            same = same && got[i] == static_cast<uint8_t>((at / kSectorSize) * 31 + at % 251);
        }
        CHECK(same);
        CHECK(!d.try_read(200, 31, got.data()) && d.try_read(200, 30, got.data()));
    }
    CHECK(d.open(iso) && d.sectors() == 30);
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
    const auto scmd = ee.bind(0x80000593);
    constexpr uint32_t progress = 0x00150020;
    wr32(rd.data() + 0x14, progress);
    ee.w32(progress, 0xAAAAAAAA);
    ee.send_call(ncmd, 1, rd, 0);
    CHECK(!ee.pump() && ee.r32(progress) == 0xAAAAAAAA);
    CHECK(!ee.wait(kCmdRpcEnd, kCmdRpcCall).empty());
    CHECK(ee.r32(progress) == 3 * kSectorSize);
    // (Raw-sector reads and reads past the image's end stop the game: the fatal cases below.)
    ee.call(ncmd, 5, words({30}, 4), 0);
    CHECK(rd32(ee.call(scmd, 4, {}, 4).data()) == 0x20);
    ee.call(ncmd, 5, words({29}, 4), 0);
    CHECK(rd32(ee.call(scmd, 4, {}, 4).data()) == 0);

    // fileio: cdrom0: open, seek, read, close.
    const auto fio = ee.bind(0x80000001);
    std::vector<uint8_t> o(0x408);
    wr32(o.data(), 1);
    put_str(o, 8, "cdrom0:\\DATA.BIN;1");
    r = ee.call(fio, 0, o, 4);
    const uint32_t fd = rd32(r.data());
    CHECK(static_cast<int32_t>(fd) >= 0);
    constexpr uint32_t kReadArea = 0x00160000;
    ee.w32(kReadArea, 0xAABBCCDD);
    r = ee.call(fio, 2, words({fd, kReadArea, 12, 0x80000000 | kReadArea}, 0x10), 4);
    CHECK(static_cast<int32_t>(rd32(r.data())) == -14 && ee.r32(kReadArea) == 0xAABBCCDD);
    r = ee.call(fio, 4, words({fd, 0, 1}, 0xC), 4);
    CHECK(rd32(r.data()) == 0);
    r = ee.call(fio, 4, words({fd, 4000, 0}, 0xC), 4);
    CHECK(rd32(r.data()) == 4000);
    r = ee.call(fio, 2, words({fd, 0x00160000, 2000, 0x00170000}, 0x10), 4, &late);
    CHECK(late && rd32(r.data()) == 1000 && ee.ram[0x00160000 + 999] == static_cast<uint8_t>(4999 * 7));
    r = ee.call(fio, 2, words({fd, 0x00160000, 400000, 0x00170000}, 0x10), 4, &late);
    CHECK(!late && rd32(r.data()) == 0);
    r = ee.call(fio, 1, words({fd}, 4), 4);
    CHECK(rd32(r.data()) == 0);
    std::vector<uint8_t> o2(0x408);
    wr32(o2.data(), 1);
    put_str(o2, 8, "host0:DATA\\X");
    r = ee.call(fio, 0, o2, 4);
    CHECK(static_cast<int32_t>(rd32(r.data())) < 0);

    for (const char* path : {"DATA.BIN", "pfs0:DATA.BIN"}) {
        put_str(o2, 8, path);
        CHECK(static_cast<int32_t>(rd32(ee.call(fio, 0, o2, 4).data())) == -19);
    }
    put_str(o2, 8, "rom0:ROMVER");
    wr32(o2.data(), 2);
    CHECK(static_cast<int32_t>(rd32(ee.call(fio, 0, o2, 4).data())) == -13);
    wr32(o2.data(), 1);
    CHECK(rd32(ee.call(fio, 0, o2, 4).data()) == fd);  // the lowest available descriptor is reused
    CHECK(rd32(ee.call(fio, 1, words({fd}, 4), 4).data()) == 0);

    const auto fileio = [&](uint32_t fn, const std::vector<uint8_t>& send) {
        return static_cast<int32_t>(rd32(ee.call(fio, fn, send, 4).data()));
    };
    CHECK(fileio(0, words({1, 0}, 8)) == -22);
    CHECK(fileio(4, words({fd, 42}, 8)) == -22);
    for (const char* path : {"rom1:ROMVER", "cdrom12:\\DATA.BIN;1"}) {
        put_str(o2, 8, path);
        CHECK(fileio(0, o2) == -19);
    }
    for (const char* path : {"rom0:ROMVER", "cdrom0:\\DATA.BIN;1"}) {
        put_str(o2, 8, path);
        for (const uint32_t flag : {0x100u, 0x200u, 0x400u, 0x800u}) {
            wr32(o2.data(), 1 | flag);
            CHECK(fileio(0, o2) == -13);
        }
    }
    wr32(o2.data(), 1);
    const uint32_t readable = static_cast<uint32_t>(fileio(0, o2));
    CHECK(readable == fd);
    CHECK(fileio(2, words({readable, 0x01FFFFFC, 8, 0}, 16)) == -14);
    CHECK(fileio(2, words({readable, 0x00160000, 8, 0x01FFFFFC}, 16)) == -14);
    CHECK(fileio(2, words({readable, 0x00160000, UINT32_MAX, 0}, 16)) == -22);
    CHECK(fileio(4, words({readable, 0, 1}, 12)) == 0);
    CHECK(fileio(2, words({readable, 0xFFFFFFFF, 0, 0}, 16)) == 0);
    CHECK(fileio(1, words({readable}, 4)) == 0);

    put_str(o2, 8, "tty00:");
    const uint32_t tty_ro = static_cast<uint32_t>(fileio(0, o2));
    CHECK(fileio(3, words({tty_ro, 0, 0, 0}, 16)) == -9);
    CHECK(fileio(1, words({tty_ro}, 4)) == 0);
    wr32(o2.data(), 2);
    const uint32_t tty = static_cast<uint32_t>(fileio(0, o2));
    CHECK(tty == fd);
    auto tty_write = words({tty, 0x0016000D, 7, 3}, 32);
    std::memcpy(tty_write.data() + 16, "SIF", 3);
    std::memcpy(ee.ram.data() + 0x0016000D, "BADtail", 7);
    CHECK(fileio(3, tty_write) == 7);
    wr32(tty_write.data() + 4, UINT32_MAX);
    wr32(tty_write.data() + 8, 3);
    CHECK(fileio(3, tty_write) == 3);  // all the data was supplied inline
    wr32(tty_write.data() + 0xC, 4);
    CHECK(fileio(3, tty_write) == -22);
    CHECK(fileio(3, words({tty, UINT32_MAX, 0, 0}, 16)) == 0);
    CHECK(fileio(3, words({tty, 0x01FFFFFC, 8, 0}, 16)) == -14);
    CHECK(fileio(1, words({tty}, 4)) == 0);

    // The IOP heap.
    const uint32_t a = ee.iop->heap_alloc(1000), b = ee.iop->heap_alloc(1000);
    CHECK(a >= kIopHeapBase && b == a + 1024);  // (padman took its actuator records first)
    CHECK(ee.iop->heap_free(a) == 0);
    CHECK(ee.iop->heap_alloc(512) == a);
    const auto heap = ee.bind(0x80000003);
    CHECK(rd32(ee.call(heap, 1, words({UINT32_MAX}, 4), 4).data()) == 0);
    CHECK(rd32(ee.call(heap, 2, words({b}, 4), 4).data()) == 0);
    CHECK(static_cast<int32_t>(rd32(ee.call(heap, 2, words({b}, 4), 4).data())) == -1);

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
    constexpr uint32_t old_async = 0x001B1000;
    const uint8_t old_value[] = {0xAA};
    ee.iop->ee_write_async(old_async, old_value);
    ee.send(kCmdReset, reset);
    CHECK(!ee.pump() && ee.ram[old_async] == 0);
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

    ee.w32(0, 0xDEADBEEF);
    ee.w32(0x90, 0xDEADBEEF);
    CHECK(call(1, words({0, 0, 0, 1, 1, 1, 0, 0}, 0x30)) == kMcOk);
    CHECK(ee.r32(0) == 0xDEADBEEF && ee.r32(0x90) == 0xDEADBEEF);
    CHECK(call(1, words({0, 0, 1, 1, 1, 1, 0, kRecord}, 0x30)) == kMcNoCard);
    auto no_slot = name(0, 0x40, "/NO-SLOT");
    wr32(no_slot.data() + 4, 1);
    CHECK(call(2, no_slot) == kMcNoCard);
    CHECK(call(0xD, name(0, 1, "/*", 0x00240000, 8)) == kMcNoEntry);
    CHECK(call(2, name(0, 0x40, "/BISLPM-65982")) == kMcOk);
    CHECK(call(2, name(0, 0x40, "/BISLPM-65982")) == kMcNoEntry);
    CHECK(call(0xD, name(0, 0xABCD0000, "/*", 0x00240000, 8)) == 1);
    CHECK(ee.r32(0x00240010) == 0 && rd16(ee.ram.data() + 0x00240014) == 0x8427);
    const int32_t fd = call(2, name(0, 0x200 | 3, "/BISLPM-65982/SAVE.DAT"));
    CHECK(fd >= 0);
    // Write 3000 bytes: 5 in the request's head, the rest from EE memory.
    for (uint32_t i = 0; i < 3000; ++i) ee.ram[0x00210000 + i] = static_cast<uint8_t>(i * 13);
    auto w = words({static_cast<uint32_t>(fd), 0, 0, 2995, 0, 5, 0x00210005, 0}, 0x30);
    std::memcpy(w.data() + 0x20, ee.ram.data() + 0x00210000, 5);
    CHECK(call(6, w) == 3000);
    CHECK(call(4, words({static_cast<uint32_t>(fd), 0, 0, 0, 10, 0}, 0x30)) == 10);
    CHECK(call(4, words({static_cast<uint32_t>(fd), 0, 0, 0, 2, 3}, 0x30)) == 12);  // unknown origin uses current position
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
    // A new name differing only in case: on a case-insensitive disk the "new" name exists (the file itself), and the
    // rename was refused. It renames, and back.
    auto host_name = [&] {
        for (const auto& e : fs::directory_iterator(work / "cards" / "card0" / "BISLPM-65982")) return e.path().filename().string();
        return std::string();
    };
    std::memset(ee.ram.data() + 0x00250000, 0, 64);
    std::memcpy(ee.ram.data() + 0x00250000 + 0x20, "save2.dat", 10);
    CHECK(call(0xE, name(0, 0x10, "/BISLPM-65982/SAVE2.DAT", 0x00250000)) == kMcOk && host_name() == "save2.dat");
    std::memcpy(ee.ram.data() + 0x00250000 + 0x20, "SAVE2.DAT", 10);
    CHECK(call(0xE, name(0, 0x10, "/BISLPM-65982/save2.dat", 0x00250000)) == kMcOk && host_name() == "SAVE2.DAT");
    // ChDir and relative names.
    // sceMcChdir's buffer receives the directory before the change (libmc's currentDir).
    CHECK(call(0xC, name(0, 0, "/BISLPM-65982", 0x00260000)) == kMcOk);
    CHECK(std::string(reinterpret_cast<const char*>(ee.ram.data() + 0x00260000)) == "/");
    const int32_t before_rename = call(2, name(0, 1, "SAVE2.DAT"));
    CHECK(before_rename >= 0);
    std::memset(ee.ram.data() + 0x00250000, 0, 64);
    std::memcpy(ee.ram.data() + 0x00250000 + 0x20, "MOVED", 5);
    CHECK(call(0xE, name(0, 0x10, "/BISLPM-65982", 0x00250000)) == kMcOk);
    CHECK(call(5, words({static_cast<uint32_t>(before_rename), 0, 0, 16, 0, 0, 0x00220000, 0x00230000}, 0x30)) == 16);
    CHECK(call(0xC, name(0, 0, ".", 0x00260000)) == kMcOk);
    CHECK(std::string(reinterpret_cast<const char*>(ee.ram.data() + 0x00260000)) == "/MOVED");
    CHECK(call(3, words({static_cast<uint32_t>(before_rename)}, 0x30)) == kMcOk);
    CHECK(call(0xF, name(0, 0, "SAVE2.DAT")) == kMcOk);
    CHECK(call(0xF, name(0, 0, "../MOVED")) == kMcOk);
    CHECK(fs::is_empty(work / "cards" / "card0"));

    // The host's clutter in a save folder (Finder's .DS_Store and ._ files, Explorer's Thumbs.db): not listed, not
    // counted as used, and the folder deletes with it; a file the game can't name keeps the folder.
    CHECK(call(0xC, name(0, 0, "/")) == kMcOk);
    CHECK(call(2, name(0, 0x40, "/CLUTTER")) == kMcOk);
    const fs::path cluttered = work / "cards" / "card0" / "CLUTTER";
    call(1, words({0, 0, 0, 1, 1, 1, 0, kRecord}, 0x30));
    const uint32_t free_tidy = ee.r32(kRecord + 4);
    std::ofstream(cluttered / ".DS_Store", std::ios::binary) << std::string(6148, 'x');
    std::ofstream(cluttered / "._ICON.SYS", std::ios::binary) << "apple double";
    std::ofstream(cluttered / "thumbs.db", std::ios::binary) << "explorer";
    call(1, words({0, 0, 0, 1, 1, 1, 0, kRecord}, 0x30));
    const uint32_t free_cluttered = ee.r32(kRecord + 4);
    CHECK(call(0xD, name(0, 0, "/CLUTTER/*", 0x00240000, 8)) == 2);  // "." and ".." only
    CHECK(call(0x12, name(0, 0, "/CLUTTER")) == 0);                  // "." and ".." fill its cluster
    CHECK(free_cluttered == free_tidy);
    CHECK(call(0xF, name(0, 0, "/CLUTTER")) == kMcOk && !fs::exists(cluttered));
    CHECK(call(2, name(0, 0x40, "/CLUTTER")) == kMcOk);
    const std::string unnamable(40, 'L');  // longer than a card's 32-byte names
    std::ofstream(cluttered / unnamable, std::ios::binary) << "the player's";
    CHECK(call(0xD, name(0, 0, "/CLUTTER/*", 0x00240000, 8)) == 2);
    CHECK(call(0xF, name(0, 0, "/CLUTTER")) == kMcNotEmpty && fs::exists(cluttered / unnamable));
    fs::remove_all(cluttered);

    CHECK(call(0xC, name(0, 0, "/")) == kMcOk);
    const fs::path root = work / "cards" / "card0";
    const std::string max_name = std::string(28, 'N') + ".DAT";
    const auto complete_name = name(0, 0x203, "/" + max_name);
    const int32_t long_handle = call(2, complete_name);
    CHECK(long_handle >= 0 && call(3, words({static_cast<uint32_t>(long_handle)}, 0x30)) == kMcOk);
    CHECK(call(0xD, name(0, 0, "/NN*?N*.D?T", 0x00240000, 8)) == 1);
    CHECK(std::memcmp(ee.ram.data() + 0x00240020, max_name.data(), 32) == 0);

    std::vector<uint32_t> handles;
    for (int i = 0; i < 3; ++i) {
        const int32_t h = call(2, name(0, 1, "/" + max_name));
        CHECK(h == i);
        handles.push_back(static_cast<uint32_t>(h));
    }
    CHECK(call(2, name(0, 0x203, "/STILL-ABSENT")) == kMcUpLimitHandle);
    CHECK(!fs::exists(root / "STILL-ABSENT"));
    CHECK(call(3, words({handles[1]}, 0x30)) == kMcOk);
    CHECK(call(2, name(0, 1, "/" + max_name)) == static_cast<int32_t>(handles[1]));
    for (const uint32_t h : handles) CHECK(call(3, words({h}, 0x30)) == kMcOk);

    const int32_t missing = call(2, name(0, 0x203, "/REMOVED"));
    CHECK(missing >= 0 && fs::remove(root / "REMOVED"));
    CHECK(call(5, words({static_cast<uint32_t>(missing), 0, 0, 16, 0, 0, 0x00220000, 0x00230000}, 0x30)) == kMcNoEntry);
    CHECK(call(3, words({static_cast<uint32_t>(missing)}, 0x30)) == kMcDenied);

    const int32_t still_open = call(2, name(0, 1, "/" + max_name));
    CHECK(still_open >= 0);
    CHECK(call(0x10, words({0, 0, 0}, 0x30)) == kMcOk);
    CHECK(call(3, words({static_cast<uint32_t>(still_open)}, 0x30)) == kMcDenied);


    const int32_t directory = call(2, name(0, 1, "/"));
    CHECK(directory == 0);
    CHECK(call(4, words({0, 0, 0, 0, 0, 2}, 0x30)) == 2);
    CHECK(call(5, words({0}, 0x30)) == kMcDenied);
    CHECK(call(3, words({0}, 0x30)) == kMcOk);
    for (const unsigned operation : {3u, 4u, 5u, 6u, 0xAu}) CHECK(call(operation, words({UINT32_MAX}, 0x30)) == kMcDenied);

    CHECK(call(2, name(0, 0, "")) == kMcNoEntry);
    CHECK(call(2, name(0, 0x200, "/OVERWRITE")) == 0);  // creation implies writes, even without a separate write flag
    CHECK(call(2, name(0, 2, "/OVERWRITE")) == kMcDenied);
    auto first_data = words({0, 0, 0, 0, 0, 2}, 0x30);
    first_data[0x20] = 0xAB;
    first_data[0x21] = 0xCD;
    CHECK(call(6, first_data) == 2);
    CHECK(call(3, words({0}, 0x30)) == kMcOk);
    CHECK(fs::file_size(root / "OVERWRITE") == 2);
    // Created over: emptied for the handle, the save on the card until the close.
    CHECK(call(2, name(0, 0x201, "/OVERWRITE")) == 0 && fs::file_size(root / "OVERWRITE") == 2);
    CHECK(call(4, words({0, 0, 0, 0, 0, 2}, 0x30)) == 0);
    CHECK(call(4, words({0, 0, 0, 0, 0x7FFFFFFF, 0}, 0x30)) == 0x7FFFFFFF);
    CHECK(call(4, words({0, 0, 0, 0, 1, 1}, 0x30)) == 0);
    CHECK(call(3, words({0}, 0x30)) == kMcOk && fs::file_size(root / "OVERWRITE") == 0);

    // Test space accounting with a nearly full, separate card. The host creates the fixture without opening a guest handle.
    Config space_cfg;
    space_cfg.memory_cards = work / "card-space";
    const fs::path card = space_cfg.memory_cards / "card0";
    fs::create_directories(card);
    std::ofstream(card / "DATA", std::ios::binary).put('a');
    std::ofstream(card / "FILLER", std::ios::binary).close();
    fs::resize_file(card / "DATA", 700);
    FakeEe space(space_cfg);
    space.iop->load_module("cdrom0:\\MODULES\\MCSERV.IRX", "");
    auto space_call = [&](uint32_t fn, const std::vector<uint8_t>& send) {
        std::vector<uint8_t> out(0xC);
        space.iop->rpc_call(0x80000400, fn, send, out);
        return static_cast<int32_t>(rd32(out.data()));
    };
    auto& memory_card = space.iop->memory_cards();
    fs::resize_file(card / "FILLER", uint64_t(memory_card.free_clusters(0)) * 1024);
    CHECK(memory_card.free_clusters(0) == 0);
    int mutations = 0;
    memory_card.set_before_change([&] { ++mutations; return true; });
    const uint32_t data_file = static_cast<uint32_t>(space_call(2, name(0, 3, "/DATA")));
    CHECK(data_file < 3);
    CHECK(space_call(4, words({data_file, 0, 0, 0, 700, 0}, 0x30)) == 700);
    CHECK(space_call(6, words({data_file}, 0x30)) == 0 && mutations == 0);
    const auto growth = words({data_file, 0, 0, 200, 0, 0, 0x00210000}, 0x30);
    CHECK(space_call(6, growth) == 200 && fs::file_size(card / "DATA") == 700);  // pending until the close
    CHECK(space_call(4, words({data_file, 0, 0, 0, 0, 2}, 0x30)) == 900);
    // The card full: the handle is closed and its unfinished save dropped, the card's copy kept whole.
    CHECK(space_call(6, growth) == kMcFull && fs::file_size(card / "DATA") == 700 && mutations == 1);
    CHECK(space_call(3, words({data_file}, 0x30)) == kMcDenied);

    Config invalid_cfg;
    invalid_cfg.memory_cards = work / "invalid-card-root";
    fs::create_directories(invalid_cfg.memory_cards);
    const fs::path invalid_root = invalid_cfg.memory_cards / "card0";
    std::ofstream(invalid_root, std::ios::binary).put('X');
    FakeEe invalid(invalid_cfg);
    invalid.iop->load_module("cdrom0:\\MODULES\\MCSERV.IRX", "");
    std::vector<uint8_t> format_result(4);
    invalid.iop->rpc_call(0x80000400, 0x10, words({0, 0, 0}, 0x30), format_result);
    CHECK(static_cast<int32_t>(rd32(format_result.data())) == kMcDenied);
    CHECK(fs::is_regular_file(invalid_root) && fs::file_size(invalid_root) == 1);

    const fs::path quota = root / "QUOTA";
    CHECK(fs::create_directory(quota));
    std::ofstream(quota / "FILL", std::ios::binary).close();
    auto& cards = ee.iop->memory_cards();
    fs::resize_file(quota / "FILL", uint64_t(cards.free_clusters(0)) * 1024);
    CHECK(cards.free_clusters(0) == 0 && call(0x12, name(0, 0, "/QUOTA")) == 1);
    CHECK(call(2, name(0, 0x203, "/QUOTA/EMPTY")) == 0);
    CHECK(call(3, words({0}, 0x30)) == kMcOk);
    CHECK(call(2, name(0, 0x203, "/QUOTA/NO-ENTRY")) == kMcFull);
    CHECK(!fs::exists(quota / "NO-ENTRY"));
    CHECK(call(0xF, name(0, 0, "/QUOTA/EMPTY")) == kMcOk);
    fs::resize_file(quota / "FILL", fs::file_size(quota / "FILL") - 1024);
    CHECK(cards.free_clusters(0) == 1);
    CHECK(call(2, name(0, 0x40, "/QUOTA/TREE")) == kMcOk && cards.free_clusters(0) == 0);
    fs::resize_file(quota / "FILL", fs::file_size(quota / "FILL") - 1024);
    CHECK(cards.free_clusters(0) == 1 && call(0x12, name(0, 0, "/QUOTA")) == 0);
    CHECK(call(2, name(0, 0x40, "/QUOTA/NO-DIR")) == kMcFull && !fs::exists(quota / "NO-DIR"));

    CHECK(call(0x10, words({0, 0, 0}, 0x30)) == kMcOk);
    std::ofstream(root / "KEEP", std::ios::binary) << "saved";
#if defined(_WIN32)
    const HANDLE lock = CreateFileW(root.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    if (lock != INVALID_HANDLE_VALUE) {
        CHECK(call(0x10, words({0, 0, 0}, 0x30)) == kMcDenied);
        CHECK(fs::is_regular_file(root / "KEEP"));
        CloseHandle(lock);
    }

    std::ofstream(root / "A_FIRST", std::ios::binary) << "first save";
    std::ofstream(root / "Z_LAST", std::ios::binary) << "last save";
    const HANDLE nested_lock = CreateFileW((root / "Z_LAST").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(nested_lock != INVALID_HANDLE_VALUE);
    if (nested_lock != INVALID_HANDLE_VALUE) {
        const auto formatted = call(0x10, words({0, 0, 0}, 0x30));
        if (formatted == kMcDenied) {
            CHECK(fs::is_regular_file(root / "A_FIRST") && fs::is_regular_file(root / "Z_LAST"));
        } else {
            CHECK(formatted == kMcOk && fs::is_empty(root));
        }
        CloseHandle(nested_lock);
    }
#endif
    if (!fs::is_regular_file(root / "KEEP")) std::ofstream(root / "KEEP", std::ios::binary) << "saved";
    CHECK(call(2, name(0, 3, "/KEEP")) == 0);
    ee.w32(0, 0xFEEDCAFE);
    ee.w32(4, 0x11112222);
    CHECK(call(5, words({0, 0, 0, 1, 0, 0, 0x00220000, 0}, 0x30)) == 1);
    CHECK(ee.ram[0x00220000] == 's' && ee.r32(0) == 0xFEEDCAFE && ee.r32(4) == 0x11112222);
    CHECK(call(6, words({0, 0, 0, 1, 0, 0, 0}, 0x30)) == kMcDenied);
    auto invalid_head = words({0, 0, 0, 0, 0, 17}, 0x34);
    CHECK(call(6, invalid_head) == kMcDenied);
    CHECK(call(4, words({0, 0, 0, 0, 0, 1}, 0x30)) == 1 && fs::file_size(root / "KEEP") == 5);
    CHECK(call(3, words({0}, 0x30)) == kMcOk);
    CHECK(call(0xD, name(0, 0, "/*", 0, 1)) == kMcDenied);
    CHECK(call(0xD, name(0, 1, "/*", 0x00240000, 1)) == 1);
    CHECK(ee.r32(0) == 0xFEEDCAFE);
}

// A save is never written in place: the file keeps its previous contents until the game closes (or flushes) the
// handle, so a run that ends in the middle of a save (a crash, the window closed) leaves the last save whole.
void test_memcard_pending(const fs::path& work) {
    Config cfg;
    cfg.memory_cards = work / "pending-cards";
    const fs::path root = cfg.memory_cards / "card0";
    auto name = [](uint32_t flags, const std::string& n) {
        auto v = words({0, 0, flags}, 0x414);
        put_str(v, 0x14, n);
        return v;
    };
    auto head_write = [](int32_t fd, std::string_view bytes) {  // sceMcWrite with the data all in the head
        auto v = words({static_cast<uint32_t>(fd), 0, 0, 0, 0, static_cast<uint32_t>(bytes.size())}, 0x30);
        std::memcpy(v.data() + 0x20, bytes.data(), bytes.size());
        return v;
    };
    auto file_text = [](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    auto pending_files = [&] {
        size_t n = 0;
        for (const auto& e : fs::directory_iterator(cfg.memory_cards))
            if (e.path().filename().string().starts_with(".qilin-mc-pending-")) ++n;
        return n;
    };
    {
        FakeEe ee(cfg);
        ee.iop->load_module("cdrom0:\\MODULES\\MCSERV.IRX", "");
        auto call = [&](uint32_t fn, const std::vector<uint8_t>& send) {
            std::vector<uint8_t> recv(0xC);
            ee.iop->rpc_call(0x80000400, fn, send, recv);
            return static_cast<int32_t>(rd32(recv.data()));
        };
        // Names a host can't store as they are: no entry (not a path conversion that stops the program).
        CHECK(call(2, name(0x203, "/BAD\xFF" "NAME")) == kMcNoEntry);
        CHECK(call(2, name(0x203, "/\xC0\xAF" "X")) == kMcNoEntry);  // an overlong "/"
        CHECK(call(2, name(0x203, "/WHAT?")) == kMcNoEntry && call(2, name(0x40, "/A\x01")) == kMcNoEntry);
        CHECK(call(2, name(0x40, "/\xE3\x82\xBB\xE3\x83\xBC\xE3\x83\x96")) == kMcOk);  // UTF-8 is a name like any
        CHECK(fs::is_directory(root / fs::path(u8"セーブ")));
        int32_t fd = call(2, name(0x203, "/SAVE"));
        CHECK(fd == 0 && call(6, head_write(fd, "first")) == 5);
        CHECK(fs::file_size(root / "SAVE") == 0);
        CHECK(call(3, words({0}, 0x30)) == kMcOk && file_text(root / "SAVE") == "first" && pending_files() == 0);

        fd = call(2, name(0x203, "/SAVE"));
        CHECK(fd == 0 && file_text(root / "SAVE") == "first");
        CHECK(call(6, head_write(fd, "second!!")) == 8 && file_text(root / "SAVE") == "first" && pending_files() == 1);
        // Another handle reads what the game wrote, as on the card.
        const int32_t reader = call(2, name(1, "/SAVE"));
        CHECK(reader == 1);
        CHECK(call(5, words({1, 0, 0, 16, 0, 0, 0x00220000, 0}, 0x30)) == 8);
        CHECK(std::memcmp(ee.ram.data() + 0x00220000, "second!!", 8) == 0);
        CHECK(call(4, words({1, 0, 0, 0, 0, 2}, 0x30)) == 8);
        CHECK(call(3, words({1}, 0x30)) == kMcOk && file_text(root / "SAVE") == "first");
        // sceMcFlush: the writes so far are saved; the handle stays open for more.
        CHECK(call(0xA, words({0}, 0x30)) == kMcOk && file_text(root / "SAVE") == "second!!" && pending_files() == 0);
        CHECK(call(6, head_write(fd, "+more")) == 5 && file_text(root / "SAVE") == "second!!");
        // While it is pending, the listing gives the size written (13, not the 8 on the disk), and the card's free
        // space is less the clusters the pending copy has grown by.
        auto listing = words({0, 0, 0, 8, 0x00240000}, 0x414);
        put_str(listing, 0x14, "/SAVE");
        CHECK(call(0xD, listing) == 1 && ee.r32(0x00240000 + 0x10) == 13);
        constexpr uint32_t kRecord = 0x00200000;
        call(1, words({0, 0, 0, 1, 1, 1, 0, kRecord}, 0x30));
        const uint32_t free_before = ee.r32(kRecord + 4);
        CHECK(call(6, words({static_cast<uint32_t>(fd), 0, 0, 3000, 0, 0, 0x00210000, 0}, 0x30)) == 3000);  // 3013 bytes: 3 clusters
        CHECK(call(1, words({0, 0, 0, 1, 1, 1, 0, kRecord}, 0x30)) == kMcOk && ee.r32(kRecord + 4) + 2 == free_before);
        CHECK(call(0xD, listing) == 1 && ee.r32(0x00240000 + 0x10) == 3013);
        // The run ends here, the handle still open: the unfinished save is dropped.
    }
    CHECK(file_text(root / "SAVE") == "second!!" && pending_files() == 0);

    // A copy left by a run that was killed: dropped when mcserv starts, the save untouched.
    std::ofstream(cfg.memory_cards / ".qilin-mc-pending-0-9", std::ios::binary) << "torn";
    {
        FakeEe ee(cfg);
        ee.iop->load_module("cdrom0:\\MODULES\\MCSERV.IRX", "");
        CHECK(pending_files() == 0 && file_text(root / "SAVE") == "second!!");
    }

    // A format cut short between its two renames (the card moved into the format's stage, the empty one not yet in
    // its place): the card is put back when mcserv next starts, as a format that didn't happen, and the stage goes.
    const fs::path stage = cfg.memory_cards / ".qilin-mc-format-1-0";
    fs::create_directories(stage / "empty");
    fs::rename(root, stage / "previous");
    {
        FakeEe ee(cfg);
        ee.iop->load_module("cdrom0:\\MODULES\\MCSERV.IRX", "");
        CHECK(file_text(root / "SAVE") == "second!!" && !fs::exists(stage));
    }
    // One left beside a card that is there (cut short after the second rename): removed, the card untouched.
    fs::create_directories(stage / "previous");
    std::ofstream(stage / "previous" / "OLD", std::ios::binary) << "replaced";
    {
        FakeEe ee(cfg);
        ee.iop->load_module("cdrom0:\\MODULES\\MCSERV.IRX", "");
        CHECK(file_text(root / "SAVE") == "second!!" && !fs::exists(stage));
    }
}

#ifdef _WIN32
// A save another program holds without sharing it: waited for; still held, "denied" and never "no such file", and kept
// from every change until the game has read it.
void test_memcard_held(const fs::path& work) {
    Config cfg;
    cfg.memory_cards = work / "held-cards";
    const fs::path root = cfg.memory_cards / "card0", save = root / "DIR" / "SAVE";
    fs::create_directories(root / "DIR");
    std::ofstream(save, std::ios::binary) << "progress";
    FakeEe ee(cfg);
    ee.iop->load_module("cdrom0:\\MODULES\\MCSERV.IRX", "");
    std::string told;
    ee.iop->memory_cards().set_tell_player([&](const std::string& text) { told = text; });
    auto call = [&](uint32_t fn, const std::vector<uint8_t>& send) {
        std::vector<uint8_t> recv(0xC);
        ee.iop->rpc_call(0x80000400, fn, send, recv);
        return static_cast<int32_t>(rd32(recv.data()));
    };
    auto name = [](uint32_t flags, const std::string& n) {
        auto v = words({0, 0, flags}, 0x414);
        put_str(v, 0x14, n);
        return v;
    };
    auto hold = [&] { return CreateFileW(save.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr); };
    auto read = [&](uint32_t flags) {
        const int32_t fd = call(2, name(flags, "/DIR/SAVE"));
        if (fd < 0) return fd;
        const int32_t n = call(5, words({static_cast<uint32_t>(fd), 0, 0, 16, 0, 0, 0x00220000, 0}, 0x30));
        (void)call(3, words({static_cast<uint32_t>(fd)}, 0x30));
        return n;
    };
    auto contents = [&] {
        std::ifstream in(save, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };

    HANDLE holder = hold();
    CHECK(holder != INVALID_HANDLE_VALUE);
    std::thread release([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CloseHandle(holder);
    });
    CHECK(read(1) == 8 && std::memcmp(ee.ram.data() + 0x00220000, "progress", 8) == 0);  // held for a moment: read
    release.join();
    CHECK(told.empty());

    holder = hold();
    CHECK(read(1) == kMcDenied && told.find("SAVE can't be read") != std::string::npos);
    told.clear();
    CHECK(call(2, name(0x203, "/DIR/SAVE")) == kMcDenied && told.find("Not saved") != std::string::npos);
    CloseHandle(holder);
    // Let go, and still not read: the new save a game makes for one it couldn't read goes nowhere.
    CHECK(call(2, name(0x203, "/DIR/SAVE")) == kMcDenied && call(2, name(2, "/DIR/SAVE")) == kMcDenied);
    CHECK(call(0xF, name(0, "/DIR/SAVE")) == kMcDenied && call(0x10, words({0, 0, 0}, 0x30)) == kMcDenied);
    CHECK(contents() == "progress");
    const int32_t other = call(2, name(0x203, "/DIR/OTHER"));  // another file is saved as ever
    CHECK(other >= 0 && call(3, words({static_cast<uint32_t>(other)}, 0x30)) == kMcOk);
    CHECK(read(1) == 8);  // read now: the game may save over it again
    const int32_t fd = call(2, name(0x203, "/DIR/SAVE"));
    CHECK(fd >= 0 && call(3, words({static_cast<uint32_t>(fd)}, 0x30)) == kMcOk && contents().empty());
}
#endif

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
    const auto rejected = [&](uint32_t fn, const std::vector<uint8_t>& send, uint32_t recv = 4) {
        ee.got.clear();
        CHECK(rd32(ee.call(fio, fn, send, recv).data()) == 0);
        for (const auto& p : ee.got) CHECK(rd32(p.data() + 8) != 0x80000011);
    };
    rejected(1, words({0x33, kResult, 4, 3}, 0x14));  // completion buffer is not installed yet
    rejected(0xFF, words({0x01FFFFFC}, 0x10), 8);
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
    rejected(1, words({0x33, kResult, 8, static_cast<uint32_t>(rom)}, 0x14));
    rejected(1, words({0x33, 0x01FFFFFE, 4, static_cast<uint32_t>(rom)}, 0x14));
    rejected(4, words({0x33, 0xA0000000 | (kArea + 0x10), 4, static_cast<uint32_t>(rom), 3, 0}, 0x1C));
    CHECK(request(4, words({0, 0, 0, static_cast<uint32_t>(rom), 0, 1}, 0x1C)) == 0);
    CHECK(request(4, words({0, 0, 0, static_cast<uint32_t>(rom), 0, 0}, 0x1C)) == 0);
    rejected(0xFF, words({0}, 0x10), 8);  // rejected re-init leaves the previous completion buffer working
    CHECK(request(2, words({0, 0, 0, static_cast<uint32_t>(rom)}, 0x10)) == -22);
    CHECK(request(2, words({0, 0, 0, static_cast<uint32_t>(rom), 0x01FFFFFC, 8}, 0x20)) == -14);
    wr32(o.data() + 0xC, 0x8001);
    CHECK(request(0, o) == -22);
    wr32(o.data() + 0xC, 1);
    CHECK(request(2, words({0, 0, 0, static_cast<uint32_t>(rom), 0x80000000 | (kArea - 4), 8}, 0x20)) == -14);
    CHECK(request(2, words({0, 0, 0, static_cast<uint32_t>(rom), kResult, 4}, 0x20)) == -14);
    CHECK(request(4, words({0, 0, 0, static_cast<uint32_t>(rom), 0, 1}, 0x1C)) == 0);
    CHECK(request(4, words({0, 0, 0, static_cast<uint32_t>(rom), 0, 0}, 0x1C)) == 0);
    const int32_t n = request(2, words({0, 0, 0, static_cast<uint32_t>(rom), 0x00180000, 64}, 0x20));
    CHECK(n == 16 && std::memcmp(ee.ram.data() + 0x00180000, "0170JC20030206\n", 15) == 0);
    CHECK(request(2, words({0, 0, 0, static_cast<uint32_t>(rom), kArea, 64}, 0x20)) == 0);  // EOF writes no payload
    CHECK(request(4, words({0, 0, 0, static_cast<uint32_t>(rom), 12, 0}, 0x1C)) == 12);
    CHECK(request(2, words({0, 0, 0, static_cast<uint32_t>(rom), kArea - 4, 64}, 0x20)) == 4);
    CHECK(std::memcmp(ee.ram.data() + kArea - 4, "06\n", 4) == 0);
    CHECK(request(1, words({0, 0, 0, static_cast<uint32_t>(rom)}, 0x14)) == 0);
    put_str(o, 0x14, "cdrom0:\\DATA.BIN;1");
    const int32_t fd = request(0, o);
    CHECK(fd >= 0);
    CHECK(request(4, words({0, 0, 0, static_cast<uint32_t>(fd), 2, 2}, 0x1C)) == 5002 - 0);
    CHECK(request(4, words({0, 0, 0, static_cast<uint32_t>(fd), 4000, 0}, 0x1C)) == 4000);
    constexpr uint32_t cd_read_buffer = 0x00190000;
    auto read = words({0x33, kResult, 4, static_cast<uint32_t>(fd), cd_read_buffer, 2000}, 0x20);
    const uint64_t due = ee.clock + ee.iop->cdvd().read_cycles(2 * kSectorSize);
    ee.send_call(fio, 2, read, 4);
    CHECK(ee.iop->next_due() == due);
    CHECK(!ee.wait(0x80000011).empty());  // the EE can resume before the separate RPC acknowledgement
    CHECK(ee.r32(kArea + 0x10) == 1000 && ee.ram[cd_read_buffer + 999] == static_cast<uint8_t>(4999 * 7));
    CHECK(!ee.wait(kCmdRpcEnd, kCmdRpcCall).empty() && ee.r32(FakeEe::kRecv) == 1);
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
    const auto scmd = ee.bind(0x80000593);
    CHECK(ee.call(scmd, 1, {}, 0).empty());
    CHECK(rd32(ee.call(scmd, 1, {}, 4).data()) == 0);
    const auto clock = ee.call(scmd, 1, {}, 12);
    CHECK(rd32(clock.data()) == 1 && clock[4] == 0 && clock[9] != 0 && clock[10] != 0);
    const auto status = [&] { return rd32(ee.call(scmd, 0xC, {}, 4).data()); };
    const auto error = [&] { return rd32(ee.call(scmd, 4, {}, 4).data()); };
    CHECK(status() == 0x0A);
    ee.call(ncmd, 7, {}, 0);
    CHECK(status() == 0);
    ee.call(ncmd, 6, {}, 0);
    CHECK(status() == 2);
    ee.call(ncmd, 8, {}, 0);
    CHECK(status() == 0x0A);
    ee.call(ncmd, 1, words({22, 1, 0x001A0000}, 12), 0);
    CHECK(error() == 0x22);
    ee.call(ncmd, 5, {}, 0);
    CHECK(error() == 0x22);
    ee.call(ncmd, 1, words({22, 1, 0, 0, 0, 0}, 0x18), 0);
    CHECK(error() == 0x22);
    ee.call(ncmd, 1, words({22, 1, 0x001A0000, 0, 0x01FFFFFC, 0}, 0x18), 0);
    CHECK(error() == 0x22 && ee.ram[0x001A0000 + 100] == 0);
    ee.call(ncmd, 1, words({22, 1, 0x001A0000, 0, 0, 0x01FFFFFE}, 0x18), 0);
    CHECK(error() == 0x22 && ee.ram[0x001A0000 + 100] == 0);

    ee.call(ncmd, 1, words({22, 1, 0x001A0000, 0, 0, 0x801A0064}, 0x18), 0);
    CHECK(error() == 0x22 && ee.r32(0x001A0064) == 0);
    ee.call(ncmd, 0xF, [&] {
        auto overlap = words({22, 1, 0x001A0000, UINT32_MAX}, 0x314);
        wr32(overlap.data() + 0x310, 0x801A0064);
        return overlap;
    }(), 0);
    CHECK(error() == 0x22);
    const auto search = ee.bind(0x80000597);
    CHECK(rd32(ee.call(search, 0, {}, 4).data()) == 0);
    std::vector<uint8_t> search_args(0x12C);
    put_str(search_args, 0x24, "DATA.BIN;2");
    wr32(search_args.data() + 0x124, 0x00193000);
    wr32(search_args.data() + 0x128, 1);
    CHECK(rd32(ee.call(search, 0, search_args, 4).data()) == 0 && ee.r32(0x00193000) == 0);
    wr32(search_args.data() + 0x128, 0);
    CHECK(rd32(ee.call(search, 0, search_args, 4).data()) == 1 && ee.r32(0x00193000) == 29 &&
          std::memcmp(ee.ram.data() + 0x00193008, "DATA.BIN;2", 11) == 0);
    wr32(search_args.data() + 0x124, UINT32_MAX);
    CHECK(rd32(ee.call(search, 0, search_args, 4).data()) == 0);

    ee.call(ncmd, 0xF, words({22}, 4), 0);
    CHECK(error() == 0x22);
    ee.call(ncmd, 0xF, words({22, 1, 0x001FFF01, UINT32_MAX}, 16), 0);
    CHECK(error() == 0x22);  // the IOP destination crosses the end of a RAM mirror
    auto chain = words({22, 1, 0x001A0000, 23, 1, 0x00030001, 0xFFFFFFFF}, 0x314);
    constexpr uint32_t progress = 0x001B0000;
    wr32(chain.data() + 0x310, progress);
    uint8_t* iop_destination = ee.iop->iop_ptr(0x00030000, kSectorSize);
    iop_destination[4] = 0xAA;
    ee.send_call(ncmd, 0xF, chain, 0);
    CHECK(!ee.pump() && iop_destination[4] == 0xAA && ee.r32(progress) == 0);
    CHECK(!ee.wait(kCmdRpcEnd, kCmdRpcCall).empty());
    CHECK(ee.ram[0x001A0000 + 100] == static_cast<uint8_t>(100 * 7));
    CHECK(iop_destination[4] == static_cast<uint8_t>((kSectorSize + 4) * 7));
    CHECK(ee.r32(progress) == 2 * kSectorSize);

    // An IOP write from the second read cannot overtake the first read's answer.
    iop_destination[4] = 0xAA;
    const uint64_t first_due = ee.clock + ee.iop->cdvd().read_cycles(2 * kSectorSize);
    const uint64_t second_due = ee.clock + ee.iop->cdvd().read_cycles(kSectorSize);
    ee.send_call(ncmd, 0xF, words({22, 2, 0x00030001, UINT32_MAX}, 16), 0);
    ee.send_call(ncmd, 0xF, words({23, 1, 0x00030001, UINT32_MAX}, 16), 0);
    ee.clock = second_due;
    CHECK(!ee.pump() && iop_destination[4] == 0xAA);
    ee.clock = first_due;
    CHECK(ee.pump() && iop_destination[4] == static_cast<uint8_t>(4 * 7));
    CHECK(ee.pump() && iop_destination[4] == static_cast<uint8_t>((kSectorSize + 4) * 7));
    ee.iop->rpc_call(0x80000595, 0xF, words({22, 1, 0x00030001, UINT32_MAX}, 16), {});
    CHECK(iop_destination[4] == static_cast<uint8_t>(4 * 7));
}

void test_loadfile_arguments() {
    FakeEe ee(Config{});
    ee.boot();
    const auto loader = ee.bind(0x80000006);
    std::string received;
    const auto start = [&](Iop&, std::string_view args) { received.assign(args); };
    ee.iop->register_module("PATHPROBE", "pathprobe", start);
    ee.iop->register_module("BUFFERPROBE", "bufferprobe", start);
    constexpr uint32_t kElf = 0x00060000, kArgs = 0x104;
    constexpr uint32_t kInvalidArg = static_cast<uint32_t>(-0xD606);
    uint8_t* elf = ee.iop->iop_ptr(kElf, 0xC0);
    wr32(elf, 0x464C457F);
    wr32(elf + 0x20, 0x34);
    wr16(elf + 0x2E, 0x28);
    wr16(elf + 0x30, 1);
    wr32(elf + 0x38, 0x70000080);
    wr32(elf + 0x44, 0x60);
    wr32(elf + 0x48, 0x40);
    std::memcpy(elf + 0x7A, "bufferprobe", sizeof "bufferprobe");

    std::vector<uint8_t> by_path(kArgs);
    wr32(by_path.data(), 4);
    put_str(by_path, 8, "cdrom0:PATHPROBE.IRX");
    auto by_buffer = words({kElf, 4}, kArgs);
    const uint8_t stale[] = {'o', 'l', 'd', 0};
    ee.iop->iop_write_async(loader.buff + kArgs, stale);
    CHECK(rd32(ee.call(loader, 0, by_path, 8).data()) == kInvalidArg);
    CHECK(!ee.iop->module_loaded("PATHPROBE") && received.empty());
    received.clear();
    CHECK(rd32(ee.call(loader, 6, by_buffer, 8).data()) == kInvalidArg);
    CHECK(!ee.iop->module_loaded("BUFFERPROBE") && received.empty());
    if (ee.iop->module_loaded("PATHPROBE") || ee.iop->module_loaded("BUFFERPROBE")) return;

    std::vector<uint8_t> no_path(kArgs, 'X');
    wr32(no_path.data(), 0);
    CHECK(rd32(ee.call(loader, 0, no_path, 8).data()) == kInvalidArg);
    wr32(by_buffer.data() + 4, 253);
    by_buffer.resize(0x200);
    CHECK(rd32(ee.call(loader, 6, by_buffer, 8).data()) == kInvalidArg);
    for (auto* request : {&by_path, &by_buffer}) {
        request->resize(kArgs + 4);
        std::memcpy(request->data() + kArgs, "new", 4);
    }
    wr32(by_buffer.data() + 4, 4);
    CHECK(ee.call(loader, 6, by_buffer, 0).empty() && !ee.iop->module_loaded("BUFFERPROBE"));
    CHECK(static_cast<int32_t>(rd32(ee.call(loader, 0, by_path, 8).data())) > 0 && ee.iop->module_loaded("PATHPROBE"));
    CHECK(received == std::string_view("new", 4));
    received.clear();
    CHECK(static_cast<int32_t>(rd32(ee.call(loader, 6, by_buffer, 8).data())) > 0 && ee.iop->module_loaded("BUFFERPROBE"));
    CHECK(received == std::string_view("new", 4));
}

// The image is opened at the first disc access, not at boot.
void test_late_media(const fs::path& iso) {
    Config cfg;
    cfg.disc = iso.parent_path() / "late-disc.iso";
    FakeEe ee(cfg);
    ee.boot();
    fs::copy_file(iso, cfg.disc, fs::copy_options::overwrite_existing);
    const auto fio = ee.bind(0x80000001);
    const auto ncmd = ee.bind(0x80000595);
    const auto scmd = ee.bind(0x80000593);
    const auto ready = ee.bind(0x8000059A);
    const auto ready2 = ee.bind(0x8000059C);
    const auto search = ee.bind(0x80000597);
    auto open = words({1, 0}, 0x408);
    put_str(open, 8, "cdrom0:DATA.BIN;1");
    auto query = words({}, 0x124);
    put_str(query, 0x20, "DATA.BIN;1");
    constexpr uint32_t target = 0x00160000;
    wr32(query.data() + 0x120, target);
    const auto word = [&](const auto& client, uint32_t fn, const std::vector<uint8_t>& send = {}) {
        return rd32(ee.call(client, fn, send, 4).data());
    };
    CHECK(word(ready, 0) == 2 && word(ready2, 0) == 2 && word(ncmd, 0xE) == 2 && word(scmd, 0xC) == 0x0A);
    ee.call(ncmd, 7, {}, 0);
    CHECK(word(scmd, 0xC) == 0 && word(scmd, 3) == 0x12 && word(fio, 0, open) == 3);
    CHECK(word(search, 0, query) == 1 && ee.r32(target) == 22);
}

// The console's clock is the settings' time zone (Config::time_zone), not the host's: sceCdReadClock and the memory
// card's dates.
void test_console_clock(const fs::path& iso, const fs::path& work) {
    std::tm tm{};
    constexpr std::time_t kYear1971 = 365 * 86400;  // 1971-01-01 00:00:00 UTC
    CHECK(console_time(kYear1971, 540, tm) && tm.tm_year == 71 && tm.tm_mon == 0 && tm.tm_mday == 1 && tm.tm_hour == 9);
    CHECK(console_time(kYear1971, -300, tm) && tm.tm_year == 70 && tm.tm_mon == 11 && tm.tm_mday == 31 && tm.tm_hour == 19);
    CHECK(console_time(kYear1971 + 59, 330, tm) && tm.tm_hour == 5 && tm.tm_min == 30 && tm.tm_sec == 59);

    const auto bcd = [](uint8_t b) { return (b >> 4) * 10 + (b & 15); };
    const auto clock_hour = [&](int zone) {
        Config cfg;
        cfg.disc = iso;
        cfg.time_zone = zone;
        FakeEe ee(cfg);
        ee.boot();
        const auto clock = ee.call(ee.bind(0x80000593), 1, {}, 12);
        return clock.size() >= 12 && rd32(clock.data()) == 1 ? bcd(clock[7]) : -1;
    };
    bool fourteen_apart = false;
    for (int attempt = 0; attempt < 3 && !fourteen_apart; ++attempt) {  // (an hour may turn between the two reads)
        const int japan = clock_hour(540), new_york = clock_hour(-300);
        fourteen_apart = japan >= 0 && new_york >= 0 && (japan - new_york + 24) % 24 == 14;
    }
    CHECK(fourteen_apart);

    // A save's date as the console's clock shows it: 1971-01-01 00:00:30 UTC is 09:00:30 in Japan.
    Config cfg;
    cfg.memory_cards = work / "clock-card";
    cfg.time_zone = 540;
    fs::create_directories(cfg.memory_cards / "card0");
    const fs::path save = cfg.memory_cards / "card0" / "SAVE";
    std::ofstream(save, std::ios::binary) << "x";
    const auto when = std::chrono::system_clock::from_time_t(kYear1971 + 30) + std::chrono::milliseconds(500);
    std::error_code ec;
    fs::last_write_time(save, fs::file_time_type::clock::now() +
                                  std::chrono::duration_cast<fs::file_time_type::duration>(when - std::chrono::system_clock::now()),
                        ec);
    CHECK(!ec);
    FakeEe ee(cfg);
    ee.iop->load_module("cdrom0:\\MODULES\\MCSERV.IRX", "");
    std::vector<uint8_t> recv(0xC);
    auto dir = words({0, 0, 0, 1, 0x00240000}, 0x414);
    put_str(dir, 0x14, "/SAVE");
    ee.iop->rpc_call(0x80000400, 0xD, dir, recv);
    const uint8_t* t = ee.ram.data() + 0x00240000;
    CHECK(rd32(recv.data()) == 1 && t[3] == 9 && t[2] == 0 && t[1] == 30 && t[4] == 1 && t[5] == 1 &&
          rd16(t + 6) == 1971);
}

// A disc the game can't read stops it, with a message (run as `iop_test <work> --fatal <case>`; ctest matches the
// message). Returns only if the case didn't stop.
int fatal_case(const fs::path& work, std::string_view name) {
    const fs::path iso = make_iso(work);
    Config cfg;
    cfg.disc = iso;
    cfg.instant_cd = true;
    if (name == "no-image") cfg.disc.clear();
    else if (name == "missing-image") cfg.disc = work / "missing.iso";
    else if (name == "invalid-image") {
        cfg.disc = work / "invalid.iso";
        std::ofstream(cfg.disc, std::ios::binary) << std::string(20 * kSectorSize, '\0');
    }
    FakeEe ee(cfg);
    ee.boot();
    const auto ncmd = ee.bind(0x80000595);
    if (name == "no-image" || name == "missing-image" || name == "invalid-image") {
        ee.call(ee.bind(0x8000059A), 0, {}, 4);
    } else if (name == "raw-read") {
        auto rd = words({22, 1, 0x00140000, 0, 0, 0}, 0x18);
        rd[0xE] = 1;
        ee.call(ncmd, 1, rd, 0);
    } else if (name == "raw-chain") {
        auto chain = words({22, 1, 0x00140000, UINT32_MAX}, 0x314);
        chain[0x30E] = 1;
        ee.call(ncmd, 0xF, chain, 0);
    } else if (name == "read-past-end") {
        ee.call(ncmd, 1, words({29, 3, 0x00140000, 0, 0, 0}, 0x18), 0);  // one sector remains, three asked for
    } else if (name == "chain-past-end") {
        ee.call(ncmd, 0xF, words({30, 1, 0x00140000, UINT32_MAX}, 0x314), 0);
    } else if (name == "rpc-huge-receive") {
        // An RPC call whose receive size runs past the EE's memory stops with a message, not a failed allocation.
        std::vector<uint8_t> p(0x40);
        wr32(p.data() + 0x1C, FakeEe::kClient);
        wr32(p.data() + 0x20, 1);
        wr32(p.data() + 0x28, FakeEe::kRecv);
        wr32(p.data() + 0x2C, 0xFFFFFF00u);
        wr32(p.data() + 0x34, ncmd.server);
        ee.send(kCmdRpcCall, p);
    } else if (name == "lgdev-short-receive") {
        // lgDevRead's position goes at +0x70 of the receive buffer: one shorter than that stops the game.
        ee.iop->load_module("cdrom0:\\MODULES\\LGDEV.IRX;1", "");
        std::vector<uint8_t> recv(0x20);
        ee.iop->rpc_call(LgDev::kServer, 6, words({0, 0, LgDev::kHandle}, 0x240), recv);
    } else if (name == "lgdev-short-effect") {
        ee.iop->load_module("cdrom0:\\MODULES\\LGDEV.IRX;1", "");
        std::vector<uint8_t> recv(0x240);
        tokyobus::WheelState w;
        w.connected = true;
        ee.iop->lgdev().set_input(w);
        ee.iop->rpc_call(LgDev::kServer, 2, words({0, 0}, 0x240), recv);  // open
        ee.iop->rpc_call(LgDev::kServer, 7, words({0, 0, LgDev::kHandle}, 0x74), recv);  // the effect cut short
    } else if (name == "fileio-cut-short") {
        const auto fio = ee.bind(0x80000001);
        auto open = words({1, 0}, 0x408);
        put_str(open, 8, "cdrom0:DATA.BIN;1");
        const uint32_t fd = rd32(ee.call(fio, 0, open, 4).data());
        fs::resize_file(iso, 22 * kSectorSize);  // DATA.BIN starts at sector 22: the image now ends before it
        ee.call(fio, 2, words({fd, 0x00140000, 16, 0}, 16), 4);
    } else {
        std::fprintf(stderr, "iop_test: no fatal case \"%.*s\"\n", static_cast<int>(name.size()), name.data());
        return 2;
    }
    std::fprintf(stderr, "iop_test: fatal case \"%.*s\" did not stop\n", static_cast<int>(name.size()), name.data());
    return 1;
}

// The IOP's host thread (Config::host_thread, RpcCall::ee_write_host and host_then): a slow host read puts its answer
// off in the guest's time instead of holding the guest, answers stay in order, host_wait and the switch-off keep the
// old timing, and sceCdRead's sectors land as before.
void test_host_thread(const fs::path& iso) {
    struct Gate {
        std::mutex m;
        std::condition_variable cv;
        bool open = false;
        std::thread::id reader;
        void wait() {
            std::unique_lock lock(m);
            reader = std::this_thread::get_id();
            cv.wait(lock, [&] { return open; });
        }
        void release() {
            const std::lock_guard lock(m);
            open = true;
            cv.notify_all();
        }
    };
    static constexpr uint32_t kSlow = 0x0BAD0001, kQuick = 0x0BAD0002, kData = 0x00150000, kAfter = 0x00150100;
    const auto install = [](Iop& iop, Gate& gate) {
        iop.add_server({kSlow, 0x40, [&gate](RpcCall& c) {
                            c.ee_write_host(kData, 8, [&gate](std::span<uint8_t> out) {
                                gate.wait();
                                for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<uint8_t>(0xA0 + i);
                                return true;
                            }, "slow read failed");
                            c.ee_write32(kAfter, 0x600D);  // after the read, as a status saying it is done
                            c.ret(0, 7);
                            c.delay = 1000;
                        }, "test"});
        iop.add_server({kQuick, 0x40, [](RpcCall& c) { c.ret(0, 9); }, "test"});
    };
    const auto pump_for = [](FakeEe& ee, int ms) {
        for (int i = 0; i < ms; ++i) {
            if (ee.pump()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    {
        // A slow host: the answer's time passes, the guest's poll returns at once, nothing is delivered, and the quick
        // call made after it waits behind it. Released, both come, the slow one first, its data before its status.
        Config cfg;
        cfg.disc = iso;
        FakeEe ee(cfg, false);
        Gate gate;
        install(*ee.iop, gate);
        ee.boot();
        const auto slow = ee.bind(kSlow), quick = ee.bind(kQuick);
        ee.send_call(slow, 0, {}, 4);
        ee.send_call(quick, 0, {}, 4);
        ee.clock += 1'000'000;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(!ee.pump() && !ee.pump());
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500));  // the poll doesn't wait
        CHECK(ee.r32(kAfter) == 0 && ee.r32(kData) == 0);
        const auto due = ee.iop->next_due();
        CHECK(due && *due > ee.clock);  // asked again a little later, not overdue
        CHECK(ee.iop->host_tasks_pending() == 1);
        // The end's wait for a save in progress: it gives up after its limit while the read is held, and returns once
        // it is done (the answer still undelivered: that is the guest's).
        const auto w0 = std::chrono::steady_clock::now();
        CHECK(!ee.iop->wait_host_done(std::chrono::milliseconds(30)));
        CHECK(std::chrono::steady_clock::now() - w0 >= std::chrono::milliseconds(25));
        CHECK(!qilin::host::settle_writes(std::chrono::milliseconds(30)));  // (a crash's wait, without the IOP's lock)
        gate.release();
        CHECK(ee.iop->wait_host_done(std::chrono::seconds(10)) && ee.iop->host_tasks_pending() == 0);
        CHECK(qilin::host::settle_writes(std::chrono::seconds(10)));
        CHECK(pump_for(ee, 2000));
        CHECK(!ee.got.empty() && rd32(ee.got.back().data() + 0x24) == slow.server);
        CHECK(ee.r32(FakeEe::kRecv) == 7 && ee.r32(kAfter) == 0x600D && ee.r32(kData) == 0xA3A2A1A0u);
        CHECK(gate.reader != std::this_thread::get_id());  // read on the host thread
        CHECK(pump_for(ee, 100) && rd32(ee.got.back().data() + 0x24) == quick.server && ee.r32(FakeEe::kRecv) == 9);
        CHECK(ee.iop->host_tasks_pending() == 0);
    }
    {
        // host_wait: the answer comes at its own time; the poll waits there for the read.
        Config cfg;
        cfg.disc = iso;
        FakeEe ee(cfg, true);
        Gate gate;
        install(*ee.iop, gate);
        ee.boot();
        const auto slow = ee.bind(kSlow);
        ee.send_call(slow, 0, {}, 4);
        std::thread later([&gate] {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            gate.release();
        });
        CHECK(!ee.pump());  // not yet its time
        ee.clock += 1000;
        CHECK(ee.pump() && ee.r32(FakeEe::kRecv) == 7 && ee.r32(kData) == 0xA3A2A1A0u);
        later.join();
    }
    {
        // Switched off: the read is done inside the call, on the guest's thread.
        Config cfg;
        cfg.disc = iso;
        cfg.host_thread = false;
        FakeEe ee(cfg, false);
        Gate gate;
        gate.open = true;
        install(*ee.iop, gate);
        ee.boot();
        const auto slow = ee.bind(kSlow);
        ee.send_call(slow, 0, {}, 4);
        CHECK(gate.reader == std::this_thread::get_id() && ee.iop->host_tasks_pending() == 0);
        ee.clock += 1000;
        CHECK(ee.pump() && ee.r32(kData) == 0xA3A2A1A0u && ee.r32(kAfter) == 0x600D);
    }
    {
        // A direct call (no SIF): the host's part done there and then.
        Config cfg;
        FakeEe ee(cfg, false);
        Gate gate;
        gate.open = true;
        install(*ee.iop, gate);
        std::vector<uint8_t> recv(4);
        ee.iop->rpc_call(kSlow, 0, {}, recv);
        CHECK(rd32(recv.data()) == 7 && ee.r32(kData) == 0xA3A2A1A0u && ee.r32(kAfter) == 0x600D);
    }
    {
        // host_then: the work's EE writes land before the receive buffer, `after` fills that buffer.
        Config cfg;
        FakeEe ee(cfg, false);
        ee.iop->add_server({kQuick, 0x40, [](RpcCall& c) {
                                c.host_then([](HostTask& t) {
                                    t.late_writes.emplace_back(kData, std::vector<uint8_t>{1, 2, 3, 4});
                                    return false;
                                }, [](std::span<uint8_t> recv, bool ok) { wr32(recv.data(), ok ? 1u : 0xFAu); });
                            }, "test"});
        ee.boot();
        const auto quick = ee.bind(kQuick);
        ee.send_call(quick, 0, {}, 4);
        CHECK(pump_for(ee, 2000) && ee.r32(FakeEe::kRecv) == 0xFAu && ee.r32(kData) == 0x04030201u);
    }
    {
        // Work that throws (out of memory): the host thread goes on, `after` is told it failed (the guest gets the
        // call's error, not 0), and a later call is still served.
        Config cfg;
        FakeEe ee(cfg, false);
        ee.iop->add_server({kQuick, 0x40, [](RpcCall& c) {
                                c.host_then([fn = c.fn](HostTask&) -> bool {
                                    if (fn == 1) throw std::bad_alloc();
                                    return true;
                                }, [](std::span<uint8_t> recv, bool ok) { wr32(recv.data(), ok ? 1u : 0xFBu); });
                            }, "test"});
        ee.boot();
        const auto quick = ee.bind(kQuick);
        ee.send_call(quick, 1, {}, 4);
        CHECK(pump_for(ee, 2000) && ee.r32(FakeEe::kRecv) == 0xFBu);
        ee.send_call(quick, 2, {}, 4);
        CHECK(pump_for(ee, 2000) && ee.r32(FakeEe::kRecv) == 1u);
    }
    {
        // A HostTask on its own: a fill that throws is that fill failed (its message gets the reason), the work isn't
        // run; work that throws leaves ok false; either way it is done.
        HostTask t;
        bool worked = false;
        t.fills.push_back({false, 0, 8, [](std::span<uint8_t>) -> bool { throw std::runtime_error("disc gone"); }, "read failed", {}});
        t.work = [&](HostTask&) { return worked = true; };
        t.run();
        CHECK(t.done.load() && t.failed_fill == 0 && !worked && std::strcmp(t.error, "disc gone") == 0);
        HostTask w;
        w.work = [](HostTask&) -> bool { throw std::bad_alloc(); };
        w.run();
        CHECK(w.done.load() && !w.ok && w.failed_fill == SIZE_MAX && w.error[0]);
    }
    {
        // sceCdRead through the host thread: the sectors land, the progress word with them, at the drive's time.
        Config cfg;
        cfg.disc = iso;
        FakeEe ee(cfg, false);
        ee.boot();
        const auto ncmd = ee.bind(0x80000595);
        std::memset(ee.ram.data() + 0x00140000, 0xEE, 2 * kSectorSize);
        ee.send_call(ncmd, 1, words({22, 1, 0x00140000, 0, 0, 0x00148000}, 0x18), 0);
        CHECK(!ee.pump());  // the drive's time hasn't passed
        ee.clock += kEeHz;
        CHECK(pump_for(ee, 2000));
        Disc disc;
        std::vector<uint8_t> want(kSectorSize);
        CHECK(disc.open(iso) && disc.try_read(22, 1, want.data()));
        CHECK(std::memcmp(ee.ram.data() + 0x00140000, want.data(), kSectorSize) == 0 && ee.r32(0x00148000) == kSectorSize);
        CHECK(ee.ram[0x00140000 + kSectorSize] == 0xEE);
    }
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
    std::vector<unsigned> calls;
    ee.iop->watch_dma(0x00040000, 0x00040400, [&](uint32_t, uint32_t) {
        calls.push_back(1);
        ee.iop->unwatch_dma(0x00040000);
    });
    ee.iop->watch_dma(0x00040008, 0x00040400, [&](uint32_t, uint32_t) { calls.push_back(2); });
    dma();
    CHECK((calls == std::vector<unsigned>{1, 2}));
    calls.clear();
    dma();
    CHECK((calls == std::vector<unsigned>{2}));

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
    CHECK(!((ee.ram[h + 2] | ee.ram[h + 3] << 8) & tokyobus::kPs2R2));            // R2 held (active low): tbg1's accelerator
    CHECK(ee.ram[h + 8 + tokyobus::kPressR2] > 120 && ee.ram[h + 8 + tokyobus::kPressR2] < 135);
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path work = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "iop_test_work";
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work);
    if (argc > 3 && std::string_view(argv[2]) == "--fatal") return fatal_case(work, argv[3]);
    const fs::path iso = make_iso(work);
    CHECK(module_name_of("cdrom0:\\MODULES\\PADMAN.IRX;1") == "PADMAN");
    CHECK(module_name_of("rom0:SIO2MAN") == "SIO2MAN");
    // EE addresses in the uncached accelerated mirror (0x3) are RDRAM to the IOP's checks too (they were refused).
    CHECK(Iop::ee_physical(0x30100000) == 0x100000 && Iop::ee_physical(0xA0100000) == 0x100000);
    CHECK(Iop::ee_range(0x30100000, 16) && Iop::ee_range(0x21FFFFF0, 16) && !Iop::ee_range(0x31FFFFF8, 16));
    CHECK(Iop::ee_overlap(0x30100000, 16, 0x00100008, 4) && !Iop::ee_overlap(0x30100000, 16, 0x10100000, 16));
    test_disc(iso);
    test_disc_away(work);
    const fs::path raw_mode2 = make_iso(work, true);
    Disc cooked, raw;
    CHECK(cooked.open(iso) && raw.open(raw_mode2));
    CHECK(cooked.sectors() == 30 && raw.sectors() == cooked.sectors());
    std::vector<uint8_t> cooked_bytes(30 * kSectorSize), raw_bytes(cooked_bytes.size());
    CHECK(cooked.try_read(0, 30, cooked_bytes.data()) && raw.try_read(0, 30, raw_bytes.data()));
    CHECK(cooked_bytes == raw_bytes);
    test_protocol(iso, work);
    test_memcard(work);
    test_memcard_pending(work);
#ifdef _WIN32
    test_memcard_held(work);
#endif
    test_lgdev();
    test_fileio_3000(iso);
    test_fileio_3000(raw_mode2);
    const fs::path cue = work / "disc.cue";
    std::ofstream(cue) << "FILE \"disc.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n";
    CHECK(raw.open(cue) && raw.try_read(0, 30, raw_bytes.data()) && raw_bytes == cooked_bytes);
    test_fileio_3000(cue);
    {
        std::ifstream original(raw_mode2, std::ios::binary);
        std::ofstream prefixed(work / "pregap.bin", std::ios::binary);
        const std::array<char, 2352> gap{};
        prefixed.write(gap.data(), static_cast<std::streamsize>(gap.size()));
        prefixed << original.rdbuf();
    }
    std::ofstream(cue) << "FILE \"pregap.bin\" BINARY\n  TRACK 01 MODE2/2352\n"
                          "    INDEX 00 00:00:00\n    INDEX 01 00:00:01\n";
    CHECK(raw.open(cue) && raw.try_read(0, 30, raw_bytes.data()) && raw_bytes == cooked_bytes);
    test_fileio_3000(cue);
    test_cdvd_extras(iso);
    test_console_clock(iso, work);
    test_late_media(iso);
    test_loadfile_arguments();
    test_sound_hooks();
    test_host_thread(iso);
    test_wheel_pad();
    test_end_without_disc();
    if (failures) {
        std::fprintf(stderr, "iop_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("iop_test: all passed\n");
    return 0;
}
