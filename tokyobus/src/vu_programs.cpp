// The VUs at run time (vu_programs.hpp; docs/vu.md, "At run time").
#include "vu_programs.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "qilin/rt/report.hpp"

namespace tokyobus {

VuUnits::VuUnits(std::span<const ProgramEntry> programs) : programs_(programs) {
    for (unsigned u = 0; u < 2; ++u) {
        const uint32_t bytes = u ? 16384u : 4096u;
        data_[u].assign(bytes, 0);
        code_[u].assign(bytes / 4, 0);
        written_[u].assign(bytes / 8, 0);
        Vu& v = vu_[u];
        v.unit = u;
        v.mem = data_[u].data();
        v.mem_qwords = bytes / 16;
        v.xgkick = &VuUnits::xgkick;
        v.user = this;
        v.micro = code_[u].data();
    }
}

// Micro memory holds program `p`: its words, but for the branches the game patches (any `B`, the upper word as
// translated).
bool VuUnits::holds(unsigned unit, const ProgramEntry& p) const {
    const uint32_t* m = &code_[unit][2 * p.load];
    if (p.patched_count == 0) return std::memcmp(m, p.words, size_t(p.size) * 8) == 0;
    uint32_t next = 0;  // the next patched site (sorted)
    for (uint32_t k = 0; k < p.size; ++k) {
        if (next < p.patched_count && p.patched[next] == p.load + k) {
            ++next;
            if (!qilin::rt::vu::is_b(m[2 * k]) || m[2 * k + 1] != p.words[2 * k + 1]) return false;
            continue;
        }
        if (m[2 * k] != p.words[2 * k] || m[2 * k + 1] != p.words[2 * k + 1]) return false;
    }
    return true;
}

void VuUnits::code_written(unsigned unit, uint32_t address, uint32_t bytes) {
    unit &= 1;
    const uint32_t size = code_bytes(unit);
    for (uint32_t k = address / 8; k < (address + bytes + 7) / 8 && k < size / 8; ++k) written_[unit][k] = 1;
    ++generation_[unit];
}

void VuUnits::upload(unsigned unit, uint32_t pc, const uint32_t* words, uint32_t count) {
    unit &= 1;
    const uint32_t n = code_bytes(unit) / 8;
    bool changed = false;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t at = (pc + k) % n;
        uint32_t* d = &code_[unit][2 * at];
        if (d[0] != words[2 * k] || d[1] != words[2 * k + 1] || !written_[unit][at]) changed = true;
        d[0] = words[2 * k], d[1] = words[2 * k + 1];
        written_[unit][at] = 1;
    }
    if (changed) ++generation_[unit];  // the same program uploaded again changes nothing
}

void VuUnits::tops(unsigned unit, uint32_t itop, uint32_t top) {
    vu_[unit & 1].itop = itop;
    vu_[unit & 1].top = top;
}

const ProgramEntry* VuUnits::lookup(unsigned unit, uint32_t pc) {
    unit &= 1;
    Cached& c = current_[unit];
    if (c.program && c.generation == generation_[unit] && pc >= c.program->load && pc < c.program->load + c.program->size)
        return c.program;
    const ProgramEntry* best = nullptr;
    const uint32_t n = code_bytes(unit) / 8;
    for (const ProgramEntry& p : programs_) {
        if (!p.fn || p.unit != unit || pc < p.load || pc >= p.load + p.size || p.load + p.size > n) continue;
        if (best && best->size >= p.size) continue;
        ++matches_[unit];
        if (holds(unit, p)) best = &p;
    }
    c.program = best;
    c.generation = generation_[unit];
    return best;
}

void VuUnits::unknown(unsigned unit, uint32_t pc) {
    // The uploaded run of instructions around pc: its hash is what `qilin vu` would call the program.
    const uint32_t n = code_bytes(unit) / 8;
    uint32_t lo = pc % n, hi = pc % n;
    while (lo > 0 && written_[unit][lo - 1]) --lo;
    while (hi < n && written_[unit][hi]) ++hi;
    const uint64_t h = qilin::rt::vu::program_hash(lo, reinterpret_cast<const uint8_t*>(&code_[unit][2 * lo]), size_t(hi - lo) * 8);
    // TOKYOBUS_VU_DUMP=<file> (a development aid): the micro memory written to the file, for comparing.
    if (const char* path = std::getenv("TOKYOBUS_VU_DUMP"))
        if (std::FILE* f = std::fopen(path, "wb")) {
            std::fwrite(&code_[unit][0], 1, code_bytes(unit), f);
            std::fclose(f);
        }
    qilin::rt::fatal("VU%u: no translation for the program started at 0x%04x: micro memory 0x%04x-0x%04x (%u instructions) "
                     "hashes to %016llx with load address 0x%04x (docs/vu.md: find it with `qilin vu`)",
                     unit, pc, lo, hi, hi - lo, static_cast<unsigned long long>(h), lo);
}

void VuUnits::run(unsigned unit, uint32_t pc) {
    unit &= 1;
    Vu& v = vu_[unit];
    if (pc == kVuRunContinue) pc = v.tpc;
    pc %= code_bytes(unit) / 8;
    const ProgramEntry* p = lookup(unit, pc);
    if (!p) unknown(unit, pc);
    ++runs_[unit];
    p->fn(v, pc);
}

void VuUnits::run_hash(unsigned unit, uint64_t hash, uint32_t pc) {
    unit &= 1;
    for (const ProgramEntry& p : programs_) {
        if (p.hash != hash || p.unit != unit || !p.fn) continue;
        if (!holds(unit, p))
            qilin::rt::fatal("VU%u: program %016llx is not the one in micro memory", unit, static_cast<unsigned long long>(hash));
        ++runs_[unit];
        p.fn(vu_[unit], pc);
        return;
    }
    qilin::rt::fatal("VU%u: no translated program %016llx", unit, static_cast<unsigned long long>(hash));
}

void VuUnits::xgkick(Vu& v, uint32_t qword) {
    auto* self = static_cast<VuUnits*>(v.user);
    if (v.unit != 1) qilin::rt::fatal("XGKICK on VU0");
    if (!self->gif) qilin::rt::fatal("VU1 XGKICK at 0x%03x: no GIF path (the machine sets VuUnits::gif)", qword);
    const auto* q = reinterpret_cast<const qilin::rt::ee::U128*>(v.mem);
    self->gif(std::span(q + qword, v.mem_qwords - qword));
}

}  // namespace tokyobus
