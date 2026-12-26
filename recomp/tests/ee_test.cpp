// Part C's unit tests: the R5900 decoder's text, the control-flow pass and the lifter on a synthetic program.
// No game files needed. Run by ctest.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <print>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ee.hpp"
#include "ee_cfg.hpp"
#include "ee_lift.hpp"

using namespace qilin;

namespace {

int failures = 0;
#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::println(stderr, "{}:{}: CHECK failed: {}", __FILE__, __LINE__, #cond); \
            ++failures;                                                                 \
        }                                                                               \
    } while (0)

void text(uint32_t word, std::string_view expected, uint32_t pc = 0x00100000) {
    const std::string got = ee::disasm(ee::decode(word), pc);
    if (got != expected) {
        std::println(stderr, "0x{:08x}: got \"{}\", expected \"{}\"", word, got, expected);
        ++failures;
    }
}

void test_decoder() {
    text(0x00000000, "nop");
    text(0x27bdfff0, "addiu\tsp,sp,-16");
    text(0x03e00008, "jr\tra");
    text(0x0c04000c, "jal\t100030", 0x00100008);
    text(0x10400006, "beqz\tv0,100030", 0x00100014);
    text(0x10000003, "b\t100010", 0x00100000);
    text(0x7c400000, "sq\tzero,0(v0)");
    text(0x78a40010, "lq\ta0,16(a1)");
    text(0x00801025, "move\tv0,a0");
    text(0x0080102d, "move\tv0,a0");
    text(0x3c020025, "lui\tv0,0x25");
    text(0x34420010, "ori\tv0,v0,0x10");
    text(0x2402ffff, "li\tv0,-1");
    text(0x0000000c, "syscall");
    text(0x0007000d, "break\t0x7");
    text(0x00a6001a, "div\tzero,a1,a2");
    text(0x00a60018, "mult\ta1,a2");
    text(0x00a61018, "mult\tv0,a1,a2");
    text(0x0000000f, "sync");
    text(0x0000040f, "sync.p");
    text(0x00041080, "sll\tv0,a0,2");
    text(0x0004103c, "dsll32\tv0,a0,0");
    text(0x70851008, "paddw\tv0,a0,a1");
    text(0x700014a9, "por\tv0,zero,zero");
    text(0x70000209, "pmfhi\tzero");
    text(0x7000001a, "div1\tzero,zero,zero");
    text(0x70001010, "mfhi1\tv0");
    text(0x46011000, "add.s\t$f0,$f2,$f1");
    text(0x46010004, "sqrt.s\t$f0,$f1");
    text(0x46020832, "c.eq.s\t$f1,$f2");
    text(0x46800820, "cvt.s.w\t$f0,$f1");
    text(0x44820800, "mtc1\tv0,$f1");
    text(0x4442f800, "cfc1\tv0,$31");
    text(0xc4a00004, "lwc1\t$f0,4(a1)");
    text(0x40026000, "mfc0\tv0,$12");
    text(0x42000038, "ei");
    text(0x42000039, "di");
    text(0x42000018, "eret");
    text(0x4be31068, "vadd.xyzw\t$vf1xyzw,$vf2xyzw,$vf3xyzw");
    text(0x4a000038, "vcallms\t0x0");
    text(0x48221000, "qmfc2\tv0,$vf2");
    text(0x48a21001, "qmtc2.i\tv0,$vf2");
    text(0xd8a10000, "lqc2\t$vf1,0(a1)");
    text(0x4a0003bf, "vwaitq");
    text(0x4a0002ff, "vnop");
    // Invalid: reserved bits set, unused opcodes.
    CHECK(!ee::decode(0x00000061).valid());  // addu with sa != 0
    CHECK(!ee::decode(0x00000001).valid());  // SPECIAL 1
    CHECK(!ee::decode(0x4c000000).valid());  // COP3
    CHECK(!ee::decode(0xc0000000).valid());  // ll: not on the R5900
    CHECK(!ee::decode(0x0000001c).valid());  // dmult: not on the R5900
    CHECK(ee::disasm(ee::decode(0x00000001), 0) == ".word\t0x1");
    // Every valid word's mnemonic round-trips into its text.
    uint32_t x = 0x12345678;
    for (int i = 0; i < 200000; ++i) {
        x = x * 1664525u + 1013904223u;
        const ee::Insn in = ee::decode(x);
        if (!in.valid()) continue;
        const std::string t = ee::disasm(in, 0x00100000);
        CHECK(!t.empty() && t[0] != '.');
    }
}

