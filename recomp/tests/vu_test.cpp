// qilin_vu_test: the VU decoder and disassembler on hand-encoded instructions (field layouts from the VU
// instruction set), the float core's edge cases, the finder on a synthetic DMA/VIF packet and on a raw blob, and
// the lifter's shape (entries, delay slots, the E bit, timing decisions) on small programs.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "qilin/rt/vu_ops.hpp"
#include "vu.hpp"
#include "vu_find.hpp"
#include "vu_lift.hpp"

using namespace qilin;

namespace {

int failures = 0;

void expect(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what.c_str());
        ++failures;
    }
}

void dis(uint32_t lower, uint32_t upper, const std::string& want_upper, const std::string& want_lower, uint32_t pc = 0) {
    const vu::Insn in = vu::decode(lower, upper);
    const std::string u = vu::disasm_upper(in.upper), l = vu::disasm_lower(in.lower, pc);
    expect(u == want_upper, "upper " + std::to_string(upper) + ": \"" + u + "\" want \"" + want_upper + "\"");
    expect(l == want_lower, "lower " + std::to_string(lower) + ": \"" + l + "\" want \"" + want_lower + "\"");
}

constexpr uint32_t up(uint32_t dest, uint32_t ft, uint32_t fs, uint32_t fd, uint32_t op) {
    return dest << 21 | ft << 16 | fs << 11 | fd << 6 | op;
}
constexpr uint32_t lo40(uint32_t dest, uint32_t ft, uint32_t fs, uint32_t fd, uint32_t op) {
    return 0x80000000u | dest << 21 | ft << 16 | fs << 11 | fd << 6 | op;
}
constexpr uint32_t kNopL = 0x8000033c, kNopU = 0x2ff;

void decoder() {
    dis(kNopL, kNopU, "nop", "nop");
    dis(kNopL, up(0xf, 3, 2, 1, 0x28), "add.xyzw vf1, vf2, vf3", "nop");
    dis(kNopL, up(0xe, 6, 5, 4, 0x18), "mulx.xyz vf4, vf5, vf6x", "nop");
    dis(kNopL, up(0x1, 6, 5, 4, 0x0b), "maddw.w vf4, vf5, vf6w", "nop");
    dis(kNopL, up(0x8, 2, 1, 0, 0x2bc), "adda.x acc, vf1, vf2", "nop");
    dis(kNopL, up(0xf, 2, 1, 0, 0x0bd), "madday.xyzw acc, vf1, vf2y", "nop");
    dis(kNopL, up(0xe, 2, 1, 0, 0x1ff), "clipw.xyz vf1, vf2w", "nop");
    dis(kNopL, up(0xf, 2, 1, 0, 0x17d), "ftoi4.xyzw vf2, vf1", "nop");
    dis(kNopL, up(0xf, 2, 1, 0, 0x13f), "itof15.xyzw vf2, vf1", "nop");
    dis(kNopL, up(0x7, 0, 9, 8, 0x1c), "mulq.yzw vf8, vf9, q", "nop");
    dis(kNopL, up(0x8, 0, 9, 0, 0x23e), "addai.x acc, vf9, i", "nop");
    dis(kNopL, up(0xe, 3, 2, 1, 0x2e), "opmsub.xyz vf1, vf2, vf3", "nop");
    dis(kNopL, up(0xe, 3, 2, 0, 0x2fe), "opmula.xyz acc, vf2, vf3", "nop");
    dis(kNopL, up(0, 0, 0, 0, 0x30), "(invalid upper)", "nop");
    dis(kNopL, 0x400002ff, "nop", "nop");
    expect(vu::decode(kNopL, 0x400002ff).upper.e, "E bit");
    dis(0x3f800000, 0x800002ff, "nop", "loi 0x3f800000 (1)");
    // lower
    dis(0x01e11802, kNopU, "nop", "lq.xyzw vf1, 2(vi3)");
    dis(0x03c11fff, kNopU, "nop", "sq.xyz vf3, -1(vi1)");
    dis(lo40(0xf, 1, 2, 0, 0x37c), kNopU, "nop", "lqi.xyzw vf1, (vi2++)");
    dis(lo40(0x8, 3, 4, 0, 0x37f), kNopU, "nop", "sqd.x vf4, (--vi3)");
    dis(lo40(0, 2, 1, 0, 0x3bc) | 1u << 23, kNopU, "nop", "div q, vf1x, vf2y");
    dis(lo40(0, 2, 1, 0, 0x3be) | 3u << 21 | 2u << 23, kNopU, "nop", "rsqrt q, vf1w, vf2z");
    dis(lo40(0, 0, 0, 0, 0x3bf), kNopU, "nop", "waitq");
    dis(lo40(0, 0, 5, 0, 0x6fc), kNopU, "nop", "xgkick vi5");
    dis(lo40(0, 3, 2, 1, 0x30), kNopU, "nop", "iadd vi1, vi2, vi3");
    dis(lo40(0, 3, 2, 0x1f, 0x32), kNopU, "nop", "iaddi vi3, vi2, -1");
    dis(0x10210199, kNopU, "nop", "iaddiu vi1, vi0, 0x999");
    dis(0x400007ff, kNopU, "nop", "b 0x0000");
    dis(0x52040004, kNopU, "nop", "ibne vi4, vi0, 0x0030", 1);
    dis(0x2c000001 | 1u << 11, kNopU, "nop", "fsand vi0, 0x001");
    dis(0x34000000 | 2u << 16 | 3u << 11, kNopU, "nop", "fmand vi2, vi3");
    dis(lo40(0xe, 0, 4, 0, 0x73c), kNopU, "nop", "esadd p, vf4");
    dis(lo40(0, 0, 4, 0, 0x7fe) | 2u << 21, kNopU, "nop", "eexp p, vf4z");
    dis(lo40(0, 7, 0, 0, 0x6bd), kNopU, "nop", "xitop vi7");
    dis(lo40(0, 7, 0, 0, 0x1fff), kNopU, "nop", "(invalid lower)");
    expect(vu::decode(lo40(0, 3, 2, 1, 0x30), kNopU).lower.writes_vi(nullptr), "iadd writes a VI");
}

