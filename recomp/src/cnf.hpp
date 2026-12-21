// SYSTEM.CNF: "BOOT2 = cdrom0:\SLPM_650.32;1", "VER = 1.04", "VMODE = NTSC". Throws std::runtime_error if BOOT2
// is missing or a line can't be read.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace qilin {

struct SystemCnf {
    std::string boot2;    // as written: "cdrom0:\SLPM_650.32;1"
    std::string elf;      // the disc path of the boot ELF: "/SLPM_650.32"
    std::string serial;   // "SLPM-65032", from the ELF's name
    std::string version;  // VER (may be empty)
    std::string vmode;    // VMODE (may be empty)
    std::vector<std::pair<std::string, std::string>> entries;  // each assignment, in order
};

SystemCnf parse_system_cnf(std::span<const uint8_t> text);

}  // namespace qilin
