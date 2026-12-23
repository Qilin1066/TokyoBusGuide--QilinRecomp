// qilin_vu_difftest: each random program (gen.cpp) from several random starting states, translated against the
// reference interpreter (ref.cpp): every register, the flags, Q/P/I/R, data memory, tpc, the cycle count and the
// XGKICKs must agree bit for bit.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include "cases.hpp"
#include "ref.hpp"

using qilin::rt::vu::Vu;

namespace {

std::vector<uint32_t> g_kicks;
void kick(Vu&, uint32_t a) { g_kicks.push_back(a); }

uint32_t random_float(std::mt19937& r) {
    const auto n = [&](uint32_t m) { return std::uniform_int_distribution<uint32_t>(0, m - 1)(r); };
    switch (n(8)) {
    case 0: return 0;
    case 1: return n(2) << 31 | n(1u << 23);                               // denormal
    case 2: return n(2) << 31 | (250 + n(6)) << 23 | n(1u << 23);          // huge (exponent 255 included)
    case 3: return n(2) << 31 | (1 + n(4)) << 23 | n(1u << 23);            // tiny
    case 4: return static_cast<uint32_t>(static_cast<int32_t>(n(200001)) - 100000);  // an integer (itof)
    default: return n(2) << 31 | (115 + n(25)) << 23 | n(1u << 23);
    }
}

void randomize(Vu& v, std::mt19937& r, std::vector<uint8_t>& mem) {
    v.reset();
    for (unsigned k = 1; k < 32; ++k)
        for (unsigned c = 0; c < 4; ++c) v.vf[k].u[c] = random_float(r);
    for (unsigned k = 1; k < 14; ++k) v.vi[k] = static_cast<uint16_t>(r() & (k < 5 ? 0x3ff : 0xffff));
    for (unsigned c = 0; c < 4; ++c) v.acc.u[c] = random_float(r);
    v.q = random_float(r), v.p = random_float(r), v.i = random_float(r), v.r = 0x3f800000u | (r() & 0x7fffff);
    v.status = r() & 0xfff, v.mac = r() & 0xffff, v.clip = r() & 0xffffff;
    v.top = r() & 0x3ff, v.itop = r() & 0x3ff;
    for (size_t k = 0; k < mem.size(); k += 4) {
        const uint32_t f = random_float(r);
        std::memcpy(&mem[k], &f, 4);
    }
    v.mem = mem.data();
    v.mem_qwords = 1024;
    v.xgkick = kick;
    v.cycles = 0;
}

bool same(const Vu& a, const Vu& b, const std::vector<uint8_t>& ma, const std::vector<uint8_t>& mb, bool flags, char* why,
          size_t n) {
    for (unsigned k = 0; k < 32; ++k)
        for (unsigned c = 0; c < 4; ++c)
            if (a.vf[k].u[c] != b.vf[k].u[c]) return std::snprintf(why, n, "vf%u[%u] %08x vs %08x", k, c, a.vf[k].u[c], b.vf[k].u[c]), false;
    for (unsigned k = 0; k < 16; ++k)
        if (a.vi[k] != b.vi[k]) return std::snprintf(why, n, "vi%u %04x vs %04x", k, a.vi[k], b.vi[k]), false;
    for (unsigned c = 0; c < 4; ++c)
        if (a.acc.u[c] != b.acc.u[c]) return std::snprintf(why, n, "acc[%u] %08x vs %08x", c, a.acc.u[c], b.acc.u[c]), false;
#define CHECK(f) \
    if (a.f != b.f) return std::snprintf(why, n, #f " %llx vs %llx", (unsigned long long)a.f, (unsigned long long)b.f), false;
    CHECK(q) CHECK(p) CHECK(i) CHECK(r) CHECK(clip) CHECK(tpc) CHECK(cycles)
    if (flags) {
        CHECK(status) CHECK(mac)
    }
#undef CHECK
    for (size_t k = 0; k < ma.size(); ++k)
        if (ma[k] != mb[k]) return std::snprintf(why, n, "memory at 0x%zx", k), false;
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const int states = argc > 1 ? std::atoi(argv[1]) : 8;
    std::mt19937 r(12345);
    int failures = 0, runs = 0;
    for (size_t c = 0; c < kVuCaseCount; ++c) {
        const VuCase& k = kVuCases[c];
        for (int s = 0; s < states; ++s) {
            const uint32_t seed = r();
            std::mt19937 ra(seed), rb(seed);
            std::vector<uint8_t> ma(16384), mb(16384);
            Vu a, b;
            randomize(a, ra, ma);
            randomize(b, rb, mb);
            g_kicks.clear();
            if (std::getenv("VU_DIFFTEST_TRACE")) std::fprintf(stderr, "case %zu state %d\n", c, s);
            k.fn(a, k.load);
            const std::vector<uint32_t> kicks_a = g_kicks;
            g_kicks.clear();
            const char* why = "";
            if (!vuref::run(b, k.words, k.size, k.load, k.load, &why)) {
                std::printf("case %zu state %d: the reference stopped: %s\n", c, s, why);
                ++failures;
                continue;
            }
            char diff[160];
            ++runs;
            const bool want_ok = k.expect_vi1 < 0 || (a.vi[1] == k.expect_vi1 && b.vi[1] == k.expect_vi1);
            if (!same(a, b, ma, mb, k.flags_at_exit, diff, sizeof diff) || kicks_a != g_kicks || !want_ok) {
                if (kicks_a != g_kicks) std::snprintf(diff, sizeof diff, "xgkick sequence");
                if (!want_ok)
                    std::snprintf(diff, sizeof diff, "vi1 %04x (translation) / %04x (reference), want %04x", a.vi[1], b.vi[1],
                                  static_cast<unsigned>(k.expect_vi1));
                std::printf("case %zu state %d: %s\n", c, s, diff);
                if (++failures > 20) return 1;
            }
        }
    }
    std::printf("%d runs of %zu programs, %d failures\n", runs, kVuCaseCount, failures);
    return failures ? 1 : 0;
}