void floats() {
    namespace fp = rt::vu::fp;
    const auto f = [](float x) { uint32_t u; std::memcpy(&u, &x, 4); return u; };
    expect(fp::add(f(1.0f), f(2.0f)).v == f(3.0f), "1+2");
    expect(fp::add(f(1.0f), f(-1.0f)).v == 0 && (fp::add(f(1.0f), f(-1.0f)).f & 1), "1-1 = +0, Z");
    expect(fp::sub(f(1.0f), 0x33800000u /* 2^-24 */).v == f(1.0f), "1 - 2^-24: the addend below the ulp is dropped");
    expect(fp::sub(f(1.0f), 0x34400000u /* 1.5 * 2^-23 */).v == 0x3f7ffffeu, "1 - 1.5*2^-23: cut to one ulp");
    expect(fp::add(f(1.0f), 0x33ffffffu).v == f(1.0f), "1 + (just under 2^-23): truncated");
    expect(fp::mul(0x7f800000u, 0x7f800000u).v == 0x7fffffffu && (fp::mul(0x7f800000u, 0x7f800000u).f & 8), "overflow clamps");
    expect(fp::mul(0x7f800000u, f(1.0f)).v == 0x7f800000u, "exponent 255 is a number");
    expect(fp::mul(0x00800000u, 0x00800000u).v == 0 && (fp::mul(0x00800000u, 0x00800000u).f & 4), "underflow");
    expect(fp::add(0x00400000u /* denormal */, f(1.0f)).v == f(1.0f), "denormal is zero");
    expect(fp::div(f(1.0f), 0).v == 0x7fffffffu && fp::div(f(1.0f), 0).status == rt::vu::kStatusD, "1/0");
    expect(fp::div(0, 0).status == rt::vu::kStatusI, "0/0");
    expect(fp::sqrt(f(-4.0f)).v == f(2.0f) && fp::sqrt(f(-4.0f)).status == rt::vu::kStatusI, "sqrt(-4)");
}