// A small program:
//   main: calls leaf, then a three-way switch through a table at 0x100060, every case returning.
ps2::LoadedImage program() {
    const uint32_t words[] = {
        0x27bdfff0,  // 00 addiu sp,sp,-16
        0xafbf0000,  // 04 sw ra,0(sp)
        0x0c040014,  // 08 jal 0x100050
        0x00000000,  // 0c nop
        0x2c820003,  // 10 sltiu v0,a0,3
        0x10400006,  // 14 beqz v0,0x100030
        0x00041080,  // 18 sll v0,a0,2
        0x3c010010,  // 1c lui at,0x10
        0x00220821,  // 20 addu at,at,v0
        0x8c220060,  // 24 lw v0,0x60(at)
        0x00400008,  // 28 jr v0
        0x00000000,  // 2c nop
        0x8fbf0000,  // 30 lw ra,0(sp)
        0x03e00008,  // 34 jr ra
        0x27bd0010,  // 38 addiu sp,sp,16
        0, 0, 0, 0, 0,  // 3c..4c
        0x03e00008,  // 50 jr ra
        0x00000000,  // 54 nop
        0, 0,        // 58, 5c
        0x00100030, 0x00100038, 0x00100030,  // 60 the table (0x38: the delay slot, entered by the switch)
        0x00100050,  // 6c a pointer to leaf in the data
        0x12345678,
    };
    ps2::LoadedImage img;
    img.base = 0x00100000;
    img.entry = 0x00100000;
    img.gp = 0;
    img.memory.resize(sizeof words);
    std::memcpy(img.memory.data(), words, sizeof words);
    img.code.push_back({0x00100000, 0x00100000 + static_cast<uint32_t>(sizeof words), ".text"});
    return img;
}

void test_cfg_and_lift() {
    const ps2::LoadedImage img = program();
    const ee::Cfg cfg(img);
    CHECK(cfg.functions().size() == 2);
    CHECK(cfg.is_start(0x00100000));
    CHECK(cfg.is_start(0x00100050));
    CHECK(cfg.code_end() == 0x00100058);
    if (cfg.functions().contains(0x00100000)) {
        const ee::Function& f = cfg.functions().at(0x00100000);
        CHECK(f.tables.size() == 1);
        if (!f.tables.empty()) {
            CHECK(f.tables[0].proven);
            CHECK(f.tables[0].table == 0x00100060);
            CHECK(f.tables[0].targets.size() == 3);
        }
        CHECK(f.returns.size() == 1);
        CHECK(f.calls.contains(0x00100050));
        CHECK(f.labels.contains(0x00100038));
        const ee::Lifted l = ee::lift(cfg, f);
        CHECK(l.ok);
        CHECK(l.code.find("ee_00100050(c);") != std::string::npos);
        CHECK(l.code.find("switch (t)") != std::string::npos);
        CHECK(l.code.find("L_00100038:") != std::string::npos);
        CHECK(l.code.find("return;") != std::string::npos);
        if (failures) std::println(stderr, "{}", l.code);
    }
    CHECK(cfg.coverage().unknown == 0);
    CHECK(cfg.coverage().tables == 3);
    CHECK(cfg.data_pointers().size() >= 1);
    if (failures) std::println(stderr, "{}", cfg.summary());
}

