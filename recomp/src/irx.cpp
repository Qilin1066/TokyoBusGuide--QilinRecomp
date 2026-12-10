#include "irx.hpp"

#include <cstring>
#include <format>
#include <stdexcept>

#include "bytes.hpp"
#include "ps2elf.hpp"

namespace qilin::irx {

namespace {
[[noreturn]] void fail(const std::string& what) { throw std::runtime_error(what); }
}  // namespace

std::string version_text(uint16_t version) { return std::format("{:x}.{:02x}", version >> 8, version & 0xff); }

Module parse_irx(std::span<const uint8_t> bytes) {
    const ps2::Elf elf = ps2::parse_elf(bytes, ps2::kEtIrx);
    uint32_t at = 0, size = 0;
    if (const ps2::Section* s = elf.section_of_type(ps2::kShtIopMod)) {
        at = s->offset;
        size = s->size;
    } else {
        for (const ps2::Segment& seg : elf.segments)
            if (seg.type == ps2::kPtIopMod) at = seg.offset, size = seg.file_size;
    }
    if (size == 0) fail("IRX: no .iopmod section");
    if (size < 27) fail(std::format("IRX: .iopmod is only {} bytes", size));
    const uint8_t* p = bytes.data() + at;
    Module m;
    m.info = read_le32(p);
    m.entry = read_le32(p + 4);
    m.gp = read_le32(p + 8);
    m.text_size = read_le32(p + 12);
    m.data_size = read_le32(p + 16);
    m.bss_size = read_le32(p + 20);
    m.version = read_le16(p + 24);
    if (m.info == 0xffffffff) return m;  // no module information: no name or version (IOPMEM.IRX)
    const char* name = reinterpret_cast<const char*>(p + 26);
    const void* nul = std::memchr(name, 0, size - 26);
    if (!nul) fail("IRX: the module name in .iopmod is not terminated");
    m.name.assign(name, static_cast<const char*>(nul));
    for (char c : m.name)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) >= 0x7f) fail("IRX: the module name is not printable");
    if (m.name.empty()) fail("IRX: the module has no name");
    return m;
}

std::vector<RomEntry> parse_romdir(std::span<const uint8_t> img) {
    if (img.size() < 32 || std::memcmp(img.data(), "RESET\0", 6) != 0) fail("IOPRP: no ROMDIR (the image does not begin with RESET)");
    std::vector<RomEntry> entries;
    uint64_t offset = 0;
    for (size_t at = 0;; at += 16) {
        if (at + 16 > img.size()) fail("IOPRP: the ROMDIR has no terminating entry");
        const uint8_t* e = img.data() + at;
        bool zero = true;
        for (int i = 0; i < 16; ++i) zero = zero && e[i] == 0;
        if (zero) break;
        RomEntry r;
        const void* nul = std::memchr(e, 0, 10);
        r.name.assign(reinterpret_cast<const char*>(e), nul ? static_cast<const char*>(nul) : reinterpret_cast<const char*>(e) + 10);
        for (char c : r.name)
            if (static_cast<unsigned char>(c) <= 0x20 || static_cast<unsigned char>(c) >= 0x7f) fail("IOPRP: a ROMDIR name is not printable");
        r.extinfo_size = read_le16(e + 10);
        r.size = read_le32(e + 12);
        if (offset + r.size > img.size()) fail(std::format("IOPRP: {} (0x{:x} bytes at 0x{:x}) lies outside the image", r.name, r.size, offset));
        r.offset = static_cast<uint32_t>(offset);
        offset = (offset + r.size + 15) & ~uint64_t(15);
        entries.push_back(std::move(r));
        if (entries.size() > 512) fail("IOPRP: more than 512 ROMDIR entries");
    }
    if (entries.size() < 3 || entries[1].name != "ROMDIR") fail("IOPRP: the second entry is not ROMDIR");
    // EXTINFO: each entry's records in turn, extinfo_size bytes each. A record: a 32-bit word (value: bits 0-15,
    // data length: 16-23, type: 24-31), then the data. Types: 1 date (4 bytes), 2 version (in the value), 3 comment,
    // 0x7f fixed (no data).
    const RomEntry* ext = nullptr;
    for (const RomEntry& r : entries)
        if (r.name == "EXTINFO") ext = &r;
    uint32_t pos = 0;
    for (RomEntry& r : entries) {
        if (!r.extinfo_size) continue;
        if (!ext || pos + r.extinfo_size > ext->size) fail("IOPRP: EXTINFO is shorter than the ROMDIR says");
        const uint8_t* p = img.data() + ext->offset + pos;
        uint32_t i = 0;
        while (i < r.extinfo_size) {
            if (i + 4 > r.extinfo_size) fail("IOPRP: truncated EXTINFO record for " + r.name);
            const uint32_t word = read_le32(p + i);
            const uint16_t value = static_cast<uint16_t>(word);
            const uint32_t length = word >> 16 & 0xff, type = word >> 24;
            i += 4;
            if (i + length > r.extinfo_size) fail("IOPRP: EXTINFO record overruns for " + r.name);
            switch (type) {
            case 1:
                if (length != 4) fail("IOPRP: EXTINFO date of length " + std::to_string(length));
                r.date = read_le32(p + i);
                break;
            case 2:
                r.has_version = true;
                r.version = value;
                break;
            case 3: {
                const char* c = reinterpret_cast<const char*>(p + i);
                const void* nul = std::memchr(c, 0, length);
                r.comment.assign(c, nul ? static_cast<const char*>(nul) : c + length);
                break;
            }
            case 0x7f: break;
            default: fail(std::format("IOPRP: unknown EXTINFO record type 0x{:02x} for {}", type, r.name));
            }
            i += length;
        }
        pos += r.extinfo_size;
    }
    return entries;
}

}  // namespace qilin::irx