void finder() {
    // A DMA end tag, then NOP, MPG (3 instructions at 0x10), and padding: a packet of 2 quadwords after the tag.
    std::vector<uint32_t> w = {0x70000002u, 0, 0, 0x4a030010u,
                               kNopL, kNopU, kNopL, 0x400002ff, kNopL, kNopU, 0, 0};
    std::vector<uint8_t> b(w.size() * 4);
    std::memcpy(b.data(), w.data(), b.size());
    const std::vector<FoundVu> f = vu_find(b, 0x100000, {}, "test");
    expect(f.size() == 1, "one MPG program");
    if (f.size() == 1) {
        expect(f[0].program.load == 0x10 && f[0].program.size() == 3, "its load and size");
        expect(f[0].form == "mpg packet", "its form");
    }
    // A raw blob of 20 NOP pairs, an end, between zeros; the code refers to its start and end.
    std::vector<uint32_t> r(8, 0);
    for (int k = 0; k < 20; ++k) r.push_back(kNopL), r.push_back(kNopU);
    r.push_back(kNopL), r.push_back(0x400002ff), r.push_back(kNopL), r.push_back(kNopU);
    r.insert(r.end(), 8, 0);
    std::vector<uint8_t> rb(r.size() * 4);
    std::memcpy(rb.data(), r.data(), rb.size());
    const uint32_t refs[] = {0x200020u, 0x2000d0u};
    const std::vector<FoundVu> g = vu_find(rb, 0x200000, refs, "test");
    expect(g.size() == 1 && g[0].form == "raw" && g[0].program.size() == 22, "the raw blob between the references");
}

void lifter() {
    // 0: iaddiu vi1, vi0, 3 | 1: (loop) iaddi vi1, vi1, -1 | 2: ibne vi1, vi0, 1 | 3: nop | 4: nop [E] | 5: nop
    VuProgram p;
    p.words = {0x10010003u, kNopU, lo40(0, 1, 1, 0x1f, 0x32), kNopU, 0x52010000u | 0x7fe, kNopU, kNopL, kNopU,
               kNopL, 0x400002ff, kNopL, kNopU};
    VuLiftOptions quirk;
    quirk.branch_reads_old_vi = true;
    const VuLifted l = vu_lift(p, quirk);
    expect(vu_lift(p).stats.old_vi_branches == 0, "by default a branch reads the VI just written");
    expect(l.entries == std::vector<uint32_t>({0, 1, 4}), "entries: start, the loop, after the branch");
    expect(l.code.find("vi1_1 = vi1;") != std::string::npos, "the branch reads vi1 from before the iaddi");
    expect(l.code.find("vu.tpc = 0x6;") != std::string::npos, "the end sets tpc after the delay slot");
    // Registers in locals: vi1 loaded at the top and written back on the way out; vi0 is the constant 0.
    expect(l.code.find("uint16_t vi1 = vu.vi[1];") != std::string::npos, "vi1 in a local");
    expect(l.code.find("L_exit:") != std::string::npos && l.code.find("vu.vi[1] = vi1;") != std::string::npos,
           "vi1 written back at the end");
    expect(l.code.find("vu.vi[0]") == std::string::npos && l.code.find("vu.vf[") == std::string::npos,
           "only the registers the program names are locals");
    expect(l.stats.old_vi_branches == 1, "one quirk branch");
    // A flag read right after a flag write sees the flags from before it: the write lands later (here at the end).
    VuProgram q;
    q.words = {kNopL, up(0xf, 2, 1, 3, 0x28), 0x34000000u | 2u << 16 | 3u << 11, kNopU, kNopL, 0x400002ff, kNopL, kNopU};
    const VuLifted m = vu_lift(q);
    expect(m.stats.delayed_flag_reads == 1 && m.stats.late_flag_writes == 1 && m.code.find("mac_ = fm0;") != std::string::npos,
           "delayed MAC read");
    expect(m.code.find("vu.mac = mac_;") != std::string::npos && m.code.find("vu.status = status_;") != std::string::npos,
           "the flags written back");
    // FCSET three cycles after a CLIPW: the judgement lands after the set and fcget reads it alone (tbg1's clipper).
    // Four cycles after, the judgement has landed and the set replaces it.
    const auto clip_then_set = [](unsigned gap) {
        VuProgram c;
        c.words = {kNopL, up(0xe, 2, 1, 0, 0x1ff)};
        for (unsigned k = 1; k < gap; ++k) c.words.insert(c.words.end(), {kNopL, kNopU});
        c.words.insert(c.words.end(), {0x22000000u, kNopU, 0x38010000u, kNopU, kNopL, 0x400002ff, kNopL, kNopU});
        return vu_lift(c).code;
    };
    expect(clip_then_set(3).find("clip_ = 0x0u;") != std::string::npos &&
               clip_then_set(3).find("clip_ = ((clip_ << 6) | fc0) & 0xffffffu;") != std::string::npos,
           "a set under a judgement in flight: the judgement lands after it");
    expect(clip_then_set(4).find("clip_ = 0x0u;") != std::string::npos && clip_then_set(4).find("fc0") == std::string::npos,
           "a set after the judgement landed replaces it");
    // FSSET one cycle after an FMAC op: the op's flags land after the set (their sticky bits stay set).
    VuProgram st;
    st.words = {kNopL, up(0xf, 0, 0, 1, 0x2c), 0x2a000000u, kNopU, kNopL, 0x400002ff, kNopL, kNopU};
    const VuLifted sl = vu_lift(st);
    expect(sl.stats.flag_sets_in_flight == 1 && sl.code.find("status_ = (status_ & ~0xfu) | fs0;") != std::string::npos,
           "an FSSET under an FMAC op in flight: the op's flags land after it");
    // Block boundaries: a DIV, then a branch that ends the block 4 cycles before Q lands; the next block's mulq
    // reads Q at once (the translation gives it the new Q, the hardware the old): a hazard, and `qilin vu` stops on
    // it. With a waitq first there is none, and a VF result in flight costs the successor a stall only.
    const auto boundary = [](bool wait) {
        VuProgram b;
        b.words = {0x800003bcu, kNopU, 0x52000001u, kNopU, kNopL, kNopU};
        if (wait) b.words.insert(b.words.end(), {0x800003bfu, kNopU});
        b.words.insert(b.words.end(), {kNopL, up(8, 0, 1, 3, 0x1c), kNopL, 0x400002ff, kNopL, kNopU});
        return vu_lift(b);
    };
    const VuLifted bh = boundary(false), bw = boundary(true);
    expect(bh.stats.boundary_edges_in_flight == 1 && bh.stats.boundary_value_hazards == 1 && bh.boundary_notes.size() == 1 &&
               bh.boundary_notes[0] == "0010 -> 0018: Q read before the divider's result lands at 0018",
           "a Q read across a block boundary before the DIV lands: " + (bh.boundary_notes.empty() ? std::string("none") : bh.boundary_notes[0]));
    expect(bw.stats.boundary_value_hazards == 0 && bw.boundary_notes.empty(), "a waitq first: no hazard");
    VuProgram vs;  // add.x vf1 then the branch: the next block's add reads vf1.x 2 cycles early
    vs.words = {kNopL, up(8, 0, 0, 1, 0x28), 0x52000001u, kNopU, kNopL, kNopU, kNopL, up(8, 0, 1, 2, 0x28),
                kNopL, 0x400002ff, kNopL, kNopU};
    const VuLifted vl = vu_lift(vs);
    expect(vl.stats.boundary_value_hazards == 0 && vl.stats.boundary_stall_edges == 1 && vl.stats.boundary_stall_cycles == 1,
           "a VF result in flight across a boundary: a stall of " + std::to_string(vl.stats.boundary_stall_cycles) + " cycle(s), no hazard");
}

