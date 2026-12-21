// The VUs at run time (vu_programs.hpp; docs/vu.md, "At run time").
#include "vu_programs.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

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
    if (const char* spec = std::getenv("TOKYOBUS_VU_RECORD")) {
        std::string path = spec;
        unsigned long long every = 100, most = 1000;
        if (const size_t comma = path.find(','); comma != std::string::npos) {
            // (<max> 0 would never close the file: every n-th run recorded until the disk is full.)
            if (std::sscanf(path.c_str() + comma + 1, "%llu,%llu", &every, &most) < 1 || every == 0 || most == 0)
                qilin::rt::fatal("TOKYOBUS_VU_RECORD=<file>,<every>,<max>: \"%s\"", spec);
            path.resize(comma);
        }
        record_ = std::fopen(path.c_str(), "wb");
        if (!record_) qilin::rt::fatal("TOKYOBUS_VU_RECORD: can't write %s", path.c_str());
        record_every_ = every, record_max_ = most;
        qilin::rt::log("VU: recording every %llu-th VU1 run (at most %llu) to %s", every, most, path.c_str());
    }
}

namespace {

// A Vu's registers as recorded (TOKYOBUS_VU_RECORD).
struct VuRegs {
    qilin::rt::ee::Vf vf[32];
    uint16_t vi[16];
    qilin::rt::ee::Vf acc;
    uint32_t q, p, i, r, status, mac, clip, tpc, top, itop;
    uint64_t cycles;
};

VuRegs regs_of(const Vu& v) {
    VuRegs g{};
    std::memcpy(g.vf, v.vf, sizeof g.vf);
    std::memcpy(g.vi, v.vi, sizeof g.vi);
    g.acc = v.acc;
    g.q = v.q, g.p = v.p, g.i = v.i, g.r = v.r, g.status = v.status, g.mac = v.mac, g.clip = v.clip, g.tpc = v.tpc;
    g.top = v.top, g.itop = v.itop, g.cycles = v.cycles;
    return g;
}

void set_regs(Vu& v, const VuRegs& g) {
    std::memcpy(v.vf, g.vf, sizeof g.vf);
    std::memcpy(v.vi, g.vi, sizeof g.vi);
    v.acc = g.acc;
    v.q = g.q, v.p = g.p, v.i = g.i, v.r = g.r, v.status = g.status, v.mac = g.mac, v.clip = g.clip, v.tpc = g.tpc;
    v.top = g.top, v.itop = g.itop, v.cycles = g.cycles;
}

uint64_t fnv(const uint8_t* p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t k = 0; k < n; ++k) h = (h ^ p[k]) * 0x100000001b3ull;
    return h;
}

constexpr uint32_t kRecordMagic = 0x52555651;  // "QVUR"

}  // namespace

// One record: unit, pc, program hash, the registers, data and micro memory before; the registers and data memory
// after; the kicks.
void VuUnits::record(unsigned unit, uint32_t pc, const ProgramEntry& p) {
    Vu& v = vu_[unit];
    const VuRegs before = regs_of(v);
    std::vector<uint8_t> mem(data_[unit]);
    kicks_.clear();
    kicks_on_ = true;
    p.fn(v, pc);
    kicks_on_ = false;
    const VuRegs after = regs_of(v);
    const uint32_t head[2] = {kRecordMagic, unit}, kicks = static_cast<uint32_t>(kicks_.size());
    std::fwrite(head, sizeof head, 1, record_);
    std::fwrite(&pc, 4, 1, record_);
    std::fwrite(&p.hash, 8, 1, record_);
    std::fwrite(&before, sizeof before, 1, record_);
    std::fwrite(mem.data(), 1, mem.size(), record_);
    std::fwrite(code_[unit].data(), 4, code_[unit].size(), record_);
    std::fwrite(&after, sizeof after, 1, record_);
    std::fwrite(data_[unit].data(), 1, data_[unit].size(), record_);
    std::fwrite(&kicks, 4, 1, record_);
    for (const Kick& k : kicks_) std::fwrite(&k.qword, 4, 1, record_), std::fwrite(&k.hash, 8, 1, record_);
    // A failed write (a full disk) ends the recording with a message rather than leaving a file that only replay finds
    // cut short.
    if (std::ferror(record_)) {
        std::fclose(record_);
        record_ = nullptr;
        qilin::rt::log("VU: recording stopped after %llu runs: the file can't be written (is the disk full?)",
                       static_cast<unsigned long long>(recorded_));
        return;
    }
    if (++recorded_ == record_max_) {
        const bool closed = std::fclose(record_) == 0;
        record_ = nullptr;
        if (closed) qilin::rt::log("VU: recorded %llu runs", static_cast<unsigned long long>(recorded_));
        else qilin::rt::log("VU: the recording of %llu runs couldn't be finished (is the disk full?)", static_cast<unsigned long long>(recorded_));
    }
}