// A port entry (a function the port may run natively): lifted with the redirect check first; other functions without.
void test_port_entries() {
    const ps2::LoadedImage img = program();
    ee::Cfg cfg(img);
    const uint32_t entries[] = {0x00100050};
    cfg.set_port_entries(entries);
    CHECK(cfg.port_entries().contains(0x00100050));
    const ee::Lifted leaf = ee::lift(cfg, cfg.functions().at(0x00100050));
    CHECK(leaf.ok);
    CHECK(leaf.code.find("c.bus->redirect(0x00100050u)") != std::string::npos);
    const ee::Lifted main_fn = ee::lift(cfg, cfg.functions().at(0x00100000));
    CHECK(main_fn.code.find("redirect") == std::string::npos);
    bool threw = false;
    try {
        const uint32_t inside[] = {0x00100010};
        cfg.set_port_entries(inside);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    if (failures) std::println(stderr, "{}", leaf.code);
}

// A loop's back-edge: the branch back (a spin on a word) checks q::back_edge with its own address first; forward branches
// and jumps don't (program()'s main has only those).
void test_back_edges() {
    const uint32_t words[] = {
        0x8c820000,  // 00 lw v0,0(a0)
        0x1040fffe,  // 04 beqz v0,0x100000
        0x00000000,  // 08 nop
        0x03e00008,  // 0c jr ra
        0x00000000,  // 10 nop
    };
    ps2::LoadedImage img;
    img.base = 0x00100000;
    img.entry = 0x00100000;
    img.memory.resize(sizeof words);
    std::memcpy(img.memory.data(), words, sizeof words);
    img.code.push_back({0x00100000, 0x00100000 + static_cast<uint32_t>(sizeof words), ".text"});
    const ee::Cfg cfg(img);
    CHECK(cfg.is_start(0x00100000));
    if (cfg.is_start(0x00100000)) {
        const ee::Lifted l = ee::lift(cfg, cfg.functions().at(0x00100000));
        CHECK(l.ok);
        CHECK(l.code.find("q::back_edge(c, 0x00100004u); goto L_00100000;") != std::string::npos);
        if (failures) std::println(stderr, "{}", l.code);
    }
    const ps2::LoadedImage plain = program();
    const ee::Cfg forward(plain);
    if (forward.is_start(0x00100000)) CHECK(ee::lift(forward, forward.functions().at(0x00100000)).code.find("back_edge") == std::string::npos);
}

// Short counted loops (prove_short_loop): a copy of 16 words counted from a constant (also with an early exit) and a
// count down with bgtz are lifted without q::back_edge; the same loop with a long count, a counter from memory, a counter written twice or a
// system call in it keeps its check.
ee::Lifted lift_words(const std::vector<uint32_t>& words) {
    ps2::LoadedImage img;
    img.base = 0x00100000;
    img.entry = 0x00100000;
    img.memory.resize(words.size() * 4);
    std::memcpy(img.memory.data(), words.data(), words.size() * 4);
    img.code.push_back({0x00100000, 0x00100000 + static_cast<uint32_t>(words.size() * 4), ".text"});
    const ee::Cfg cfg(img);
    if (!cfg.is_start(0x00100000)) return {};
    return ee::lift(cfg, cfg.functions().at(0x00100000));
}

void test_short_loops() {
    const std::vector<uint32_t> copy = {
        0x24060000,  // 00 addiu a2,zero,0
        0x8c820000,  // 04 lw v0,0(a0)
        0x24c60001,  // 08 addiu a2,a2,1
        0x28c30010,  // 0c slti v1,a2,16
        0xaca20000,  // 10 sw v0,0(a1)
        0x24840004,  // 14 addiu a0,a0,4
        0x1460fffa,  // 18 bnez v1,0x100004
        0x24a50004,  // 1c addiu a1,a1,4
        0x03e00008,  // 20 jr ra
        0x00000000,  // 24 nop
    };
    const ee::Lifted a = lift_words(copy);
    CHECK(a.ok && a.short_loops == 1 && a.back_edges == 0);
    CHECK(a.code.find("back_edge") == std::string::npos && a.code.find("goto L_00100004;") != std::string::npos);
    if (failures) std::println(stderr, "{}", a.code);
    const std::vector<uint32_t> down = {
        0x24060008,  // 00 addiu a2,zero,8
        0xaca00000,  // 04 sw zero,0(a1)
        0x24c6ffff,  // 08 addiu a2,a2,-1
        0x1cc0fffd,  // 0c bgtz a2,0x100004
        0x24a50004,  // 10 addiu a1,a1,4
        0x03e00008,  // 14 jr ra
        0x00000000,  // 18 nop
    };
    const ee::Lifted b = lift_words(down);
    CHECK(b.ok && b.short_loops == 1 && b.back_edges == 0);
    std::vector<uint32_t> exits = copy;
    exits[4] = 0x10400003;  // 10 beqz v0,0x100020: an early exit forward past the loop
    const ee::Lifted e = lift_words(exits);
    CHECK(e.ok && e.short_loops == 1 && e.back_edges == 0);
    auto kept = [&](size_t at, uint32_t word) {
        std::vector<uint32_t> w = copy;
        w[at] = word;
        const ee::Lifted l = lift_words(w);
        CHECK(l.ok && l.short_loops == 0 && l.back_edges == 1);
        CHECK(l.code.find("q::back_edge(c, 0x00100018u); goto L_00100004;") != std::string::npos);
        if (failures) std::println(stderr, "{}", l.code);
    };
    kept(3, 0x28c307d0);  // slti v1,a2,2000: 2000 iterations of 7 instructions
    kept(0, 0x8ce60000);  // lw a2,0(a3): the counter from memory
    kept(5, 0x24c60001);  // addiu a2,a2,1 a second time
    kept(4, 0x0000000c);  // syscall in the loop
}

// The shapes of non-local control and checked returns (their behaviour: qilin_ee_progtest):
//   main: a frame pointer, a call to restore, an add that can overflow, and a landing pad after `b`;
//   restore: s8 and sp from the buffer at a0, then `jr a1` (a longjmp's shape);
//   tramp (the pad calls it): leaves through `jr ra` with ra pointing elsewhere.
ps2::LoadedImage nonlocal_program() {
    const uint32_t words[] = {
        0x27bdffe0,  // 00 addiu sp,sp,-32
        0xffbf0000,  // 04 sd ra,0(sp)
        0xffbe0010,  // 08 sd s8,16(sp)
        0x03a0f02d,  // 0c daddu s8,sp,zero
        0x0c040018,  // 10 jal 0x100060
        0x20420001,  // 14 addi v0,v0,1
        0x10000003,  // 18 b 0x100028
        0x03c0e82d,  // 1c daddu sp,s8,zero
        0x0c04001c,  // 20 jal 0x100070  (the landing pad)
        0x03c0e82d,  // 24 daddu sp,s8,zero
        0xdfbf0000,  // 28 ld ra,0(sp)
        0xdfbe0010,  // 2c ld s8,16(sp)
        0x03e00008,  // 30 jr ra
        0x27bd0020,  // 34 addiu sp,sp,32
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // 38..5c
        0xdc9e0010,  // 60 ld s8,16(a0)
        0x8c9d0000,  // 64 lw sp,0(a0)
        0x00a00008,  // 68 jr a1
        0x00000000,  // 6c nop
        0x03e0782d,  // 70 daddu t7,ra,zero
        0x3c1f0010,  // 74 lui ra,0x10
        0x27ff0060,  // 78 addiu ra,ra,0x60
        0x03e00008,  // 7c jr ra
        0x01e0f82d,  // 80 daddu ra,t7,zero
    };
    ps2::LoadedImage img;
    img.base = 0x00100000;
    img.entry = 0x00100000;
    img.memory.resize(sizeof words);
    std::memcpy(img.memory.data(), words, sizeof words);
    img.code.push_back({0x00100000, 0x00100000 + static_cast<uint32_t>(sizeof words), ".text"});
    return img;
}

void test_nonlocal_shapes() {
    const ps2::LoadedImage img = nonlocal_program();
    const ee::Cfg cfg(img);
    CHECK(cfg.coverage().unknown == 0);
    CHECK(cfg.is_start(0x00100000) && cfg.is_start(0x00100060) && cfg.is_start(0x00100070));
    if (cfg.is_start(0x00100000)) {
        const ee::Function& f = cfg.functions().at(0x00100000);
        CHECK(f.pads == std::set<uint32_t>{0x00100020});
        const ee::Lifted l = ee::lift(cfg, f);
        CHECK(l.ok);
        CHECK(l.code.find("eelift::run_with_pads(") != std::string::npos);
        CHECK(l.code.find("case 0x00100020u: goto L_00100020;") != std::string::npos);
        CHECK(l.code.find("eelift::kOverflowCode") != std::string::npos);
        if (failures) std::println(stderr, "{}", l.code);
    }
    if (cfg.is_start(0x00100060)) {
        const ee::Function& f = cfg.functions().at(0x00100060);
        CHECK(f.nonlocal_jumps == std::set<uint32_t>{0x00100068});
        const ee::Lifted l = ee::lift(cfg, f);
        CHECK(l.ok);
        CHECK(l.code.find("eelift::nonlocal_jump(c, ") != std::string::npos);
    }
    if (cfg.is_start(0x00100070)) {
        const ee::Lifted l = ee::lift(cfg, cfg.functions().at(0x00100070));
        CHECK(l.ok);
        CHECK(l.code.find("!= ra0) q::call_indirect(c, ") != std::string::npos);  // a checked return
        if (failures) std::println(stderr, "{}", l.code);
    }
    if (failures) std::println(stderr, "{}", cfg.summary());
}

// game_key.cpp (the player kit's link needs kTokyobusGameKey): its text, written once and left alone after.
void test_game_key() {
    const std::string text = ee::game_key_source("tbg2");
    CHECK(text.find("extern const char kTokyobusGameKey[];") != std::string::npos);
    CHECK(text.find("const char kTokyobusGameKey[] = \"tbg2\";") != std::string::npos);
    const std::filesystem::path dir = (std::filesystem::temp_directory_path() / "qilin_ee_test_game_key").concat("-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    ee::write_game_key(dir, "tbg2");
    const auto p = dir / "game_key.cpp";
    CHECK(std::filesystem::exists(p));
    std::ifstream in(p, std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) == text);
    in.close();
    const auto when = std::filesystem::last_write_time(p);
    ee::write_game_key(dir, "tbg2");
    CHECK(std::filesystem::last_write_time(p) == when);
    ee::write_game_key(dir, "tbg1");
    std::ifstream again(p, std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(again), std::istreambuf_iterator<char>()) == ee::game_key_source("tbg1"));
    again.close();
    std::filesystem::remove_all(dir, ec);
}