// An earlier run's translations that this one has no program for go (--scan-disc's stayed and were built for good);
// this run's, and files that aren't translations, stay.
void stale_files() {
    const std::filesystem::path dir = (std::filesystem::temp_directory_path() / "qilin_vu_test_stale").concat("-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    for (const char* n : {"vu1_00000000000000aa.cpp", "vu1_00000000000000bb.cpp", "vu0_00000000000000cc.cpp",
                          "vu1_00000000000000zz.cpp", "vu_programs_table.cpp", "vu1_short.cpp"})
        std::ofstream(dir / n) << "//\n";
    const size_t removed = remove_stale_vu_files(dir, {"vu1_00000000000000aa"});
    expect(removed == 2, "two stale translations removed, not " + std::to_string(removed));
    expect(std::filesystem::exists(dir / "vu1_00000000000000aa.cpp"), "this run's translation kept");
    expect(!std::filesystem::exists(dir / "vu1_00000000000000bb.cpp") && !std::filesystem::exists(dir / "vu0_00000000000000cc.cpp"),
           "the earlier run's removed");
    expect(std::filesystem::exists(dir / "vu_programs_table.cpp") && std::filesystem::exists(dir / "vu1_short.cpp") &&
               std::filesystem::exists(dir / "vu1_00000000000000zz.cpp"),
           "other files kept");
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

int main() {
    decoder();
    floats();
    finder();
    lifter();
    stale_files();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("vu_test: all passed\n");
    return 0;
}
