// The machine's memory, lifted-function table, ELF loading and disc reading (machine.hpp).
#include "machine.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <utility>

#include "iso9660.hpp"
#include "qilin/host/disc_help.hpp"
#include "qilin/disc_image_path.hpp"
#include "qilin/path.hpp"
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
    aliases_.clear();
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
    for (const auto& e : aliases_)
        if (e.address == address) return e.fn;
    // Apply the same RDRAM mirror rules to code as to loads and stores, but for 0x3: the uncached accelerated mirror
    // is for data (the EE fetches no instructions through it), so a jump there finds nothing.
    const uint32_t offset = qilin::rt::ee::ram_offset(address);
    if (offset != ~0u && offset != address && (address >> 28) != 0x3u) return find(offset);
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
    const uint32_t offset = qilin::rt::ee::ram_offset(to);
    if (offset != ~0u) to = offset;
    const uint32_t index = (to - fn_base_) >> 2;
    if ((to & 3u) == 0 && index < fn_dense_.size()) {
        fn_dense_[index] = f;
        return;
    }
    for (auto& e : aliases_) {
        if (e.address == to) {
            e.fn = f;
            return;
        }
    }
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
    if (o != ~0u) return size <= qilin::rt::ee::kRamSize + kRamGuard - o ? ram_ + o : nullptr;
    const uint32_t scratch_offset = address - qilin::rt::ee::kScratchBase;
    if (scratch_offset < qilin::rt::ee::kScratchSize && size <= qilin::rt::ee::kScratchSize - scratch_offset)
        return scratch_ + scratch_offset;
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
    const auto in_file = [size = elf.size()](size_t offset, size_t bytes) {
        return offset <= size && bytes <= size - offset;
    };
    if (phentsize < 32 || !in_file(phoff, size_t{phnum} * phentsize))
        qilin::rt::fatal("the boot ELF has an invalid program header table");
    if (shnum && (shentsize < 40 || !shoff || !in_file(shoff, size_t{shnum} * shentsize)))
        qilin::rt::fatal("the boot ELF has an invalid section header table");
    bool has_gp = false;
    const auto read_reginfo = [&](uint32_t offset, uint32_t size) {
        if (size < 24 || !in_file(offset, size))
            qilin::rt::fatal("the boot ELF has invalid MIPS register information");
        b.gp = le32(elf.data() + offset + 20);
        has_gp = true;
    };
    b.low = ~0u;
    for (uint16_t i = 0; i < phnum; ++i) {
        const uint8_t* ph = elf.data() + phoff + size_t{i} * phentsize;
        const uint32_t type = le32(ph), off = le32(ph + 4), va = le32(ph + 8),
                       filesz = le32(ph + 16), memsz = le32(ph + 20);
        if (type == 0x70000000u) {  // PT_MIPS_REGINFO works with no section table.
            read_reginfo(off, filesz);
            continue;
        }
        if (type != 1) continue;  // PT_LOAD
        if (filesz > memsz || (filesz && !in_file(off, filesz)))
            qilin::rt::fatal("the boot ELF's segment at %08x has invalid file and memory sizes", va);
        if (!memsz) continue;
        const uint32_t offset = qilin::rt::ee::ram_offset(va);
        if (offset == ~0u || memsz > qilin::rt::ee::kRamSize - offset)
            qilin::rt::fatal("the boot ELF's segment %08x+%x is not in RDRAM", va, memsz);
        uint8_t* dst = ram_ + offset;
        if (filesz) std::memcpy(dst, elf.data() + off, filesz);
        std::memset(dst + filesz, 0, memsz - filesz);
        b.low = std::min(b.low, va);
        b.high = std::max(b.high, va + memsz);
    }
    if (b.low == ~0u) qilin::rt::fatal("the boot ELF has nothing to load");
    for (uint16_t i = 0; i < shnum && !has_gp; ++i) {
        const uint8_t* sh = elf.data() + shoff + size_t{i} * shentsize;
        if (le32(sh + 4) == 0x70000006u)  // SHT_MIPS_REGINFO
            read_reginfo(le32(sh + 16), le32(sh + 20));
    }
    if (!has_gp) qilin::rt::fatal("the boot ELF has no .reginfo with the gp value");
    return b;
}

// --- ISO 9660 --------------------------------------------------------------------------------------------------

