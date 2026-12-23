// Finding VU microprograms, and `qilin vu` (vu_find.hpp; docs/vu.md).
#include "vu_find.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <print>
#include <set>
#include <stdexcept>

#include "bytes.hpp"
#include "identify.hpp"
#include "out_file.hpp"
#include "qilin/path.hpp"
#include "unchecked.hpp"
#include "vu.hpp"

namespace qilin {

namespace {

bool valid_program(std::span<const uint32_t> words) {
    bool end = false;
    for (size_t k = 0; k + 1 < words.size(); k += 2) {
        const vu::Insn in = vu::decode(words[k], words[k + 1]);
        if (!in.valid()) return false;
        end |= in.upper.e;
    }
    return end;
}

struct Chunk {
    uint32_t load;           // instruction index
    std::vector<uint32_t> words;
    uint32_t at;             // address of the first word
};

// One VIF stream: `s` with s[0] at physical alignment 0 mod 16 + `phase`. Returns false if it doesn't parse.
bool parse_vif(std::span<const uint8_t> s, size_t pos, size_t end, uint32_t addr_of_pos0, std::vector<Chunk>& mpgs,
               std::vector<uint32_t>& mscal) {
    unsigned cl = 1, wl = 1;
    while (pos + 4 <= end) {
        const uint32_t code = read_le32(s.data() + pos);
        pos += 4;
        const unsigned cmd = (code >> 24) & 0x7f, num = (code >> 16) & 0xff, imm = code & 0xffff;
        switch (cmd) {
        case 0x00: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x10: case 0x11: case 0x13:
            break;
        case 0x01: cl = imm & 0xff, wl = (imm >> 8) & 0xff; break;
        case 0x14: case 0x15: case 0x17:
            if (cmd != 0x17) mscal.push_back(imm);
            break;
        case 0x20: pos += 4; break;
        case 0x30: case 0x31: pos += 16; break;
        case 0x4a: {
            const unsigned n = num ? num : 256;
            pos = (pos + 7) & ~size_t(7);
            if (pos + n * 8 > end) return false;
            Chunk c{imm, {}, addr_of_pos0 + static_cast<uint32_t>(pos)};
            c.words.resize(n * 2);
            for (unsigned k = 0; k < n * 2; ++k) c.words[k] = read_le32(s.data() + pos + 4 * k);
            pos += n * 8;
            mpgs.push_back(std::move(c));
            break;
        }
        case 0x50: case 0x51: {
            const size_t q = imm ? imm : 65536;
            pos = (pos + 15) & ~size_t(15);
            pos += q * 16;
            break;
        }
        default:
            if (cmd >= 0x60) {
                const unsigned vn = (cmd >> 2) & 3, vl = cmd & 3;
                const unsigned n = num ? num : 256;
                unsigned elems = n;
                if (wl > cl && wl) elems = (n / wl) * cl + std::min(n % wl, cl);
                const unsigned bits_per = vl == 3 ? 16 : (32u >> vl) * (vn + 1);
                if (vl == 3 && vn != 3) return false;
                pos += ((size_t(elems) * bits_per + 31) / 32) * 4;
                break;
            }
            return false;
        }
    }
    return pos == end;
}

// Programs from the contiguous MPG chunks of one packet.
void programs_from_chunks(std::vector<Chunk> chunks, const std::string& where, uint32_t tag_at,
                          const std::vector<uint32_t>& mscal, std::vector<FoundVu>& out) {
    std::sort(chunks.begin(), chunks.end(), [](const Chunk& a, const Chunk& b) { return a.load < b.load; });
    size_t i = 0;
    while (i < chunks.size()) {
        FoundVu f;
        f.form = "mpg packet";
        f.where = where;
        f.address = tag_at;
        f.program.load = chunks[i].load;
        f.program.words = chunks[i].words;
        size_t j = i + 1;
        while (j < chunks.size() && chunks[j].load == f.program.load + f.program.size()) {
            f.program.words.insert(f.program.words.end(), chunks[j].words.begin(), chunks[j].words.end());
            ++j;
        }
        if (valid_program(f.program.words)) {
            for (uint32_t m : mscal)
                if (m >= f.program.load && m < f.program.load + f.program.size()) f.program.extra_entries.push_back(m);
            f.note = std::format("{} MPG command(s)", j - i);
            out.push_back(std::move(f));
        }
        i = j;
    }
}

void find_packets(std::span<const uint8_t> b, uint32_t base, const std::string& where, std::vector<FoundVu>& out,
                  std::vector<std::pair<uint32_t, uint32_t>>& covered) {
    std::vector<uint8_t> tmp;
    for (size_t o = (16 - (base & 15)) & 15; o + 16 <= b.size(); o += 16) {
        const uint32_t t0 = read_le32(b.data() + o), t1 = read_le32(b.data() + o + 4);
        const unsigned qwc = t0 & 0xffff, id = (t0 >> 28) & 7;
        if ((t0 & 0x0fff0000u) != 0 || qwc == 0) continue;
        std::vector<Chunk> mpgs;
        std::vector<uint32_t> mscal;
        bool ok = false;
        if (id == 3 || id == 4 || id == 0) {  // ref, refs, refe: the data is at t1
            const uint32_t a = t1 & 0x7ffffff0u;
            if (a < base || uint64_t(a) - base + qwc * 16ull > b.size()) continue;
            tmp.assign(16 + qwc * 16, 0);
            std::copy_n(b.data() + o + 8, 8, tmp.data() + 8);
            std::copy_n(b.data() + (a - base), qwc * 16, tmp.data() + 16);
            // (MPG data positions inside tmp map to a - 16 + pos for pos >= 16.)
            ok = parse_vif(tmp, 8, tmp.size(), a - 16, mpgs, mscal);
        } else {
            const size_t end = o + 16 + size_t(qwc) * 16;
            if (end > b.size()) continue;
            ok = parse_vif(b, o + 8, end, base, mpgs, mscal);
        }
        if (!ok || mpgs.empty()) continue;
        const size_t before = out.size();
        programs_from_chunks(std::move(mpgs), where, base + static_cast<uint32_t>(o), mscal, out);
        for (size_t k = before; k < out.size(); ++k)
            covered.emplace_back(base + static_cast<uint32_t>(o), base + static_cast<uint32_t>(o) + 16 + qwc * 16);
    }
}

bool is_nop_pair(uint32_t lo, uint32_t up) { return lo == 0x8000033cu && (up & 0x07ffffffu) == 0x2ffu; }

void find_raw(std::span<const uint8_t> b, uint32_t base, std::span<const uint32_t> refs, const std::string& where,
              std::vector<FoundVu>& out, const std::vector<std::pair<uint32_t, uint32_t>>& covered) {
    std::vector<size_t> nops;
    for (size_t o = (8 - (base & 7)) & 7; o + 8 <= b.size(); o += 8)
        if (is_nop_pair(read_le32(b.data() + o), read_le32(b.data() + o + 4))) nops.push_back(o);
    const auto valid_at = [&](size_t o) {
        const uint32_t lo = read_le32(b.data() + o), up = read_le32(b.data() + o + 4);
        return !(lo == 0 && up == 0) && vu::decode(lo, up).valid();
    };
    std::set<uint32_t> ref_set(refs.begin(), refs.end());
    size_t i = 0;
    while (i < nops.size()) {
        size_t j = i + 1;
        while (j < nops.size() && nops[j] - nops[j - 1] < 2048) ++j;
        const size_t first = nops[i], last = nops[j - 1], count = j - i;
        i = j;
        if (count < 16) continue;
        const uint32_t a_first = base + static_cast<uint32_t>(first);
        if (std::any_of(covered.begin(), covered.end(), [&](auto r) { return a_first >= r.first && a_first < r.second; }))
            continue;
        size_t lo = first, hi = last + 8;
        while (lo >= 8 && valid_at(lo - 8)) lo -= 8;
        while (hi + 8 <= b.size() && valid_at(hi)) hi += 8;
        // Snap to what the code refers to: the start at or after `lo`, the end at or after the last NOP.
        uint32_t start = base + static_cast<uint32_t>(lo), stop = base + static_cast<uint32_t>(hi);
        std::string note = "bounds: valid instructions";
        if (auto it = ref_set.lower_bound(start); it != ref_set.end() && *it <= a_first && (*it & 7) == 0) {
            start = *it;
            note = "start: referred to by the code";
        }
        if (auto it = ref_set.lower_bound(base + static_cast<uint32_t>(last) + 8);
            it != ref_set.end() && *it <= stop + 256 && (*it & 7) == 0 && uint64_t(*it) - base <= b.size()) {
            stop = *it;
            note += ", end: referred to by the code";
        }
        FoundVu f;
        f.form = "raw";
        f.where = where;
        f.address = start;
        f.program.load = 0;
        for (uint32_t a = start; a < stop; a += 4) f.program.words.push_back(read_le32(b.data() + (a - base)));
        f.note = note + "; load address assumed 0";
        if (f.program.size() > 0) out.push_back(std::move(f));
    }
}

}  // namespace

std::vector<uint32_t> ee_address_constants(std::span<const uint8_t> code, uint32_t base) {
    std::vector<uint32_t> out;
    const size_t n = code.size() / 4;
    for (size_t k = 0; k < n; ++k) {
        const uint32_t w = read_le32(code.data() + 4 * k);
        if ((w >> 26) != 0x0f) continue;  // lui
        const unsigned rt = (w >> 16) & 31;
        for (size_t m = k + 1; m < std::min(n, k + 12); ++m) {
            const uint32_t x = read_le32(code.data() + 4 * m);
            const unsigned op = x >> 26, rs = (x >> 21) & 31;
            if ((op == 0x09 || op == 0x19) && rs == rt)
                out.push_back((w << 16) + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(x & 0xffff))));
            else if (op == 0x0d && rs == rt)
                out.push_back((w << 16) | (x & 0xffff));
        }
    }
    (void)base;
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::vector<VuBranchPatch> vu_branch_patches(std::span<const uint8_t> code, uint32_t code_base,
                                             std::span<const uint8_t> image, uint32_t image_base) {
    // What a register holds, as far as straight-line code shows.
    enum class K { Unknown, Const, Indexed, Loaded, Rel, Offset, Branch };
    struct V {
        K k = K::Unknown;
        uint32_t a = 0, b = 0;  // Const: a; Indexed: base a; Loaded: from table a; Rel/Offset/Branch: table a, minus b
    };
    std::array<V, 32> r{};
    const auto reset = [&r] {
        r.fill(V{});
        r[0] = {K::Const, 0, 0};
    };
    reset();
    std::vector<VuBranchPatch> out;
    std::set<uint32_t> mpg_sites;  // MPG headers of one instruction built (their addresses)
    const size_t n = code.size() / 4;
    for (size_t k = 0; k < n; ++k) {
        const uint32_t w = read_le32(code.data() + 4 * k);
        const unsigned op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31, fn = w & 63;
        const uint32_t imm = w & 0xffff;
        const uint32_t simm = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(imm)));
        const V s1 = r[rs], s2 = r[rt];
        V v{};
        int dest = -1;
        if (op == 0) {
            dest = static_cast<int>(rd);
            if (fn == 0x08 || fn == 0x09) {  // jr / jalr: a function's end (or a call): nothing is known after
                reset();
                continue;
            }
            if (fn == 0x21 || fn == 0x2d || fn == 0x25) {  // addu, daddu, or
                if (rt == 0) v = s1;
                else if (rs == 0) v = s2;
                else if (s1.k == K::Const && s2.k == K::Const) v = {K::Const, fn == 0x25 ? (s1.a | s2.a) : s1.a + s2.a, 0};
                else if (fn != 0x25 && (s1.k == K::Const) != (s2.k == K::Const)) v = {K::Indexed, s1.k == K::Const ? s1.a : s2.a, 0};
                else if (fn == 0x25 && ((s1.k == K::Const && s1.a == 0x40000000u && s2.k == K::Offset) ||
                                        (s2.k == K::Const && s2.a == 0x40000000u && s1.k == K::Offset))) {
                    const V& o = s1.k == K::Offset ? s1 : s2;
                    v = {K::Branch, o.a, o.b};
                }
                if (v.k == K::Const && (v.a >> 16) == 0x4a01u) mpg_sites.insert(v.a & 0xffffu);  // MPG, 1 instruction
            } else if (fn == 0x23 || fn == 0x2f) {  // subu, dsubu
                if (s1.k == K::Loaded && s2.k == K::Const) v = {K::Rel, s1.a, s2.a};
                else if (s1.k == K::Const && s2.k == K::Const) v = {K::Const, s1.a - s2.a, 0};
            }
        } else if (op == 0x0f) {  // lui
            dest = static_cast<int>(rt), v = {K::Const, imm << 16, 0};
        } else if (op == 0x09 || op == 0x19) {  // addiu, daddiu
            dest = static_cast<int>(rt);
            if (s1.k == K::Const) v = {K::Const, s1.a + simm, 0};
        } else if (op == 0x0d) {  // ori
            dest = static_cast<int>(rt);
            if (s1.k == K::Const) v = {K::Const, s1.a | imm, 0};
        } else if (op == 0x0c) {  // andi
            dest = static_cast<int>(rt);
            if (s1.k == K::Rel && imm == 0x7ff) v = {K::Offset, s1.a, s1.b};
        } else if (op == 0x23) {  // lw
            dest = static_cast<int>(rt);
            if (s1.k == K::Indexed) v = {K::Loaded, s1.a + simm, 0};
        } else if (op == 0x1c || (op >= 0x0a && op <= 0x0e) || op == 0x18 || op == 0x1a || op == 0x1b || op == 0x1e ||
                   (op >= 0x20 && op <= 0x27) || op == 0x37) {
            dest = static_cast<int>(op == 0x1c ? rd : rt);  // MMI (rd), the other immediates and loads (rt)
        } else if (op == 0x03) {
            reset();  // jal: a call (its registers are the callee's)
            continue;
        }
        if (dest <= 0) continue;
        r[static_cast<size_t>(dest)] = v;
        if (v.k == K::Branch && v.b >= 1) {
            VuBranchPatch p;
            p.site = v.b - 1;
            p.table = v.a;
            p.ee_at = code_base + static_cast<uint32_t>(4 * k);
            out.push_back(std::move(p));
        }
    }
    // Keep the ones whose site the same code uploads as an MPG of one instruction; read their tables.
    std::vector<VuBranchPatch> kept;
    for (VuBranchPatch& p : out) {
        if (!mpg_sites.contains(p.site)) continue;
        for (uint32_t i = 0; i < 64; ++i) {
            const uint32_t at = p.table + 4 * i;
            if (at < image_base || at + 4 > image_base + image.size()) break;
            const uint32_t t = read_le32(image.data() + (at - image_base));
            if (t == 0 || t >= 0x800) break;  // past VU1's micro memory: the table's end
            p.targets.push_back(t);
        }
        if (p.targets.empty()) throw std::runtime_error(std::format("the VU branch the EE code at 0x{:08x} builds has no targets at 0x{:08x}", p.ee_at, p.table));
        kept.push_back(std::move(p));
    }
    return kept;
}

