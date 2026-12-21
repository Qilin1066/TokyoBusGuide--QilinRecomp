#include "ps2elf.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <stdexcept>

#include "bytes.hpp"

namespace qilin::ps2 {

namespace {

[[noreturn]] void fail(const std::string& what) { throw std::runtime_error("ELF: " + what); }

void need(std::span<const uint8_t> bytes, uint64_t offset, uint64_t size, std::string_view what) {
    if (offset > bytes.size() || size > bytes.size() - offset)
        fail(std::format("{} (0x{:x} bytes at 0x{:x}) lies outside the file (0x{:x} bytes)", what, size, offset, bytes.size()));
}

}  // namespace

const Section* Elf::section(std::string_view name) const {
    for (const Section& s : sections)
        if (s.name == name) return &s;
    return nullptr;
}

const Section* Elf::section_of_type(uint32_t t) const {
    for (const Section& s : sections)
        if (s.type == t) return &s;
    return nullptr;
}

Elf parse_elf(std::span<const uint8_t> b, uint16_t expected_type) {
    need(b, 0, 52, "the ELF header");
    if (std::memcmp(b.data(), "\x7f" "ELF", 4) != 0) fail("no ELF signature");
    if (b[4] != 1) fail("not a 32-bit ELF");
    if (b[5] != 1) fail("not little-endian");
    Elf e;
    e.type = read_le16(&b[16]);
    if (e.type != expected_type) fail(std::format("type 0x{:04x}, expected 0x{:04x}", e.type, expected_type));
    if (read_le16(&b[18]) != 8) fail(std::format("machine {}, not MIPS (8)", read_le16(&b[18])));
    e.entry = read_le32(&b[24]);
    const uint32_t phoff = read_le32(&b[28]), shoff = read_le32(&b[32]);
    e.flags = read_le32(&b[36]);
    const uint16_t phentsize = read_le16(&b[42]), phnum = read_le16(&b[44]);
    const uint16_t shentsize = read_le16(&b[46]), shnum = read_le16(&b[48]), shstrndx = read_le16(&b[50]);

    if (phnum) {
        if (phentsize != 32) fail(std::format("program header size {}", phentsize));
        need(b, phoff, uint64_t(phnum) * 32, "the program headers");
        for (uint16_t i = 0; i < phnum; ++i) {
            const uint8_t* p = &b[phoff + i * 32u];
            Segment s{read_le32(p), read_le32(p + 4), read_le32(p + 8), read_le32(p + 12),
                      read_le32(p + 16), read_le32(p + 20), read_le32(p + 24), read_le32(p + 28)};
            if (s.type == kPtLoad || s.type == kPtMipsReginfo || s.type == kPtIopMod)
                need(b, s.offset, s.file_size, std::format("segment {}", i));
            if (s.type == kPtLoad && s.file_size > s.memory_size) fail(std::format("segment {} has more file bytes than memory", i));
            // (Ending at 4 GiB exactly wraps too: LoadedImage::end() would be 0.)
            if (s.type == kPtLoad && uint64_t(s.vaddr) + s.memory_size >= 0x100000000ull) fail(std::format("segment {} wraps the address space", i));
            e.segments.push_back(s);
        }
    }
    if (shnum) {
        if (shentsize != 40) fail(std::format("section header size {}", shentsize));
        need(b, shoff, uint64_t(shnum) * 40, "the section headers");
        if (shstrndx >= shnum) fail("the section name table index is out of range");
        std::vector<uint32_t> name_at;
        for (uint16_t i = 0; i < shnum; ++i) {
            const uint8_t* p = &b[shoff + i * 40u];
            Section s{{}, read_le32(p + 4), read_le32(p + 8), read_le32(p + 12), read_le32(p + 16), read_le32(p + 20),
                      read_le32(p + 24), read_le32(p + 28), read_le32(p + 32), read_le32(p + 36)};
            name_at.push_back(read_le32(p));
            if (s.type != kShtNobits && s.type != 0) need(b, s.offset, s.size, std::format("section {}", i));
            e.sections.push_back(std::move(s));
        }
        const Section& names = e.sections[shstrndx];
        if (names.type == kShtNobits) fail("the section name table has no bytes");
        // (Only sections with bytes were checked above: a name table of type 0 is read too.)
        need(b, names.offset, names.size, "the section name table");
        for (size_t i = 0; i < e.sections.size(); ++i) {
            Section& s = e.sections[i];
            const uint32_t at = name_at[i];
            if (at >= names.size) fail("a section name lies outside the name table");
            const char* begin = reinterpret_cast<const char*>(&b[names.offset + at]);
            const size_t max = names.size - at;
            const void* nul = std::memchr(begin, 0, max);
            if (!nul) fail("a section name is not terminated");
            s.name.assign(begin, static_cast<const char*>(nul));
        }
    }
    const auto reginfo_at = [&](uint32_t offset, uint32_t size) {
        if (size < 24) fail(".reginfo is shorter than 24 bytes");
        RegInfo r;
        r.gpr_mask = read_le32(&b[offset]);
        for (int i = 0; i < 4; ++i) r.cpr_mask[i] = read_le32(&b[offset + 4 + 4u * static_cast<uint32_t>(i)]);
        r.gp = read_le32(&b[offset + 20]);
        e.reginfo = r;
    };
    if (const Section* s = e.section_of_type(kShtMipsReginfo)) reginfo_at(s->offset, s->size);
    else
        for (const Segment& seg : e.segments)
            if (seg.type == kPtMipsReginfo) reginfo_at(seg.offset, seg.file_size);
    return e;
}

LoadedImage load_image(const Elf& elf, std::span<const uint8_t> bytes) {
    LoadedImage img;
    uint64_t lo = UINT64_MAX, hi = 0;
    for (const Segment& s : elf.segments)
        if (s.type == kPtLoad && s.memory_size) {
            lo = std::min<uint64_t>(lo, s.vaddr);
            hi = std::max<uint64_t>(hi, uint64_t(s.vaddr) + s.memory_size);
        }
    if (hi == 0) fail("no loadable segment");
    if (hi - lo > (64u << 20)) fail(std::format("the loaded image spans 0x{:x} bytes (more than 64 MiB)", hi - lo));
    img.base = static_cast<uint32_t>(lo);
    img.memory.assign(static_cast<size_t>(hi - lo), 0);
    for (const Segment& s : elf.segments)
        if (s.type == kPtLoad && s.file_size) std::memcpy(img.memory.data() + (s.vaddr - lo), bytes.data() + s.offset, s.file_size);
    img.entry = elf.entry;
    if (!img.contains(img.entry, 4)) fail(std::format("the entry point 0x{:08x} is outside the loaded image", img.entry));
    img.gp = elf.reginfo ? elf.reginfo->gp : 0;
    for (const Section& s : elf.sections)
        if ((s.flags & kShfExec) && (s.flags & kShfAlloc) && s.size) {
            if (!img.contains(s.address, s.size)) fail(std::format("code section {} lies outside the loaded image", s.name));
            img.code.push_back({s.address, s.address + s.size, s.name});
        }
    if (img.code.empty())
        for (const Segment& s : elf.segments)
            if (s.type == kPtLoad && (s.flags & 1)) img.code.push_back({s.vaddr, s.vaddr + s.file_size, "PT_LOAD"});
    std::sort(img.code.begin(), img.code.end(), [](const auto& a, const auto& b) { return a.begin < b.begin; });
    return img;
}

bool LoadedImage::is_code(uint32_t address) const {
    for (const Range& r : code)
        if (address >= r.begin && address < r.end) return true;
    return false;
}

uint8_t LoadedImage::read8(uint32_t address) const {
    if (!contains(address)) throw std::runtime_error(std::format("read of 0x{:08x}, outside the loaded image", address));
    return memory[address - base];
}

uint32_t LoadedImage::read32(uint32_t address) const {
    if (!contains(address, 4)) throw std::runtime_error(std::format("read of 0x{:08x}, outside the loaded image", address));
    return read_le32(&memory[address - base]);
}

}  // namespace qilin::ps2
