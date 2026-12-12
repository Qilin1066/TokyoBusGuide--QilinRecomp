// The machine's memory, lifted-function table, ELF loading and disc reading (machine.hpp).
#include "machine.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "qilin/rt/report.hpp"

namespace tokyobus {

void install_bus(qilin::rt::ee::Bus& bus);  // bus.cpp

namespace {

uint32_t le32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
uint16_t le16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}

}  // namespace

Machine::Machine() {
    // Aligned so that the guest's 16-byte accesses are aligned on the host too.
    ram_ = static_cast<uint8_t*>(::operator new(qilin::rt::ee::kRamSize + kRamGuard, std::align_val_t{64}));
    scratch_ = static_cast<uint8_t*>(::operator new(qilin::rt::ee::kScratchSize + 64, std::align_val_t{64}));
    std::memset(ram_, 0, qilin::rt::ee::kRamSize + kRamGuard);
    std::memset(scratch_, 0, qilin::rt::ee::kScratchSize + 64);
    install_bus(bus_);
}

Machine::~Machine() {
    ::operator delete(ram_, std::align_val_t{64});
    ::operator delete(scratch_, std::align_val_t{64});
}

Machine& machine() {
    static Machine m;
    return m;
}

void Machine::set_functions(const qilin::rt::ee::FunctionEntry* table, size_t count) {
    fns_ = table;
    fn_count_ = count;
    fn_dense_.clear();
    if (!count) return;
    for (size_t i = 1; i < count; ++i)
        if (table[i].address <= table[i - 1].address) qilin::rt::fatal("the lifted functions' table is not in address order at %08x", table[i].address);
    fn_base_ = table[0].address;
    const uint32_t span = table[count - 1].address - fn_base_;
    if (span / 4u > (64u << 20) / 8u) return;  // (absurdly wide: binary search only)
    fn_dense_.assign(span / 4u + 1u, nullptr);
    for (size_t i = 0; i < count; ++i)
        if ((table[i].address & 3u) == 0) fn_dense_[(table[i].address - fn_base_) / 4u] = table[i].fn;
}

GuestFn Machine::find_slow(uint32_t address) const {
    // Kernel-segment and uncached addresses of the same code (0x80100000, 0x20100000): the lifter's are kuseg.
    const uint32_t seg = address >> 28;
    if (seg == 0x8 || seg == 0xA || seg == 0x2 || seg == 0x3) {
        const uint32_t a = address & 0x0FFFFFFFu & 0x01FFFFFFu;
        if (a != address) return find(a);
    }
    for (const auto& e : aliases_)
        if (e.address == address) return e.fn;
    if (fn_dense_.empty() && fns_) {
        const auto* end = fns_ + fn_count_;
        const auto* it = std::lower_bound(fns_, end, address, [](const qilin::rt::ee::FunctionEntry& e, uint32_t a) { return e.address < a; });
        if (it != end && it->address == address) return it->fn;
    }
    return nullptr;
}

uint32_t Machine::function_containing(uint32_t address) const {
    if (!fns_ || !fn_count_) return 0;
    const auto* end = fns_ + fn_count_;
    const auto* it = std::upper_bound(fns_, end, address, [](uint32_t a, const qilin::rt::ee::FunctionEntry& e) { return a < e.address; });
    if (it == fns_) return 0;
    return (it - 1)->address;
}

void Machine::set_code_map(std::span<const uint32_t[2]> areas, std::span<const uint32_t[2]> patched) {
    code_areas_.clear();
    code_original_.clear();
    for (const auto& a : areas) {
        const uint8_t* p = host(a[0], a[1] - a[0]);
        if (!p) qilin::rt::fatal("the lifted code's area %08x-%08x is not in RDRAM", a[0], a[1]);
        code_areas_.emplace_back(a[0], a[1]);
        code_original_.insert(code_original_.end(), p, p + (a[1] - a[0]));
    }
    if (patched.size() > patch_storage_.size()) qilin::rt::fatal("%zu patched entries: more than the machine keeps", patched.size());
    size_t n = 0;
    for (const auto& e : patched) {
        if (!e[0]) continue;
        if (!find(e[1])) qilin::rt::fatal("the patched entry %08x jumps to %08x, where nothing is lifted", e[0], e[1]);
        patch_storage_[n].site = e[0];
        patch_storage_[n].target = e[1];
        patch_storage_[n].active.store(nullptr);
        ++n;
    }
    patches_ = std::span<Patch>(patch_storage_.data(), n);
}

void Machine::set_port_entries(std::span<const uint32_t> entries) {
    replacements_.clear();
    for (const uint32_t a : entries) {
        if (!a) continue;  // (the lifter's table for a game without any: one zero)
        if (!find(a)) qilin::rt::fatal("the port entry %08x has no lifted function", a);
        replacements_.push_back({a, nullptr});
    }
}