std::vector<FoundVu> vu_find(std::span<const uint8_t> bytes, uint32_t base, std::span<const uint32_t> refs,
                             const std::string& where) {
    std::vector<FoundVu> found;
    std::vector<std::pair<uint32_t, uint32_t>> covered;
    find_packets(bytes, base, where, found, covered);
    find_raw(bytes, base, refs, where, found, covered);
    for (FoundVu& f : found) {
        // VU1 when it can't be VU0 (bigger than VU0's 4 KiB of micro memory, or it kicks the GIF); else VU1 too,
        // as both games use VU0 in macro mode only (docs/vu.md).
        f.program.unit = 1;
        std::sort(f.program.extra_entries.begin(), f.program.extra_entries.end());
    }
    // One entry per distinct program (the same packet can be in the data more than once).
    std::vector<FoundVu> out;
    std::set<uint64_t> seen;
    for (FoundVu& f : found) {
        const uint64_t h = f.program.hash();
        if (!seen.insert(h).second) {
            for (FoundVu& o : out)
                if (o.program.hash() == h) o.note += std::format("; also at 0x{:08x}", f.address);
            continue;
        }
        out.push_back(std::move(f));
    }
    return out;
}

// ---------------------------------------------------------------- qilin vu

namespace {

// Whole or not at all, and an unchanged file left alone (out_file.hpp).
void write_text(const std::filesystem::path& p, const std::string& text) { write_file_if_changed(p, text); }

}  // namespace