// lift_program's files: an unchanged one left alone (no rebuild), an earlier lift's extra ee_NNN.cpp removed (it would
// define the functions twice), and no temporary left behind.
void test_lift_files() {
    const ps2::LoadedImage img = program();
    const ee::Cfg cfg(img);
    const std::filesystem::path dir = (std::filesystem::temp_directory_path() / "qilin_ee_test_lift_files").concat("-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "ee_other.cpp") << "// not the lifter's\n";
    std::ofstream(dir / "ee_0001.cpp") << "// not a name the lifter writes\n";
    const ee::LiftStats one = ee::lift_program(cfg, dir, 1);  // a file per function
    CHECK(one.files == 2);
    CHECK(std::filesystem::exists(dir / "ee_000.cpp") && std::filesystem::exists(dir / "ee_001.cpp"));
    const auto when = std::filesystem::last_write_time(dir / "ee_functions.cpp");
    const ee::LiftStats all = ee::lift_program(cfg, dir, 400);  // one file
    CHECK(all.files == 1);
    CHECK(std::filesystem::exists(dir / "ee_000.cpp") && !std::filesystem::exists(dir / "ee_001.cpp"));
    CHECK(!std::filesystem::exists(dir / "ee_0001.cpp"));
    CHECK(std::filesystem::exists(dir / "ee_other.cpp"));
    CHECK(std::filesystem::last_write_time(dir / "ee_functions.cpp") == when);
    for (const auto& entry : std::filesystem::directory_iterator(dir)) CHECK(entry.path().extension() != ".tmp");
    // A folder that can't be written (a file in its place): an error saying so.
    std::ofstream(dir / "blocked") << "x";
    std::string message;
    try {
        (void)ee::lift_program(cfg, dir / "blocked", 400);
    } catch (const std::exception& e) {
        message = e.what();
    }
    CHECK(!message.empty());
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

int main() {
    test_decoder();
    test_cfg_and_lift();
    test_back_edges();
    test_short_loops();
    test_port_entries();
    test_nonlocal_shapes();
    test_game_key();
    test_lift_files();
    if (failures) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::println("ee tests passed");
    return 0;
}
