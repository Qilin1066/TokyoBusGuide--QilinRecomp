// The EE's boot ELF (32-bit little-endian MIPS): headers, program headers, sections, .reginfo (the gp value) and the
// loaded memory image. Also reads IRX files' ELF structure (irx.cpp). Throws std::runtime_error on anything malformed.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace qilin::ps2 {

inline constexpr uint16_t kEtExec = 2, kEtIrx = 0xff80;
inline constexpr uint32_t kPtLoad = 1, kPtMipsReginfo = 0x70000000, kPtIopMod = 0x70000080;
inline constexpr uint32_t kShtNobits = 8, kShtMipsReginfo = 0x70000006, kShtIopMod = 0x70000080;
inline constexpr uint32_t kShfWrite = 1, kShfAlloc = 2, kShfExec = 4;

struct Segment {
    uint32_t type, offset, vaddr, paddr, file_size, memory_size, flags, align;
};

struct Section {
    std::string name;
    uint32_t type, flags, address, offset, size, link, info, align, entry_size;
};

struct RegInfo {
    uint32_t gpr_mask = 0;
    uint32_t cpr_mask[4] = {};
    uint32_t gp = 0;
};

struct Elf {
    uint16_t type = 0;
    uint32_t flags = 0;  // e_flags
    uint32_t entry = 0;
    std::vector<Segment> segments;
    std::vector<Section> sections;
    std::optional<RegInfo> reginfo;  // from the .reginfo section, else the PT_MIPS_REGINFO segment

    const Section* section(std::string_view name) const;
    const Section* section_of_type(uint32_t type) const;
};

// `expected_type`: kEtExec for the EE program, kEtIrx for an IOP module.
Elf parse_elf(std::span<const uint8_t> bytes, uint16_t expected_type);

// What the program looks like in EE memory once loaded: every PT_LOAD placed, the rest (bss, gaps) zero.
struct LoadedImage {
    uint32_t base = 0;            // lowest loaded address
    std::vector<uint8_t> memory;  // base .. highest vaddr + memory_size
    uint32_t entry = 0;
    uint32_t gp = 0;              // from .reginfo; 0 if the ELF has none
    struct Range {
        uint32_t begin, end;  // [begin, end)
        std::string name;
    };
    std::vector<Range> code;  // executable sections (or executable PT_LOADs if there are no sections)

    uint32_t end() const { return base + static_cast<uint32_t>(memory.size()); }
    bool contains(uint32_t address, uint32_t size = 1) const {
        return address >= base && uint64_t(address) + size <= uint64_t(base) + memory.size();
    }
    bool is_code(uint32_t address) const;
    uint32_t read32(uint32_t address) const;  // throws outside the image
    uint8_t read8(uint32_t address) const;
};

LoadedImage load_image(const Elf& elf, std::span<const uint8_t> bytes);

}  // namespace qilin::ps2