int VuUnits::replay(const char* path) {
    std::FILE* f = std::fopen(path, "rb");
    if (!f) return -1;
    replaying_ = true;
    int bad = 0;
    uint64_t runs = 0, kicks = 0;
    std::vector<uint8_t> want_mem;
    for (;;) {
        uint32_t head[2] = {}, pc = 0;
        uint64_t hash = 0;
        if (std::fread(head, sizeof head, 1, f) != 1) break;
        VuRegs before, after, got;
        const unsigned unit = head[1] & 1;
        want_mem.resize(data_[unit].size());
        bool ok = head[0] == kRecordMagic && std::fread(&pc, 4, 1, f) == 1 && std::fread(&hash, 8, 1, f) == 1 &&
                  std::fread(&before, sizeof before, 1, f) == 1 &&
                  std::fread(data_[unit].data(), 1, data_[unit].size(), f) == data_[unit].size() &&
                  std::fread(code_[unit].data(), 4, code_[unit].size(), f) == code_[unit].size() &&
                  std::fread(&after, sizeof after, 1, f) == 1 &&
                  std::fread(want_mem.data(), 1, want_mem.size(), f) == want_mem.size();
        uint32_t n = 0;
        ok = ok && std::fread(&n, 4, 1, f) == 1;
        // The kicks read one by one: a damaged count (up to 4 Gi) ends at the file's end, not in a huge allocation.
        std::vector<Kick> want;
        for (uint32_t k = 0; ok && k < n; ++k) {
            Kick kick{};
            ok = std::fread(&kick.qword, 4, 1, f) == 1 && std::fread(&kick.hash, 8, 1, f) == 1;
            if (ok) want.push_back(kick);
        }
        if (!ok) {
            qilin::rt::log("VU replay: %s is cut short or not a recording (after %llu runs)", path, static_cast<unsigned long long>(runs));
            ++bad;
            break;
        }
        const ProgramEntry* p = nullptr;
        for (const ProgramEntry& e : programs_)
            if (e.fn && e.hash == hash && e.unit == unit) p = &e;
        if (!p) {
            qilin::rt::log("VU replay: run %llu: no translation %016llx", static_cast<unsigned long long>(runs), static_cast<unsigned long long>(hash));
            ++bad;
            continue;
        }
        Vu& v = vu_[unit];
        set_regs(v, before);
        ++generation_[unit];
        kicks_.clear();
        kicks_on_ = true;
        p->fn(v, pc);
        kicks_on_ = false;
        got = regs_of(v);
        ++runs;
        kicks += n;
        const char* what = nullptr;
        if (std::memcmp(&got, &after, sizeof got) != 0) what = "registers";
        else if (data_[unit] != want_mem) what = "data memory";
        else if (kicks_.size() != want.size()) what = "the number of XGKICKs";
        else
            for (size_t k = 0; k < want.size(); ++k)
                if (kicks_[k].qword != want[k].qword || kicks_[k].hash != want[k].hash) what = "an XGKICK's packet";
        if (what && ++bad <= 20)
            qilin::rt::log("VU replay: run %llu (program %016llx at 0x%04x): %s differ", static_cast<unsigned long long>(runs),
                           static_cast<unsigned long long>(hash), pc, what);
    }
    std::fclose(f);
    qilin::rt::log("VU replay: %llu runs, %llu XGKICKs, %d mismatch(es)", static_cast<unsigned long long>(runs),
                   static_cast<unsigned long long>(kicks), bad);
    return bad;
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
    // An MPG past the end of micro memory wraps to its start (vif.cpp writes it so): the instructions marked wrap too.
    const uint32_t n = code_bytes(unit) / 8;
    const uint32_t first = address / 8, count = std::min((address % 8 + bytes + 7) / 8, n);
    for (uint32_t k = 0; k < count; ++k) written_[unit][(first + k) % n] = 1;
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
    if (record_ && unit == 1 && runs_[unit] % record_every_ == 0) return record(unit, pc, *p);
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

// The quadwords of the GIF packet at `start` in VU1 data memory (`n` quadwords, an address past the end wrapping to
// 0 as the hardware's does): every tag up to the one with EOP, with its data. 0 when no tag in the memory's length
// has EOP (or the packet would be longer than the memory).
size_t VuUnits::packet_qwords(const qilin::rt::ee::U128* mem, size_t n, size_t start) {
    size_t len = 0;
    while (len < n) {
        const uint64_t lo = mem[(start + len) % n].d[0];
        const uint64_t nloop = lo & 0x7fff, flg = (lo >> 58) & 3, nreg = (lo >> 60) ? (lo >> 60) : 16;
        len += 1 + static_cast<size_t>(flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop);
        if ((lo >> 15) & 1) return len <= n ? len : 0;
    }
    return 0;
}

void VuUnits::xgkick(Vu& v, uint32_t qword) {
    auto* self = static_cast<VuUnits*>(v.user);
    if (v.unit != 1) qilin::rt::fatal("XGKICK on VU0");
    if (self->kicks_on_) {
        self->kicks_.push_back({qword, fnv(v.mem + size_t(qword) * 16, size_t(v.mem_qwords - qword) * 16)});
        if (self->replaying_) return;
    }
    if (!self->gif) qilin::rt::fatal("VU1 XGKICK at 0x%03x: no GIF path (the machine sets VuUnits::gif)", qword);
    const auto* q = reinterpret_cast<const qilin::rt::ee::U128*>(v.mem);
    // The packet alone (the GS thread copies what it is given: the whole rest of the memory, up to 16 KiB a kick,
    // was copied before), and one that runs past the memory's end goes on from its start, as on the console (it was
    // cut at the end, the rest of the packet lost and the GIF left in the middle of it).
    const size_t len = packet_qwords(q, v.mem_qwords, qword);
    if (len == 0) return self->gif(std::span(q + qword, v.mem_qwords - qword));  // no end: as far as the memory goes
    if (qword + len <= v.mem_qwords) return self->gif(std::span(q + qword, len));
    self->wrapped_.assign(q + qword, q + v.mem_qwords);
    self->wrapped_.insert(self->wrapped_.end(), q, q + (qword + len - v.mem_qwords));
    self->gif(self->wrapped_);
}

}  // namespace tokyobus