namespace {

int vu_command(const cli::Args& a);

}  // namespace

size_t remove_stale_vu_files(const std::filesystem::path& out, const std::set<std::string>& kept) {
    std::vector<std::filesystem::path> stale;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(out, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = utf8_path(it->path().filename());
        if (name.size() != 4 + 16 + 4 || !(name.starts_with("vu0_") || name.starts_with("vu1_")) || !name.ends_with(".cpp")) continue;
        if (!std::ranges::all_of(name.substr(4, 16), [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); })) continue;
        if (!kept.contains(name.substr(0, 20))) stale.push_back(it->path());
    }
    if (ec) throw std::runtime_error(std::format("can't list {}: {}", utf8_path(out), ec.message()));
    for (const auto& p : stale) std::filesystem::remove(p);
    return stale.size();
}

// An unchecked build's translation that stops says so with the disc's hashes (unchecked.hpp).
int cmd_vu(const cli::Args& a) {
    if (const auto out = a.option("out"); out && out->empty()) throw cli::UsageError("--out needs a folder");
    if (!a.has("unchecked")) return vu_command(a);
    try {
        return vu_command(a);
    } catch (const std::exception& e) {
        // The error is the translation's: if the disc can't even be opened again to name it, that one is reported
        // (the second error from open_game used to replace it).
        const std::exception_ptr first = std::current_exception();
        const std::filesystem::path disc = native_path(a.at(0));
        std::string stop;
        try {
            const Game g = open_game(disc, true);
            if (g.info) std::rethrow_exception(first);
            stop = unchecked_stop(g, disc, "vu", e.what());
        } catch (...) {
            std::rethrow_exception(first);
        }
        std::println(stderr, "{}", stop);
        return 1;
    }
}

