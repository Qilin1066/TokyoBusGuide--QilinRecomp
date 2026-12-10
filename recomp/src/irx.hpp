// IOP modules, identified only (the IOP is not executed): an IRX's name and version from its .iopmod section, and the
// modules an IOPRP*.IMG replacement image holds (its ROMDIR). Throws std::runtime_error on anything malformed.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace qilin::irx {

struct Module {
    uint32_t info = 0;     // the module information's address; 0xffffffff: the module has none (then no name, version 0)
    std::string name;      // "Sound_Device_Library"
    uint16_t version = 0;  // 0x0303: major in the high byte, minor in the low
    uint32_t entry = 0, gp = 0, text_size = 0, data_size = 0, bss_size = 0;
};

std::string version_text(uint16_t version);  // "3.03" (hex digits: 0x020a is "2.0a")

// An IRX (ELF type 0xFF80 with an .iopmod section).
Module parse_irx(std::span<const uint8_t> bytes);

struct RomEntry {
    std::string name;            // "CDVDMAN"
    uint32_t offset = 0, size = 0;  // within the image
    uint16_t extinfo_size = 0;
    uint32_t date = 0;           // EXTINFO date (0x20030926-like BCD), 0 if none
    bool has_version = false;
    uint16_t version = 0;        // EXTINFO version
    std::string comment;         // EXTINFO comment
};

// An IOPRP image (ROMDIR: "RESET", "ROMDIR", "EXTINFO", modules...).
std::vector<RomEntry> parse_romdir(std::span<const uint8_t> image);

}  // namespace qilin::irx
