// Part B's unit tests: ISO9660 images, SYSTEM.CNF, EE ELFs, IRX modules and IOPRP images, all made in memory
// (no game files). Malformed inputs must be refused with an exception, never read out of bounds.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <print>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include "cnf.hpp"
#include "command.hpp"
#include "identify.hpp"
#include "irx.hpp"
#include "iso.hpp"
#include "ps2elf.hpp"
#include "qilin/path.hpp"
#include "sha256.hpp"

using namespace qilin;
using Bytes = std::vector<uint8_t>;

namespace {

int failures = 0;
#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::println(stderr, "{}:{}: CHECK failed: {}", __FILE__, __LINE__, #cond); \
            ++failures;                                                                 \
        }                                                                               \
    } while (0)

template <class F>
bool throws(F&& f) {
    try {
        f();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

void put16(Bytes& b, size_t at, uint16_t v) {
    b[at] = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void put32(Bytes& b, size_t at, uint32_t v) {
    put16(b, at, static_cast<uint16_t>(v));
    put16(b, at + 2, static_cast<uint16_t>(v >> 16));
}
void put_both32(Bytes& b, size_t at, uint32_t v) {  // ISO9660 both-endian
    put32(b, at, v);
    b[at + 4] = static_cast<uint8_t>(v >> 24);
    b[at + 5] = static_cast<uint8_t>(v >> 16);
    b[at + 6] = static_cast<uint8_t>(v >> 8);
    b[at + 7] = static_cast<uint8_t>(v);
}

// ---------------------------------------------------------------- a small ISO9660 image
// Sectors: 16 PVD, 17 terminator, 18 root, 19 MODULES, 20.. file data.
struct Iso {
    Bytes b;
    size_t root_at = 18 * 2048, modules_at = 19 * 2048;
};

size_t put_record(Bytes& b, size_t at, std::string_view name, uint32_t lba, uint32_t size, bool dir) {
    const size_t length = (33 + name.size() + 1) & ~size_t(1);
    b[at] = static_cast<uint8_t>(length);
    put_both32(b, at + 2, lba);
    put_both32(b, at + 10, size);
    b[at + 25] = dir ? 2 : 0;
    b[at + 32] = static_cast<uint8_t>(name.size());
    std::memcpy(b.data() + at + 33, name.data(), name.size());
    return at + length;
}

const std::string kCnf = "BOOT2 = cdrom0:\\SLPM_123.45;1\r\nVER = 1.00\r\nVMODE = NTSC\r\n";

Iso make_iso(const Bytes& elf) {
    Iso iso;
    const uint32_t elf_sectors = static_cast<uint32_t>((elf.size() + 2047) / 2048);
    const uint32_t total = 22 + elf_sectors;
    iso.b.assign(size_t(total) * 2048, 0);
    Bytes& b = iso.b;
    const size_t pvd = 16 * 2048;
    b[pvd] = 1;
    std::memcpy(&b[pvd + 1], "CD001", 5);
    b[pvd + 6] = 1;
    std::memset(&b[pvd + 40], ' ', 32);
    std::memcpy(&b[pvd + 40], "TEST_DISC", 9);
    put_both32(b, pvd + 80, total);
    put16(b, pvd + 128, 2048);
    put_record(b, pvd + 156, std::string_view("\0", 1), 18, 2048, true);
    b[17 * 2048] = 255;
    std::memcpy(&b[17 * 2048 + 1], "CD001", 5);
    size_t at = iso.root_at;
    at = put_record(b, at, std::string_view("\0", 1), 18, 2048, true);
    at = put_record(b, at, std::string_view("\1", 1), 18, 2048, true);
    at = put_record(b, at, "MODULES", 19, 2048, true);
    at = put_record(b, at, "SYSTEM.CNF;1", 20, static_cast<uint32_t>(kCnf.size()), false);
    put_record(b, at, "SLPM_123.45;1", 22, static_cast<uint32_t>(elf.size()), false);
    at = iso.modules_at;
    at = put_record(b, at, std::string_view("\0", 1), 19, 2048, true);
    at = put_record(b, at, std::string_view("\1", 1), 18, 2048, true);
    put_record(b, at, "TEST.IRX;1", 21, 4, false);
    std::memcpy(&b[20 * 2048], kCnf.data(), kCnf.size());
    std::memcpy(&b[21 * 2048], "\x7f" "ELF", 4);
    std::memcpy(&b[22 * 2048], elf.data(), elf.size());
    return iso;
}

// ---------------------------------------------------------------- a small EE ELF / IRX
// One PT_LOAD at 0x100000 (file 0x100 bytes, memory 0x200), sections .text (0x100000, 0x80, exec), .data, .reginfo
// (gp 0x00108000), .shstrtab.
Bytes make_elf(uint16_t type = ps2::kEtExec, std::string_view irx_name = "") {
    Bytes b(0x400, 0);
    std::memcpy(b.data(), "\x7f" "ELF", 4);
    b[4] = 1;
    b[5] = 1;
    b[6] = 1;
    put16(b, 16, type);
    put16(b, 18, 8);
    put32(b, 20, 1);
    put32(b, 24, 0x100008);
    put32(b, 28, 52);      // phoff
    put32(b, 32, 0x300);   // shoff
    put16(b, 40, 52);
    put16(b, 42, 32);
    put16(b, 44, 1);
    put16(b, 46, 40);
    put16(b, 48, 6);
    put16(b, 50, 5);
    // PT_LOAD
    put32(b, 52, 1);
    put32(b, 56, 0x100);
    put32(b, 60, 0x100000);
    put32(b, 64, 0x100000);
    put32(b, 68, 0x100);
    put32(b, 72, 0x200);
    put32(b, 76, 7);
    put32(b, 80, 0x10);
    for (uint32_t i = 0; i < 0x100; i += 4) put32(b, 0x100 + i, 0x1000000u + i);
    // .reginfo at 0x200: gp at +20
    put32(b, 0x200, 0xf0000000);
    put32(b, 0x214, 0x00108000);
    // .iopmod at 0x220
    put32(b, 0x220 + 12, 0x1234);
    put16(b, 0x220 + 24, 0x0102);
    std::memcpy(&b[0x220 + 26], irx_name.data(), irx_name.size());
    const std::string names = std::string("\0.text\0.data\0.reginfo\0.shstrtab\0.iopmod\0", 40);
    std::memcpy(&b[0x280], names.data(), names.size());
    const auto sec = [&](int i, uint32_t name, uint32_t stype, uint32_t flags, uint32_t addr, uint32_t off, uint32_t size) {
        const size_t at = 0x300 + size_t(i) * 40;
        put32(b, at, name);
        put32(b, at + 4, stype);
        put32(b, at + 8, flags);
        put32(b, at + 12, addr);
        put32(b, at + 16, off);
        put32(b, at + 20, size);
    };
    sec(1, 1, 1, ps2::kShfAlloc | ps2::kShfExec, 0x100000, 0x100, 0x80);
    sec(2, 7, 1, ps2::kShfAlloc | ps2::kShfWrite, 0x100080, 0x180, 0x80);
    sec(3, 13, ps2::kShtMipsReginfo, ps2::kShfAlloc, 0, 0x200, 24);
    sec(4, 32, ps2::kShtIopMod, 0, 0, 0x220, type == ps2::kEtIrx ? static_cast<uint32_t>(27 + irx_name.size()) : 0);
    sec(5, 22, 3, 0, 0, 0x280, static_cast<uint32_t>(names.size()));
    return b;
}

// ---------------------------------------------------------------- tests

void test_iso() {
    const Bytes elf = make_elf();
    const Iso iso = make_iso(elf);
    const auto d = disc::Disc::from_memory(iso.b);
    CHECK(d->is_image());
    CHECK(d->volume_id() == "TEST_DISC");
    CHECK(d->files().size() == 3);
    CHECK(d->files()[0].path == "/SYSTEM.CNF");
    CHECK(d->files()[1].path == "/MODULES/TEST.IRX");
    CHECK(d->find("cdrom0:\\system.cnf;1") == &d->files()[0]);
    CHECK(d->find("\\modules\\test.irx") == &d->files()[1]);
    CHECK(d->find("modules/TEST.IRX;1") == &d->files()[1]);
    CHECK(d->find("/NOPE") == nullptr);
    CHECK(throws([&] { d->get("/NOPE"); }));
    const Bytes cnf = d->read_file("SYSTEM.CNF");
    CHECK(std::string(cnf.begin(), cnf.end()) == kCnf);
    CHECK(d->read_file("/SLPM_123.45") == elf);
    CHECK(d->file_at(22) == d->find("/SLPM_123.45"));
    CHECK(d->file_at(18) == nullptr);
    Bytes sector(2048);
    d->read_sectors(20, 1, sector);
    CHECK(std::memcmp(sector.data(), kCnf.data(), kCnf.size()) == 0);
    CHECK(throws([&] { d->read_sectors(d->volume_sectors(), 1, sector); }));
    Bytes two(4);
    CHECK(throws([&] { d->read(*d->find("/MODULES/TEST.IRX"), 2, two); }));
    CHECK(disc::Disc::normalize("cdrom0:\\SLPM_650.32;1") == "/SLPM_650.32");
    CHECK(disc::Disc::normalize("/a//b/") == "/A/B");
    for (const unsigned mode : {1u, 2u}) {
        Bytes raw(iso.b.size() / 2048 * 2352);
        const std::size_t data = mode == 1 ? 16 : 24;
        for (std::size_t index = 0; index < iso.b.size() / 2048; ++index) {
            auto* start = raw.data() + index * 2352;
            std::fill_n(start + 1, 10, uint8_t{0xff});
            start[15] = static_cast<uint8_t>(mode);
            std::copy_n(iso.b.data() + index * 2048, 2048, start + data);
        }
        const auto bin = disc::Disc::from_memory(raw);
        CHECK(bin->volume_id() == d->volume_id());
        CHECK(bin->image_bytes() == d->image_bytes());
        CHECK(bin->read_file("SLPM_123.45") == elf);
        Bytes consecutive(4096);
        bin->read_sectors(20, 2, consecutive);
        CHECK(std::equal(consecutive.begin(), consecutive.end(), iso.b.begin() + 20 * 2048));
        Bytes range(17 * 2048 + 11);
        unsigned reads = 0;
        const auto transfer = [&](uint64_t offset, std::span<uint8_t> out) {
            if (offset > raw.size() || out.size() > raw.size() - offset) return false;
            ++reads;
            std::copy_n(raw.data() + offset, out.size(), out.data());
            return true;
        };
        const auto layout = qilin::disc_sectors::Layout{2352, static_cast<uint8_t>(mode)};
        CHECK(qilin::disc_sectors::read_payload(layout, 2048 - 5, range, transfer));
        CHECK(reads == 2 && std::equal(range.begin(), range.end(), iso.b.begin() + 2048 - 5));
        raw[16 * 2352 + 15] = 0;
        CHECK(!qilin::disc_sectors::read_payload(layout, 2048 - 5, range, transfer));
        raw.pop_back();
        CHECK(throws([&] { disc::Disc::from_memory(raw); }));
    }
}

void test_iso_malformed() {
    const Iso good = make_iso(make_elf());
    const auto bad = [&](const std::function<void(Bytes&)>& damage) {
        Bytes b = good.b;
        damage(b);
        return throws([&] { disc::Disc::from_memory(b); });
    };
    CHECK(!bad([](Bytes&) {}));
    CHECK(bad([](Bytes& b) { b.resize(b.size() - 1); }));                       // not whole sectors
    CHECK(bad([](Bytes& b) { b.resize(16 * 2048); }));                          // no descriptors
    CHECK(bad([](Bytes& b) { b[16 * 2048 + 1] = 'X'; }));                       // not CD001
    CHECK(bad([](Bytes& b) { b[17 * 2048] = 2; b[17 * 2048 + 1] = 'X'; }));     // no terminator
    CHECK(bad([](Bytes& b) { put16(b, 16 * 2048 + 128, 512); }));               // block size
    CHECK(bad([](Bytes& b) { put32(b, 16 * 2048 + 80, 10); }));                 // volume too small for its own tables
    CHECK(bad([&](Bytes& b) { put32(b, good.root_at + 68 + 2, 9999); }));  // MODULES' extent outside
    CHECK(bad([&](Bytes& b) { b[good.root_at + 34 * 2] = 20; }));               // record shorter than 34
    CHECK(bad([&](Bytes& b) { b[good.root_at + 34 * 2 + 32] = 200; }));         // name overruns
    CHECK(bad([&](Bytes& b) { b[good.root_at + 34 * 2 + 25] |= 0x80; }));       // multi-extent
    CHECK(bad([&](Bytes& b) { put32(b, good.root_at + 34 * 2 + 10, 0); }));     // empty directory
    // SYSTEM.CNF's record is at root_at + 108 (after ".", ".." and MODULES), SLPM_123.45's at + 154.
    CHECK(bad([&](Bytes& b) { b[good.root_at + 108 + 26] = 1; }));              // interleaved (file unit size)
    CHECK(bad([&](Bytes& b) { b[good.root_at + 108 + 27] = 1; }));              // interleaved (gap size)
    CHECK(bad([&](Bytes& b) { b[good.root_at + 108 + 32] = 0; }));              // a record without a name
    CHECK(bad([&](Bytes& b) { std::memcpy(&b[good.root_at + 154 + 33], "SYSTEM.CNF;11", 13); }));  // a path twice
    // A file too short to hold the volume descriptors: said so, not "read past the end".
    std::string message;
    try {
        disc::Disc::from_memory(Bytes(4096));
    } catch (const std::exception& e) {
        message = e.what();
    }
    CHECK(message.find("too few for a disc image") != std::string::npos);
}

void test_iso_loop() {
    // MODULES' ".." entry made a real subdirectory pointing back at the root: a loop.
    Iso iso = make_iso(make_elf());
    size_t at = iso.modules_at + 34 + 34;
    put_record(iso.b, at, "LOOP", 18, 2048, true);
    CHECK(throws([&] { disc::Disc::from_memory(iso.b); }));
}

void test_iso_trimmed() {
    // The volume says 40 sectors more than the image holds, and a padding file lies there: accepted, the file unreadable.
    Iso iso = make_iso(make_elf());
    const uint32_t sectors = static_cast<uint32_t>(iso.b.size() / 2048);
    put_both32(iso.b, 16 * 2048 + 80, sectors + 40);
    put_record(iso.b, iso.modules_at + 34 + 34 + 44, "PAD.DAT;1", sectors + 1, 2048 * 30, false);
    const auto d = disc::Disc::from_memory(iso.b);
    CHECK(d->truncated());
    const disc::Entry* pad = d->find("/MODULES/PAD.DAT");
    CHECK(pad && !d->readable(*pad) && d->readable(*d->find("/SYSTEM.CNF")));
    CHECK(throws([&] { d->read_file("/MODULES/PAD.DAT"); }));
    CHECK(d->read_file("/SYSTEM.CNF").size() == kCnf.size());
}

void test_cnf() {
    const auto parse = [](std::string_view s) { return parse_system_cnf(std::span(reinterpret_cast<const uint8_t*>(s.data()), s.size())); };
    const SystemCnf c = parse(kCnf);
    CHECK(c.boot2 == "cdrom0:\\SLPM_123.45;1");
    CHECK(c.elf == "/SLPM_123.45");
    CHECK(c.serial == "SLPM-12345");
    CHECK(c.version == "1.00");
    CHECK(c.vmode == "NTSC");
    CHECK(c.entries.size() == 3);
    CHECK(parse("boot2=cdrom0:\\A.ELF;1\n").elf == "/A.ELF");
    CHECK(throws([&] { parse("VER = 1.00\r\n"); }));
    CHECK(throws([&] { parse("BOOT2 cdrom0:\\X;1\r\n"); }));
    CHECK(throws([&] { parse("BOOT2 = host:X\r\n"); }));
    CHECK(throws([&] { parse("BOOT2 = cdrom0:\\;1\r\n"); }));
    CHECK(throws([&] { parse("MYBOOT2 = cdrom0:\\X.ELF;1\r\n"); }));
    const SystemCnf with_bom = parse("\xEF\xBB\xBF" "boot2 = CDROM0:/sub//a.elf;1\n");
    CHECK(with_bom.elf == "/SUB/A.ELF");
    const SystemCnf with_comments = parse("# BOOT2 = host:wrong\r\n; ignored\nBOOT2=cdrom0:\\A.ELF;1\rVER=2\r");
    CHECK(with_comments.elf == "/A.ELF" && with_comments.version == "2" && with_comments.entries.size() == 2);
    std::string padded = "BOOT2 = cdrom0:\\X.ELF;1";
    padded.append(32, '\0');
    CHECK(parse(padded).elf == "/X.ELF");
    padded += "VER=1";
    CHECK(throws([&] { parse(padded); }));
}

void test_elf() {
    const Bytes b = make_elf();
    const ps2::Elf e = ps2::parse_elf(b, ps2::kEtExec);
    CHECK(e.entry == 0x100008);
    CHECK(e.segments.size() == 1);
    CHECK(e.sections.size() == 6);
    CHECK(e.section(".text") && e.section(".text")->address == 0x100000);
    CHECK(e.reginfo && e.reginfo->gp == 0x108000 && e.reginfo->gpr_mask == 0xf0000000);
    const ps2::LoadedImage img = ps2::load_image(e, b);
    CHECK(img.base == 0x100000 && img.memory.size() == 0x200);
    CHECK(img.gp == 0x108000);
    CHECK(img.read32(0x100004) == 0x1000004);
    CHECK(img.read32(0x1001fc) == 0);  // bss
    CHECK(throws([&] { img.read32(0x1001fe); }));
    CHECK(img.code.size() == 1 && img.is_code(0x10007c) && !img.is_code(0x100080));
    CHECK(throws([&] { ps2::parse_elf(b, ps2::kEtIrx); }));

    const auto bad = [&](const std::function<void(Bytes&)>& damage) {
        Bytes c = b;
        damage(c);
        return throws([&] {
            const ps2::Elf x = ps2::parse_elf(c, ps2::kEtExec);
            ps2::load_image(x, c);
        });
    };
    CHECK(!bad([](Bytes&) {}));
    CHECK(bad([](Bytes& c) { c.resize(40); }));
    CHECK(bad([](Bytes& c) { c[0] = 0; }));
    CHECK(bad([](Bytes& c) { c[4] = 2; }));                // 64-bit
    CHECK(bad([](Bytes& c) { c[5] = 2; }));                // big-endian
    CHECK(bad([](Bytes& c) { put16(c, 18, 3); }));         // x86
    CHECK(bad([](Bytes& c) { put32(c, 28, 0x3f0); }));     // program headers past the end
    CHECK(bad([](Bytes& c) { put32(c, 68, 0x1000); }));    // segment past the end
    CHECK(bad([](Bytes& c) { put32(c, 72, 0x10); }));      // file bigger than memory
    CHECK(bad([](Bytes& c) { put32(c, 60, 0xffffff00); })); // wraps
    CHECK(bad([](Bytes& c) { put32(c, 32, 0x3f0); }));     // section headers past the end
    CHECK(bad([](Bytes& c) { put16(c, 50, 9); }));         // shstrndx
    CHECK(bad([](Bytes& c) { put32(c, 0x300 + 40, 500); })); // name outside the table
    CHECK(bad([](Bytes& c) { put32(c, 0x300 + 3 * 40 + 20, 8); })); // .reginfo too short
    CHECK(bad([](Bytes& c) { put32(c, 24, 0x200000); }));  // entry outside
    CHECK(bad([](Bytes& c) { put32(c, 0x300 + 40 + 20, 0x1000); })); // .text past the end of the file
    // The section name table as a type-0 section lying outside the file: refused, not read out of bounds.
    CHECK(bad([](Bytes& c) {
        put32(c, 0x300 + 5 * 40 + 4, 0);
        put32(c, 0x300 + 5 * 40 + 16, 0x10000000);
    }));
    // A segment ending at 4 GiB exactly (the image's end() would wrap to 0).
    Bytes top = b;
    put32(top, 60, 0xfffffe00);
    CHECK(throws([&] { ps2::parse_elf(top, ps2::kEtExec); }));
}

void test_irx() {
    const Bytes b = make_elf(ps2::kEtIrx, "Test_Module");
    const irx::Module m = irx::parse_irx(b);
    CHECK(m.name == "Test_Module");
    CHECK(m.version == 0x0102);
    CHECK(irx::version_text(m.version) == "1.02");
    CHECK(m.text_size == 0x1234);
    CHECK(throws([&] { irx::parse_irx(make_elf()); }));                      // an EE program
    CHECK(throws([&] { irx::parse_irx(make_elf(ps2::kEtIrx, "")); }));       // no name
    Bytes nameless = make_elf(ps2::kEtIrx, "");
    put32(nameless, 0x220, 0xffffffff);  // no module information
    CHECK(irx::parse_irx(nameless).name.empty());
    Bytes c = b;
    c[0x220 + 26 + 11] = 'X';  // unterminated (the section ends there)
    CHECK(throws([&] { irx::parse_irx(c); }));
}

Bytes make_ioprp() {
    const Bytes mod = make_elf(ps2::kEtIrx, "Cdvd_Driver");
    Bytes b(0x200, 0);
    const auto entry = [&](int i, std::string_view name, uint16_t ext, uint32_t size) {
        std::memcpy(&b[size_t(i) * 16], name.data(), name.size());
        put16(b, size_t(i) * 16 + 10, ext);
        put32(b, size_t(i) * 16 + 12, size);
    };
    entry(0, "RESET", 8, 0);
    entry(1, "ROMDIR", 0, 0x50);
    entry(2, "EXTINFO", 0, 0x14);
    entry(3, "CDVDMAN", 12, static_cast<uint32_t>(mod.size()));
    // EXTINFO at 0x50: RESET: date + nothing? (date record 8 bytes); CDVDMAN: version 0x0101 (4) + date (8)
    put32(b, 0x50, 0x01040000);
    put32(b, 0x54, 0x20031231);
    put32(b, 0x58, 0x02000101);
    put32(b, 0x5c, 0x01040000);
    put32(b, 0x60, 0x20040102);
    b.resize(0x70);
    b.insert(b.end(), mod.begin(), mod.end());
    return b;
}

void test_romdir() {
    const Bytes b = make_ioprp();
    const auto e = irx::parse_romdir(b);
    CHECK(e.size() == 4);
    CHECK(e[3].name == "CDVDMAN" && e[3].offset == 0x70 && e[3].has_version && e[3].version == 0x0101 && e[3].date == 0x20040102);
    CHECK(e[0].date == 0x20031231);
    CHECK(irx::parse_irx(std::span(b).subspan(e[3].offset, e[3].size)).name == "Cdvd_Driver");
    Bytes c = b;
    put32(c, 3 * 16 + 12, 0x100000);
    CHECK(throws([&] { irx::parse_romdir(c); }));  // module past the end
    c = b;
    c[0] = 'X';
    CHECK(throws([&] { irx::parse_romdir(c); }));
    c = b;
    put32(c, 0x58, 0x09000000);
    CHECK(throws([&] { irx::parse_romdir(c); }));  // unknown record type
    c = b;
    c.resize(0x40);
    CHECK(throws([&] { irx::parse_romdir(c); }));  // no terminator
}

void test_folder_and_identify() {
    namespace fs = std::filesystem;
    const fs::path root = (fs::temp_directory_path() / "qilin_disc_test").concat("-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "MODULES");
    const auto write = [](const fs::path& p, std::string_view s) { std::ofstream(p, std::ios::binary).write(s.data(), static_cast<std::streamsize>(s.size())); };
    const Bytes elf = make_elf();
    write(root / "SYSTEM.CNF", kCnf);
    write(root / "SLPM_123.45", std::string_view(reinterpret_cast<const char*>(elf.data()), elf.size()));
    write(root / "MODULES" / "test.irx", "abcd");
    const auto d = disc::Disc::open(root);
    CHECK(!d->is_image());
    CHECK(d->files().size() == 3);
    CHECK(d->find("cdrom0:\\MODULES\\TEST.IRX;1") != nullptr);
    CHECK(d->read_file("/modules/test.irx").size() == 4);
    CHECK(fs::equivalent(d->host_path(*d->find("/MODULES/TEST.IRX")), root / "MODULES" / "test.irx"));
    const disc::Entry stranger{"/MODULES/TEST.IRX", 0, 4};
    CHECK(d->host_path(stranger).empty());
    Bytes sector(2048);
    CHECK(throws([&] { d->read_sectors(0, 1, sector); }));
    // Not a supported build: refused, with the hash in the message.
    std::string message;
    try {
        open_game(root);
    } catch (const std::exception& e) {
        message = e.what();
    }
    CHECK(message.find("SHA-256") != std::string::npos && message.find("SLPM-12345") != std::string::npos);
    const Game g = open_game(root, true);
    CHECK(!g.info && g.image.gp == 0x108000 && g.cnf.serial == "SLPM-12345");
    // The same from an image file.
    const fs::path iso = root / "test.iso";
    const Iso image = make_iso(elf);
    write(iso, std::string_view(reinterpret_cast<const char*>(image.b.data()), image.b.size()));
    CHECK(open_game(iso, true).sha256 == g.sha256);
    const fs::path cue = root / "test.cue";
    const std::string prefix = "FILE \"test.iso\" BINARY\n";
    write(cue, prefix + "  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n");
    CHECK(open_game(cue, true).sha256 == g.sha256);
    // Saved by Notepad as "Unicode" (UTF-16, either order).
    for (const bool little : {true, false}) {
        std::string wide = little ? "\xFF\xFE" : "\xFE\xFF";
        for (const char ch : prefix + "  TRACK 01 MODE1/2048\r\n    INDEX 01 00:00:00\r\n")
            little ? (wide += ch) += '\0' : (wide += '\0') += ch;
        write(cue, wide);
        CHECK(open_game(cue, true).sha256 == g.sha256);
    }
    write(cue, prefix + "  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n");
    CHECK(throws([&] { disc::Disc::open(cue); }));
    std::string prefixed(2048, '\0');
    prefixed.append(reinterpret_cast<const char*>(image.b.data()), image.b.size());
    write(root / "offset.iso", prefixed);
    write(cue, "FILE \"offset.iso\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 00 00:00:00\n    INDEX 01 00:00:01\n");
    CHECK(open_game(cue, true).sha256 == g.sha256);
    write(cue, prefix + "  TRACK 01 MODE1/2048\n    INDEX 01 00:00:01\n");
    CHECK(throws([&] { disc::Disc::open(cue); }));
    write(cue, prefix + "  TRACK 01 MODE1/2048\n    INDEX 01 00:00:75\n");
    CHECK(throws([&] { disc::Disc::open(cue); }));
    write(cue, prefix + "  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n");
    CHECK(throws([&] { disc::Disc::open(cue); }));
    write(cue, "FILE \"../outside.bin\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n");
    CHECK(throws([&] { disc::Disc::open(cue); }));
    CHECK(throws([&] { disc::Disc::open(root / "missing.iso"); }));
    CHECK(disc::Disc::open(iso)->host_path(*d->find("/SYSTEM.CNF")).empty());
    // On a case-sensitive file system, two names for one disc file: refused (which one is meant?).
    write(root / "MODULES" / "TEST.IRX", "efgh");
    std::size_t irx_count = 0;
    for (const auto& entry : fs::directory_iterator(root / "MODULES")) irx_count += entry.path().extension() != ".iso";
    if (irx_count == 2) CHECK(throws([&] { disc::Disc::open(root); }));
    fs::rename(iso, root / "track with spaces.iso");
    write(cue, "file track with spaces.iso \"binary\"\n  track 01 mode1/2048\n    index 01 00:00:00\n");
    CHECK(open_game(cue, true).sha256 == g.sha256);
    write(cue, "FILE \"track with spaces.iso BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n");
    CHECK(throws([&] { disc::Disc::open(cue); }));
    // A sheet whose lines end in a lone CR (classic Mac tools), and one with PREGAP/POSTGAP (gaps not in the file).
    write(cue, "FILE \"track with spaces.iso\" BINARY\r  TRACK 01 MODE1/2048\r    INDEX 01 00:00:00\r");
    CHECK(open_game(cue, true).sha256 == g.sha256);
    write(cue, "FILE \"track with spaces.iso\" BINARY\r\n  TRACK 01 MODE1/2048\r\n    PREGAP 00:02:00\r\n    INDEX 01 00:00:00\r\n"
               "    POSTGAP 00:02:00\r\n");
    CHECK(open_game(cue, true).sha256 == g.sha256);
    fs::remove_all(root, ec);
    CHECK(game_by_key("tbg1") && game_by_key("tbg1")->serial == "SLPM-65032");
    CHECK(game_by_sha256("0d4640f3131ad1b778d944bd11bd68bfc9371d195a786363691498f3ef61c834") == game_by_key("tbg2"));
}

// `qilin identify` (the launcher's contract: exit 0 the build, 3 readable but not it, 2 unusable) on synthetic discs,
// against a table of two made-up games: "Test Game (Japan)" boots SLPM_123.45 (make_elf's bytes), "Other Game".
void test_identify() {
    namespace fs = std::filesystem;
    const fs::path root = (fs::temp_directory_path() / "qilin_identify_test").concat("-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "folder" / "MODULES");
    const auto write = [](const fs::path& p, const Bytes& b) { std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size())); };
    const Bytes elf = make_elf();
    const std::string hash = sha256_hex(elf);
    static constexpr std::string_view padding[] = {"/MODULES/PAD.DAT"};
    static constexpr std::string_view required[] = {"/MODULES/TEST.IRX"};
    const GameInfo games[] = {
        {"test", "Test", "SLPM-12345", "1.00", "SLPM_123.45", hash, "Test Game (Japan)", padding, required, {}, {}},
        {"other", "Other", "SLES-99999", "1.01", "SLES_999.99", "00", "Other Game (Europe)", {}, {}, {}, {}},
    };
    const Iso good = make_iso(elf);
    const fs::path iso = root / "good.iso";
    write(iso, good.b);

    Identity r = identify(iso, "", games);
    CHECK(r.exit == 0 && r.game == &games[0] && r.title == "Test Game (Japan)" && r.id == "SLPM-12345" && r.version == "1.00");
    CHECK(r.message == "This is Test Game (Japan), SLPM-12345 version 1.00: the right disc." && !r.truncated && r.missing.empty());
    const std::string_view expect1 = R"j({"ok": true, "title": "Test Game (Japan)", "id": "SLPM-12345", "version": "1.00", )j"
                                     R"j("message": "This is Test Game (Japan), SLPM-12345 version 1.00: the right disc.", "game": "test", )j"
                                     R"j("truncated": false, "missing": []})j";
    CHECK(identity_json(r) == expect1);
    CHECK(identify(iso, "Test Game (Japan)", games).exit == 0);

    const fs::path reissue = root / "reissue";
    fs::create_directories(reissue / "MODULES");
    const auto write_text = [](const fs::path& path, std::string_view text) {
        std::ofstream(path, std::ios::binary) << text;
    };
    write_text(reissue / "SYSTEM.CNF", "BOOT2 = cdrom0:\\SLPM_543.21;1\nVER = 2.00\nVMODE = NTSC\n");
    write(reissue / "SLPM_543.21", elf);
    write(reissue / "MODULES/TEST.IRX", Bytes{1});
    const Identity reissue_id = identify(reissue, "Test Game (Japan)", games);
    CHECK(reissue_id.exit == 0 && reissue_id.game == &games[0] && reissue_id.id == "SLPM-54321" && reissue_id.version == "2.00");
    CHECK(reissue_id.message.find("Its boot program matches") != std::string::npos);
    write(reissue / "SLPM_543.21", Bytes{1});
    CHECK(identify(reissue, "Test Game (Japan)", games).exit == 3);
    // Another game wanted: readable, not it (3), and the message names both.
    r = identify(iso, "Other Game (Europe)", games);
    CHECK(r.exit == 3 && r.title == "Test Game (Japan)" &&
          r.message == "This is Test Game (Japan), SLPM-12345 version 1.00. This download is for Other Game (Europe), SLES-99999 version 1.01.");
    const std::string_view expect2 = R"({"ok": false, )";
    CHECK(identity_json(r).starts_with(expect2));
    // A build name no game has: the kit is broken (1, not part of the contract).
    CHECK(identify(iso, "Nope (USA)", games).exit == 1);
    // The right game, another version (the program's SHA-256 differs).
    GameInfo changed[] = {games[0]};
    changed[0].sha256 = "ff";
    r = identify(iso, "", changed);
    // The game can't start it (its program size and addresses are the build's), so the message says so, with the
    // program's hash and where to report it; the hashes go to standard error too.
    CHECK(r.exit == 3 && r.title == "Test Game (Japan)" && r.game == &changed[0] &&
          r.message == "This is Test Game (Japan), SLPM-12345 version 1.00 (NTSC, an .iso image), but not the version this port is made "
                       "for: its program SLPM_123.45 is different (SHA-256 " + hash + "). The game can't play another version yet. Please "
                       "report it at https://github.com/Qilin1066/TokyoBusGuide--QilinRecomp/issues, with this message, so that it can be "
                       "added. This download is for Test Game (Japan), SLPM-12345 version 1.00.");
    CHECK(r.detail.starts_with("another version: SYSTEM.CNF SHA-256 ") && r.detail.ends_with(", SLPM_123.45 SHA-256 " + hash));
    // Another PS2 game: its serial and version, no title.
    r = identify(iso, "Other Game (Europe)", std::span(games).subspan(1));
    CHECK(r.exit == 3 && r.title.empty() && r.id == "SLPM-12345" && !r.game &&
          r.message == "This is another PlayStation 2 game, SLPM-12345 version 1.00 (NTSC, an .iso image). This download is for Other Game "
                       "(Europe), SLES-99999 version 1.01.");
    // Unreadable: two bytes with a Unicode name, nothing there, not a PS2 disc.
    const fs::path tiny = root / fs::path(u8"\u4fdd\u5b58.bin");
    write(tiny, Bytes{9, 0});
    r = identify(tiny, "Test Game (Japan)", games);
    const std::string_view expect3 = R"({"ok": false, "title": "", )";
    CHECK(r.exit == 2 && !r.detail.empty() && identity_json(r).starts_with(expect3));
    CHECK(identify(root / "missing.iso", "", games).exit == 2);
    Iso no_cnf = make_iso(elf);
    no_cnf.b[good.root_at + 34 + 34 + 40 + 33] = 'X';  // SYSTEM.CNF renamed XYSTEM.CNF (after ".", "..", MODULES)
    write(root / "no_cnf.iso", no_cnf.b);
    r = identify(root / "no_cnf.iso", "", games);
    CHECK(r.exit == 2 && r.message.find("no SYSTEM.CNF") != std::string::npos);
    // A .cue sheet: its track file missing, or the sheet itself unusable, is said as such (exit 2), not as "not a PS2
    // disc image"; with its track there it is the disc.
    {
        std::ofstream(root / "sheet.cue", std::ios::binary) << "FILE \"gone.bin\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n";
        r = identify(root / "sheet.cue", "", games);
        CHECK(r.exit == 2 && r.message.starts_with("This .cue sheet names gone.bin, which isn't where the sheet says."));
        std::ofstream(root / "sheet.cue", std::ios::binary) << "FILE \"good.iso\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n";
        r = identify(root / "sheet.cue", "", games);
        CHECK(r.exit == 2 && r.message.starts_with("This .cue sheet can't be used: the CUE track must be MODE1/2048"));
        std::ofstream(root / "sheet.cue", std::ios::binary) << "FILE \"good.iso\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n";
        CHECK(identify(root / "sheet.cue", "", games).exit == 0);
        // Its track in a folder of its own, the sheet so deep in others that both lie past Windows' 260 characters (the
        // launcher gives such a path as \\?\C:\..., where only a \ separates).
        fs::path top = fs::absolute(root / "deep");
#if defined(_WIN32)
        top = fs::path(L"\\\\?\\" + top.make_preferred().native());
#endif
        const fs::path deep = top / std::string(120, 'a') / std::string(120, 'b');
        fs::create_directories(deep / "tracks" / "one");
        write(deep / "tracks" / "one" / "good.iso", good.b);
        for (const char* name : {"tracks\\one\\good.iso", "tracks/one/good.iso"}) {
            std::ofstream(deep / "sheet.cue", std::ios::binary) << "FILE \"" << name << "\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n";
            r = identify(deep / "sheet.cue", "", games);
            CHECK(r.exit == 0);
        }
        fs::remove_all(top);
    }

    // A file that is there but can't be opened is said as such, not as "not a PlayStation 2 disc image": chosen itself,
    // or named by a .cue. On Windows another program holds it; elsewhere it isn't the player's to read (root reads all).
    {
        write(root / "held.iso", good.b);
        std::ofstream(root / "held.cue", std::ios::binary) << "FILE \"held.iso\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n";
        CHECK(identify(root / "held.cue", "", games).exit == 0);
#if defined(_WIN32)
        const HANDLE held = CreateFileW((root / "held.iso").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
#else
        fs::permissions(root / "held.iso", fs::perms::none);
#endif
        if (!std::ifstream(root / "held.iso", std::ios::binary)) {
            for (const char* chosen : {"held.iso", "held.cue"}) {
                r = identify(root / chosen, "", games);
                CHECK(r.exit == 2 && r.message.starts_with("Can't open held.iso: another program may have it open") &&
                      r.detail.starts_with("cannot open "));
            }
        }
#if defined(_WIN32)
        else CHECK(!"a held file could be opened");
        CloseHandle(held);
#else
        fs::permissions(root / "held.iso", fs::perms::owner_all);
#endif
        CHECK(identify(root / "held.iso", "", games).exit == 0);
    }

    // Trimmed images. Only padding past the end: still the right disc.
    Iso trimmed = make_iso(elf);
    const uint32_t sectors = static_cast<uint32_t>(trimmed.b.size() / 2048);
    put_both32(trimmed.b, 16 * 2048 + 80, sectors + 40);
    put_record(trimmed.b, trimmed.modules_at + 34 + 34 + 44, "PAD.DAT;1", sectors + 1, 2048 * 30, false);
    write(root / "padding.iso", trimmed.b);
    r = identify(root / "padding.iso", "Test Game (Japan)", games);
    CHECK(r.exit == 0 && r.truncated && r.missing.empty() && r.message.ends_with("only of padding the game never reads."));
    // A file the game reads past the end: unusable (2) whichever game is wanted, with the files named and no title
    // (so the launcher shows this message), and the id kept.
    put_record(trimmed.b, trimmed.modules_at + 34 + 34 + 44 + 42, "DATA.FPD;1", sectors + 31, 2048 * 5, false);
    write(root / "trimmed.iso", trimmed.b);
    for (const std::string_view build : {"Test Game (Japan)", "Other Game (Europe)", ""}) {
        r = identify(root / "trimmed.iso", build, games);
        CHECK(r.exit == 2 && r.truncated && r.game == &games[0] && r.title.empty() && r.id == "SLPM-12345");
        CHECK(r.missing == std::vector<std::string>{"/MODULES/DATA.FPD"});
        CHECK(r.message.find("incomplete") != std::string::npos && r.message.find("file MODULES/DATA.FPD lies past its end") != std::string::npos &&
              r.message.find("Copy your disc again") != std::string::npos && r.message.ends_with("."));
    }
    // Another version that is also incomplete: the incomplete copy is what's said (and `missing` filled).
    r = identify(root / "trimmed.iso", "", changed);
    CHECK(r.exit == 2 && r.missing == std::vector<std::string>{"/MODULES/DATA.FPD"} && r.message.find("incomplete") != std::string::npos);
    const std::string_view expect4 = R"("game": "test", "truncated": true, "missing": ["/MODULES/DATA.FPD"]})";
    CHECK(identity_json(r).ends_with(expect4));

    // A folder: whole, then without a file the game needs.
    write(root / "folder" / "SYSTEM.CNF", Bytes(kCnf.begin(), kCnf.end()));
    write(root / "folder" / "SLPM_123.45", elf);
    write(root / "folder" / "MODULES" / "TEST.IRX", Bytes{1, 2, 3, 4});
    CHECK(identify(root / "folder", "Test Game (Japan)", games).exit == 0);
    fs::remove(root / "folder" / "MODULES" / "TEST.IRX", ec);
    r = identify(root / "folder", "Test Game (Japan)", games);
    CHECK(r.exit == 2 && r.missing == std::vector<std::string>{"/MODULES/TEST.IRX"} && r.message.find("TEST.IRX is missing") != std::string::npos);

    // JSON escaping.
    Identity odd;
    odd.message = "a \"b\" c\\d\n";
    const std::string_view expect5 = R"("message": "a \"b\" c\\d\u000a")";
    CHECK(identity_json(odd).find(expect5) != std::string::npos);
    // A disc's names are bytes: well-formed UTF-8 is kept, anything else becomes U+FFFD (the JSON stays valid).
    odd.missing = {"/A\xff" "B", "/\xc3\xa9", "/\xe0\x80\x80", "/\xc3"};
    const std::string_view expect6 = "\"missing\": [\"/A\\ufffdB\", \"/\xc3\xa9\", \"/\\ufffd\\ufffd\\ufffd\", \"/\\ufffd\"]";
    CHECK(identity_json(odd).find(expect6) != std::string::npos);
    fs::remove_all(root, ec);

    // The real table: the launcher's build names (tools/player-kit/games.sh).
    CHECK(game_by_key("tbg1")->build == "Tokyo Bus Guide (Japan)" && game_by_key("tbg2")->build == "Tokyo Bus Guide 2 (Japan)");
    CHECK(game_by_key("tbg2")->required.size() == 2 && game_by_key("tbg1")->padding.empty());
}

void test_args() {
    const auto parse = [](std::vector<const char*> words, std::string_view known = "out= all x=", size_t positional = 2) {
        return cli::Args::parse(static_cast<int>(words.size()), const_cast<char**>(words.data()), known, positional);
    };
    const cli::Args a = parse({"game.iso", "--out", "dir", "--all", "--x=1", "two"});
    CHECK(a.positional.size() == 2 && a.at(1) == "two" && a.at(2).empty());
    CHECK(a.option("out") == "dir" && a.has("all") && a.option("all") == "" && a.option("x") == "1" && !a.has("y"));
    // A flag never takes the next word: it stays positional.
    const cli::Args b = parse({"--all", "game.iso"});
    CHECK(b.has("all") && b.option("all") == "" && b.at(0) == "game.iso");
    // What a command doesn't take is an error, never dropped without a word.
    const auto refused = [&](std::vector<const char*> words, std::string_view why) {
        try {
            (void)parse(std::move(words));
        } catch (const cli::UsageError& e) {
            return std::string_view(e.what()) == why;
        }
        return false;
    };
    CHECK(refused({"game.iso", "--y"}, "unknown option --y"));
    CHECK(refused({"game.iso", "--out", "a", "--out=b"}, "--out is given twice"));
    CHECK(refused({"game.iso", "--out"}, "--out needs a value"));
    CHECK(refused({"game.iso", "--all=1"}, "--all takes no value"));
    CHECK(refused({"game.iso", "two", "three"}, "unexpected argument \"three\""));
    // Numbers in options: digits only, within 32 bits, else a usage error naming the option.
    CHECK(cli::parse_number("per-file", "200") == 200);
    CHECK(cli::parse_number("base", "0x100000", 16) == 0x100000 && cli::parse_number("base", "FFFFFFFF", 16) == 0xffffffffu);
    for (const std::string_view text : {"", "abc", "-1", "4294967296", "12x", " 1", "0x"}) {
        bool usage = false;
        try {
            (void)cli::parse_number("per-file", text, text.starts_with("0x") ? 16 : 10);
        } catch (const cli::UsageError& e) {
            usage = std::string_view(e.what()).starts_with("--per-file takes a ");
        }
        CHECK(usage);
    }
}

}  // namespace

int main() {
    test_iso();
    test_iso_malformed();
    test_iso_loop();
    test_iso_trimmed();
    test_cnf();
    test_elf();
    test_irx();
    test_romdir();
    test_folder_and_identify();
    test_identify();
    test_args();
    if (failures) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::println("qilin_disc_test: all passed");
    return 0;
}