void Machine::replace(uint32_t address, GuestFn native) {
    for (Replacement& r : replacements_)
        if (r.site == address) {
            r.native = native;
            return;
        }
    qilin::rt::fatal("the function at %08x isn't one of the lifter's port entries (qilin lift's GameInfo::port_entries): "
                     "lift the game again with this version's qilin",
                     address);
}

void Machine::call_game(uint32_t address, Cpu& c) {
    const GuestFn f = find(address);
    if (!f) qilin::rt::fatal("no lifted function at %08x", address);
    t_game_own_ = address;
    f(c);
    t_game_own_ = 0;
}

void Machine::check_code() {
    size_t base = 0;
    for (const auto& [lo, hi] : code_areas_) {
        const uint8_t* now = ram_ + (lo & 0x01FFFFFFu);
        const uint8_t* was = code_original_.data() + base;
        const uint32_t size = hi - lo;
        base += size;
        if (std::memcmp(now, was, size) == 0) [[likely]] continue;
        for (uint32_t off = 0; off < size; off += 4) {
            uint32_t w, o;
            std::memcpy(&w, now + off, 4);
            std::memcpy(&o, was + off, 4);
            if (w == o) continue;
            const uint32_t a = lo + off;
            Patch* p = nullptr;
            for (Patch& q : patches_)
                if (a == q.site || a == q.site + 4) p = &q;
            if (!p)
                qilin::rt::fatal("the game changed its code at %08x (%08x, was %08x; in the function at %08x): code that "
                                 "changes itself is only known at the lifter's patched entries",
                                 a, w, o, function_containing(a));
        }
    }
    for (Patch& p : patches_) {
        uint32_t w0, w1, o0, o1;
        const uint8_t* now = ram_ + (p.site & 0x01FFFFFFu);
        std::memcpy(&w0, now, 4);
        std::memcpy(&w1, now + 4, 4);
        size_t at = 0;
        for (const auto& [lo, hi] : code_areas_) {
            if (p.site >= lo && p.site + 8 <= hi) {
                at += p.site - lo;
                break;
            }
            at += hi - lo;
        }
        std::memcpy(&o0, code_original_.data() + at, 4);
        std::memcpy(&o1, code_original_.data() + at + 4, 4);
        GuestFn want = nullptr;
        if (w0 == o0 && w1 == o1) {
            want = nullptr;
        } else if (w0 == (0x08000000u | ((p.target >> 2) & 0x03FFFFFFu)) && w1 == 0) {
            want = find(p.target);
        } else {
            qilin::rt::fatal("the game's patched entry %08x holds %08x %08x: neither its code nor `j %08x; nop`", p.site, w0,
                             w1, p.target);
        }
        if (p.active.exchange(want, std::memory_order_acq_rel) != want)
            qilin::rt::log("machine: the entry %08x now %s", p.site, want ? "jumps to its patch" : "runs its own code");
    }
}

void Machine::alias_function(uint32_t to, uint32_t from) {
    const GuestFn f = find(from);
    if (!f) qilin::rt::fatal("code copied to %08x from %08x: nothing is lifted at %08x", to, from, from);
    aliases_.push_back({to, f});
}

void Machine::init_cpu(Cpu& cpu, void* thread) const {
    cpu = Cpu{};
    cpu.ram = ram_;
    cpu.scratch = scratch_;
    cpu.bus = &bus_;
    cpu.thread = thread;
    cpu.vf[0].f[3] = 1.0f;
    cpu.cop0[12] = 0x70030C13u;  // Status as a user thread sees it: COP0-2 usable, EIE, IE, user mode
    cpu.cop0[15] = 0x00002E20u;  // PRId: the R5900
}

uint8_t* Machine::host(uint32_t address, uint32_t size) {
    const uint32_t o = qilin::rt::ee::ram_offset(address);
    if (o != ~0u) return o + size <= qilin::rt::ee::kRamSize + kRamGuard ? ram_ + o : nullptr;
    if (address - qilin::rt::ee::kScratchBase < qilin::rt::ee::kScratchSize &&
        address - qilin::rt::ee::kScratchBase + size <= qilin::rt::ee::kScratchSize)
        return scratch_ + (address - qilin::rt::ee::kScratchBase);
    return nullptr;
}

const char* Machine::guest_string(uint32_t address) {
    const uint32_t o = qilin::rt::ee::ram_offset(address);
    if (o == ~0u) qilin::rt::fatal("a string at %08x is not in RDRAM", address);
    if (!std::memchr(ram_ + o, 0, qilin::rt::ee::kRamSize - o)) qilin::rt::fatal("a string at %08x has no end", address);
    return reinterpret_cast<const char*>(ram_ + o);
}