namespace {

int vu_command(const cli::Args& a) {
    if (a.at(0).empty()) {
        std::println(stderr, "qilin vu: give the game (an .iso or a folder)");
        return 2;
    }
    // --unchecked: another version of either disc (unchecked.hpp), named before anything is translated.
    const std::filesystem::path disc = native_path(a.at(0));
    const Game g = open_game(disc, a.has("unchecked"));
    if (!g.info) {
        try {
            std::println("{}", unchecked_notice(g, unchecked_game(g, disc, "vu")));
        } catch (const UncheckedStop& e) {
            std::println(stderr, "{}", e.what());
            return 1;
        }
    }
    const ps2::LoadedImage& img = g.image;
    std::vector<uint32_t> refs;
    for (const auto& r : img.code) {
        const auto code = std::span(img.memory).subspan(r.begin - img.base, r.end - r.begin);
        const std::vector<uint32_t> c = ee_address_constants(code, r.begin);
        refs.insert(refs.end(), c.begin(), c.end());
    }
    std::sort(refs.begin(), refs.end());
    std::vector<FoundVu> found = vu_find(img.memory, img.base, refs, "ELF");
    for (const auto& r : img.code) {
        const auto code = std::span(img.memory).subspan(r.begin - img.base, r.end - r.begin);
        for (const VuBranchPatch& p : vu_branch_patches(code, r.begin, img.memory, img.base)) {
            bool placed = false;
            for (FoundVu& f : found) {
                const VuProgram& pr = f.program;
                if (p.site < pr.load || p.site >= pr.load + pr.size()) continue;
                if (vu::decode(pr.words[2 * (p.site - pr.load)], pr.words[2 * (p.site - pr.load) + 1]).lower.op != vu::LOp::B) continue;
                auto& t = f.program.patched_branches[p.site];
                for (uint32_t x : p.targets)
                    if (std::find(t.begin(), t.end(), x) == t.end()) t.push_back(x);
                std::sort(t.begin(), t.end());
                placed = true;
            }
            std::string list;
            for (uint32_t x : p.targets) list += std::format(" 0x{:x}", x);
            std::println("VU branch patched at run time: 0x{:04x} (built by the EE at 0x{:08x}), targets from 0x{:08x}:{}{}",
                         p.site, p.ee_at, p.table, list, placed ? "" : " (in no program found: ignored)");
        }
    }
    if (a.has("scan-disc")) {
        size_t scanned = 0;
        for (const disc::Entry& e : g.disc->files()) {
            if (e.size == 0 || e.size > (512ull << 20)) continue;  // the padding files (NULL.*, DUMMY.DAT)
            if (disc::Disc::normalize(e.path) == g.cnf.elf) continue;
            std::vector<uint8_t> bytes(static_cast<size_t>(e.size));
            try {
                g.disc->read(e, 0, bytes);
            } catch (const std::exception& x) {
                std::println("scanned {}: not readable ({})", e.path, x.what());
                continue;
            }
            std::vector<FoundVu> more = vu_find(bytes, 0, {}, e.path);
            if (!more.empty() || a.has("verbose")) std::println("scanned {} ({} bytes): {} program(s)", e.path, e.size, more.size());
            ++scanned;
            for (FoundVu& f : more) found.push_back(std::move(f));
        }
        std::println("scanned {} disc file(s) besides the boot ELF", scanned);
    }
    VuLiftOptions opt;
    opt.all_entries = a.has("all-entries");
    // The flags a program leaves can only be read by the game's programs (nothing else reads VU1's MAC or status:
    // VU0 micro mode is unused, docs/vu.md): if none of them reads one, it is dead at every program's end.
    opt.mac_live_at_exit = opt.status_live_at_exit = false;
    for (const FoundVu& f : found)
        for (uint32_t k = 0; k < f.program.size(); ++k) {
            switch (vu::decode(f.program.words[2 * k], f.program.words[2 * k + 1]).lower.op) {
            case vu::LOp::Fmand: case vu::LOp::Fmeq: case vu::LOp::Fmor: opt.mac_live_at_exit = true; break;
            case vu::LOp::Fsand: case vu::LOp::Fseq: case vu::LOp::Fsor: case vu::LOp::Fsset: opt.status_live_at_exit = true; break;
            default: break;
            }
        }
    std::println("flags read after a program's end: MAC {}, status {}", opt.mac_live_at_exit ? "yes" : "no",
                 opt.status_live_at_exit ? "yes" : "no");
    std::println("{}: {} VU program(s)", g.info ? g.info->key : "game", found.size());
    std::string table = "// Written by `qilin vu` from the game: do not edit, do not commit.\n#include <cstddef>\n#include \"qilin/rt/vu.hpp\"\n\n";
    std::string entries_code = "namespace {\n";
    std::string rows;
    const auto out_dir = a.option("out");
    if (out_dir) std::filesystem::create_directories(native_path(*out_dir));
    size_t index = 0;
    std::set<std::string> written;
    for (const FoundVu& f : found) {
        const uint64_t h = f.program.hash();
        const VuLifted l = vu_lift(f.program, opt);
        written.insert(l.name);
        std::println("  {}  VU{} load 0x{:04x} size {:4} insns ({:5} bytes)  {} at 0x{:08x} in {} ({})", l.name, f.program.unit,
                     f.program.load, f.program.size(), f.program.size() * 8, f.form, f.address, f.where, f.note);
        std::println("      entries {}, delayed flag reads {}, Q/P read before landing {}, branches on a just-written VI {}, undefined {}",
                     l.stats.entries, l.stats.delayed_flag_reads, l.stats.early_q_reads, l.stats.old_vi_branches, l.stats.invalid);
        std::println("      FMAC ops {}, of which without flags (nothing reads them) {}; FSSET/FCSET under a flag write in flight {}, flag writes landing late {}",
                     l.stats.flag_ops, l.stats.flagless_ops, l.stats.flag_sets_in_flight, l.stats.late_flag_writes);
        std::println("      block boundaries with a result in flight {}: reads before it lands {}, stalls {} ({} cycles); jr/jalr with one {} (reads at an entry they may reach {})",
                     l.stats.boundary_edges_in_flight, l.stats.boundary_value_hazards, l.stats.boundary_stall_edges,
                     l.stats.boundary_stall_cycles, l.stats.boundary_through_register, l.stats.boundary_possible_hazards);
        for (const std::string& n : l.boundary_notes) std::println("        {}", n);
        // The translation drains the pipeline at each block's end: a read in the next block of a result still in
        // flight would get the new value where the hardware gives the old one. Neither game has one; a program that
        // does stops here rather than being translated wrongly.
        if (l.stats.boundary_value_hazards)
            throw std::runtime_error(std::format("{}: {} read(s) of a result still in flight across a block boundary (listed above), "
                                                 "which the translation would give the new value (docs/vu.md, \"Block boundaries\")",
                                                 l.name, l.stats.boundary_value_hazards));
        if (a.has("disasm"))
            for (uint32_t k = 0; k < f.program.size(); ++k) {
                const uint32_t pc = f.program.load + k;
                std::println("    {:04x}: {:08x} {:08x}  {}", pc * 8, f.program.words[2 * k + 1], f.program.words[2 * k],
                             vu::disasm(vu::decode(f.program.words[2 * k], f.program.words[2 * k + 1]), pc));
            }
        if (!out_dir) continue;
        write_text(native_path(*out_dir) / native_path(l.name + ".cpp"),
                   "// Written by `qilin vu` from the game: do not edit, do not commit.\n#include \"qilin/rt/vu_ops.hpp\"\n\n"
                   "#if defined(__GNUC__)\n#pragma GCC diagnostic ignored \"-Wunused-label\"\n#endif\n\n" +
                       l.code);
        table += std::format("void {}(qilin::rt::vu::Vu&, uint32_t);\n", l.name);
        entries_code += std::format("const uint32_t kWords{}[] = {{", index);
        for (size_t k = 0; k < f.program.words.size(); ++k)
            entries_code += std::format("{}0x{:08x}u,", k % 8 ? "" : "\n    ", f.program.words[k]);
        entries_code += "\n};\n";
        entries_code += std::format("const uint32_t kEntries{}[] = {{", index);
        for (size_t k = 0; k < l.entries.size(); ++k) entries_code += std::format("{}0x{:x},", k % 16 ? "" : "\n    ", l.entries[k]);
        entries_code += "\n};\n";
        std::string patched = "nullptr";
        if (!l.patched.empty()) {
            entries_code += std::format("const uint32_t kPatched{}[] = {{", index);
            for (uint32_t x : l.patched) entries_code += std::format("0x{:x},", x);
            entries_code += "};\n";
            patched = std::format("kPatched{}", index);
        }
        rows += std::format("    {{0x{:016x}ull, {}, 0x{:x}, {}, kWords{}, {}, kEntries{}, {}, {}, {}}},\n", h, f.program.unit,
                            f.program.load, f.program.size(), index, l.name, index, l.entries.size(), patched, l.patched.size());
        ++index;
    }
    if (out_dir) {
        table += "\n" + entries_code + "}  // namespace\n\n";
        table += "extern const qilin::rt::vu::ProgramEntry kVuPrograms[];\nextern const std::size_t kVuProgramCount;\n";
        if (rows.empty()) rows = "    {0, 0, 0, 0, nullptr, nullptr, nullptr, 0, nullptr, 0},\n";  // (no programs: an empty table)
        table += "const qilin::rt::vu::ProgramEntry kVuPrograms[] = {\n" + rows + "};\n";
        table += std::format("const std::size_t kVuProgramCount = {};\n", index);
        write_text(native_path(*out_dir) / "vu_programs_table.cpp", table);
        if (const size_t removed = remove_stale_vu_files(native_path(*out_dir), written))
            std::println("removed {} translation(s) an earlier run left that this one has no program for", removed);
        std::println("wrote {} program(s) and vu_programs_table.cpp to {}", index, *out_dir);
    }
    return 0;
}

}  // namespace

}  // namespace qilin