std::vector<uint8_t> read_disc_file(const std::string& image, const std::string& path, bool& found) {
    found = false;
    const auto source = qilin::disc_sectors::image_file(qilin::native_path(image));
    if (!source) qilin::rt::fatal("%s: %s", image.c_str(), source.error().c_str());
    std::ifstream file(source->path, std::ios::binary | std::ios::ate);
    if (!file)
        qilin::rt::fatal("can't open the disc image %s. If it is on a USB, network or other outside drive, connect that and start the game again.",
                         image.c_str());
    const std::streamoff bytes = file.tellg();
    if (bytes < 0) qilin::rt::fatal("can't determine the size of the disc image %s", image.c_str());
    const auto read = [&](uint64_t offset, std::span<uint8_t> out) {
        return qilin::disc_sectors::read_stream(file, offset, out);
    };
    const auto layout = qilin::disc_sectors::detect(static_cast<uint64_t>(bytes), read, source->track_offset);
    if (!layout) qilin::rt::fatal("%s is not a supported ISO 9660 image", image.c_str());
    if (source->declared_layout && !qilin::disc_sectors::same_layout(*source->declared_layout, *layout))
        qilin::rt::fatal("%s: the image's data sectors don't match the CUE track mode", image.c_str());
    const uint64_t image_sectors = layout->logical_size(static_cast<uint64_t>(bytes)) / iso9660::sector_size;
    const auto check_extent = [&](uint32_t lba, uint32_t count) {
        if (uint64_t(lba) + count > image_sectors)
            qilin::rt::fatal("the disc image %s ends before the extent at sector %u", image.c_str(), lba);
    };
    const auto read_at = [&](uint64_t lba, std::span<uint8_t> buf) {
        // (There is no window to ask in yet: tried again for two seconds, on the image opened anew.)
        bool first = true;
        if (!qilin::host::read_patiently([&] {
                if (!std::exchange(first, false)) file.close(), file.clear(), file.open(source->path, std::ios::binary);
                return qilin::disc_sectors::read_payload(*layout, lba * iso9660::sector_size, buf, read);
            }))
            qilin::rt::fatal("the disc image %s can't be read at sector %llu. Connect its drive again and start the game again; "
                             "if the drive is connected, the image may be damaged.",
                             image.c_str(), static_cast<unsigned long long>(lba));
    };
    iso9660::Sector pvd;
    if (!iso9660::read_primary(file, *layout, image_sectors, pvd) || !(pvd[181] & 2u))
        qilin::rt::fatal("%s is not an ISO 9660 image with a valid root directory", image.c_str());
    const auto root = iso9660::record_extent(pvd, 156);
    if (!root || root->size == 0)
        qilin::rt::fatal("%s is not an ISO 9660 image with a valid root directory", image.c_str());
    std::string_view rest = path;
    const auto skip_separators = [&] {
        while (!rest.empty() && (rest.front() == '/' || rest.front() == '\\')) rest.remove_prefix(1);
    };
    skip_separators();
    if (rest.empty()) return {};
    uint32_t dir_lba = root->sector, dir_size = root->size;
    while (!rest.empty()) {
        const size_t slash = rest.find_first_of("/\\");
        std::string part(rest.substr(0, slash));
        const bool descend = slash != std::string_view::npos;
        rest.remove_prefix(descend ? slash + 1 : rest.size());
        skip_separators();
        if (descend && rest.empty()) return {};  // this API reads files, not directories
        if (const size_t semi = part.find(';'); semi != std::string::npos) part.resize(semi);
        if (!part.empty() && part.back() == '.') part.pop_back();  // ISO names without extensions may end in a dot.
        for (char& ch : part) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        const uint32_t count = iso9660::sector_count(dir_size);
        check_extent(dir_lba, count);
        bool hit = false;
        iso9660::Sector dir;
        for (uint32_t index = 0; index < count && !hit; ++index) {
            const uint64_t lba = uint64_t{dir_lba} + index;
            read_at(lba, dir);
            const auto entries = std::span(dir).first(std::min(iso9660::sector_size, dir_size - index * iso9660::sector_size));
            for (size_t at = 0; at < entries.size() && entries[at] != 0; at += entries[at]) {
                const auto extent = iso9660::record_extent(entries, at);
                if (!extent)
                    qilin::rt::fatal("%s contains an invalid ISO directory record at sector %llu", image.c_str(),
                                     static_cast<unsigned long long>(lba));
                const uint8_t nlen = entries[at + 32];
                std::string name(reinterpret_cast<const char*>(&dir[at + 33]), nlen);
                if (const size_t semi = name.find(';'); semi != std::string::npos) name.resize(semi);
                if (!name.empty() && name.back() == '.') name.pop_back();
                for (char& ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
                if (name == part) {
                    const bool directory = (entries[at + 25] & 2u) != 0;
                    if (directory != descend) return {};
                    dir_lba = extent->sector;
                    dir_size = extent->size;
                    hit = true;
                    break;
                }
            }
        }
        if (!hit) return {};
    }
    check_extent(dir_lba, iso9660::sector_count(dir_size));
    std::vector<uint8_t> out(dir_size);
    read_at(dir_lba, out);
    found = true;
    return out;
}

}  // namespace tokyobus