BootImage Machine::load_elf(std::span<const uint8_t> elf) {
    if (elf.size() < 0x34 || std::memcmp(elf.data(), "\x7F" "ELF", 4) != 0 || elf[4] != 1 || elf[5] != 1)
        qilin::rt::fatal("the boot file is not a 32-bit little-endian ELF");
    if (le16(&elf[18]) != 8) qilin::rt::fatal("the boot ELF is not for MIPS (machine %u)", le16(&elf[18]));
    BootImage b;
    b.entry = le32(&elf[24]);
    const uint32_t phoff = le32(&elf[28]), shoff = le32(&elf[32]);
    const uint16_t phentsize = le16(&elf[42]), phnum = le16(&elf[44]), shentsize = le16(&elf[46]), shnum = le16(&elf[48]);
    b.low = ~0u;
    for (uint16_t i = 0; i < phnum; ++i) {
        const size_t at = phoff + size_t{i} * phentsize;
        if (at + 32 > elf.size()) qilin::rt::fatal("the boot ELF's program header %u is past its end", i);
        const uint8_t* ph = &elf[at];
        if (le32(ph) != 1) continue;  // PT_LOAD
        const uint32_t off = le32(ph + 4), va = le32(ph + 8), filesz = le32(ph + 16), memsz = le32(ph + 20);
        if (size_t{off} + filesz > elf.size()) qilin::rt::fatal("the boot ELF's segment at %08x is past the file's end", va);
        uint8_t* dst = host(va, memsz);
        if (!dst) qilin::rt::fatal("the boot ELF's segment %08x+%x is not in RDRAM", va, memsz);
        std::memcpy(dst, &elf[off], filesz);
        std::memset(dst + filesz, 0, memsz - filesz);
        b.low = std::min(b.low, va);
        b.high = std::max(b.high, va + memsz);
    }
    if (b.low == ~0u) qilin::rt::fatal("the boot ELF has nothing to load");
    // .reginfo (SHT_MIPS_REGINFO, 0x70000006): ri_gp_value at +20.
    for (uint16_t i = 0; i < shnum && shoff; ++i) {
        const size_t at = shoff + size_t{i} * shentsize;
        if (at + 40 > elf.size()) break;
        const uint8_t* sh = &elf[at];
        if (le32(sh + 4) == 0x70000006u) {
            const uint32_t off = le32(sh + 16);
            if (off + 24 <= elf.size()) b.gp = le32(&elf[off + 20]);
        }
    }
    if (!b.gp) qilin::rt::fatal("the boot ELF has no .reginfo with the gp value");
    return b;
}

// --- ISO 9660 --------------------------------------------------------------------------------------------------

std::vector<uint8_t> read_disc_file(const std::string& image, const std::string& path, bool& found) {
    found = false;
    std::FILE* f = std::fopen(image.c_str(), "rb");
    if (!f) qilin::rt::fatal("can't open the disc image %s", image.c_str());
    auto sector = [&](uint32_t lba, uint32_t count) {
        std::vector<uint8_t> buf(size_t{count} * 2048);
#if defined(_WIN32)
        const bool ok = _fseeki64(f, static_cast<long long>(lba) * 2048, SEEK_SET) == 0;
#else
        const bool ok = fseeko(f, static_cast<off_t>(lba) * 2048, SEEK_SET) == 0;
#endif
        if (!ok || std::fread(buf.data(), 1, buf.size(), f) != buf.size()) {
            std::fclose(f);
            qilin::rt::fatal("the disc image %s can't be read at sector %u", image.c_str(), lba);
        }
        return buf;
    };
    const std::vector<uint8_t> pvd = sector(16, 1);
    if (pvd[0] != 1 || std::memcmp(&pvd[1], "CD001", 5) != 0) {
        std::fclose(f);
        qilin::rt::fatal("%s is not an ISO 9660 image with 2048-byte sectors", image.c_str());
    }
    uint32_t dir_lba = le32(&pvd[156 + 2]), dir_size = le32(&pvd[156 + 10]);
    std::string rest = path;
    std::vector<uint8_t> out;
    while (!rest.empty()) {
        const size_t slash = rest.find_first_of("/\\");
        std::string part = rest.substr(0, slash);
        rest = slash == std::string::npos ? std::string() : rest.substr(slash + 1);
        if (const size_t semi = part.find(';'); semi != std::string::npos) part.resize(semi);
        for (char& ch : part) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        const std::vector<uint8_t> dir = sector(dir_lba, (dir_size + 2047) / 2048);
        bool hit = false;
        for (size_t at = 0; at < dir.size();) {
            const uint8_t len = dir[at];
            if (len == 0) {
                at = (at / 2048 + 1) * 2048;
                continue;
            }
            const uint8_t nlen = dir[at + 32];
            std::string name(reinterpret_cast<const char*>(&dir[at + 33]), nlen);
            if (const size_t semi = name.find(';'); semi != std::string::npos) name.resize(semi);
            for (char& ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            if (name == part) {
                dir_lba = le32(&dir[at + 2]);
                dir_size = le32(&dir[at + 10]);
                hit = true;
                break;
            }
            at += len;
        }
        if (!hit) {
            std::fclose(f);
            return {};
        }
    }
    out = sector(dir_lba, (dir_size + 2047) / 2048);
    out.resize(dir_size);
    std::fclose(f);
    found = true;
    return out;
}

}  // namespace tokyobus
