// qilin: the build-time tools. `qilin <command> <game> ...`, where <game> is a disc image (.iso) or a folder holding
// the disc's files. The commands are listed in kCommands below (docs/tools.md says how to add one).
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <vector>

#include "command.hpp"
#include "identify.hpp"
#include "irx.hpp"
#include "out_file.hpp"
#include "qilin/command_line.hpp"
#include "qilin/disc_image_path.hpp"
#include "qilin/path.hpp"
// Parts C and E: include the header declaring your command here.
#include "ee_lift.hpp"
#include "vu_find.hpp"

namespace {

using namespace qilin;
using cli::Args;

bool need_game(const Args& a, const char* command) {
    if (!a.at(0).empty()) return true;
    std::println(stderr, "qilin {}: give the game (an .iso or a folder)", command);
    return false;
}

int cmd_info(const Args& a) {
    if (!need_game(a, "info")) return 2;
    const Game g = open_game(native_path(a.at(0)), a.has("any"));
    std::println("game:      {} ({})", g.info ? g.info->key : "unknown", g.info ? g.info->title : "not a supported build");
    std::println("source:    {}", g.disc->is_image() ? "disc image, volume \"" + g.disc->volume_id() + "\", " +
                                                           std::to_string(g.disc->volume_sectors()) + " sectors" +
                                                           (g.disc->truncated() ? " (the image is trimmed: shorter than its volume)" : "")
                                                     : std::string("folder"));
    std::println("serial:    {}  VER {}  VMODE {}", g.cnf.serial, g.cnf.version, g.cnf.vmode);
    std::println("boot:      {}", g.cnf.boot2);
    std::println("elf:       {} bytes, SHA-256 {}", g.elf_bytes.size(), g.sha256);
    std::println("entry:     0x{:08x}", g.elf.entry);
    if (g.elf.reginfo) std::println("gp:        0x{:08x} (.reginfo, gpr mask 0x{:08x})", g.elf.reginfo->gp, g.elf.reginfo->gpr_mask);
    else std::println("gp:        none (no .reginfo)");
    std::println("image:     0x{:08x}-0x{:08x} ({} bytes)", g.image.base, g.image.end(), g.image.memory.size());
    std::println("segments:");
    for (const ps2::Segment& s : g.elf.segments)
        std::println("  type 0x{:08x} file 0x{:06x}+0x{:06x} vaddr 0x{:08x} mem 0x{:07x} flags {}{}{} align 0x{:x}", s.type, s.offset,
                     s.file_size, s.vaddr, s.memory_size, s.flags & 4 ? 'r' : '-', s.flags & 2 ? 'w' : '-', s.flags & 1 ? 'x' : '-', s.align);
    std::println("sections:");
    for (const ps2::Section& s : g.elf.sections)
        if (s.type)
            std::println("  {:<12} type 0x{:08x} addr 0x{:08x} size 0x{:07x} {}{}{}", s.name, s.type, s.address, s.size,
                         s.flags & ps2::kShfAlloc ? 'a' : '-', s.flags & ps2::kShfWrite ? 'w' : '-', s.flags & ps2::kShfExec ? 'x' : '-');
    return 0;
}

int cmd_files(const Args& a) {
    if (!need_game(a, "files")) return 2;
    const auto disc = disc::Disc::open(native_path(a.at(0)));
    for (const disc::Entry& e : disc->files())
        std::println("{:>8} {:>11} {}{}", e.lba, e.size, e.path, disc->readable(e) ? "" : "  (past the end of the trimmed image)");
    std::println("{} files", disc->files().size());
    return 0;
}

int cmd_irx(const Args& a) {
    if (!need_game(a, "irx")) return 2;
    const auto disc = disc::Disc::open(native_path(a.at(0)));
    int count = 0;
    for (const disc::Entry& e : disc->files()) {
        const std::string name = e.path.substr(e.path.rfind('/') + 1);
        const bool irx = name.ends_with(".IRX");
        const bool ioprp = name.starts_with("IOPRP") && name.ends_with(".IMG");
        if (!irx && !ioprp) continue;
        if (e.size > (16u << 20)) throw std::runtime_error(e.path + " is too large for an IOP module");
        const std::vector<uint8_t> bytes = disc->read_file(e.path);
        if (irx) {
            irx::Module m;
            try {
                m = irx::parse_irx(bytes);
            } catch (const std::exception& x) {
                throw std::runtime_error(e.path + ": " + x.what());
            }
            if (m.info == 0xffffffff) m.name = "(no module info)";
            std::println("{:<28} {:<24} {:>5}  text 0x{:05x} data 0x{:05x} bss 0x{:05x}", e.path, m.name, irx::version_text(m.version),
                         m.text_size, m.data_size, m.bss_size);
            ++count;
            continue;
        }
        std::println("{} (IOPRP image, {} bytes):", e.path, e.size);
        for (const irx::RomEntry& r : irx::parse_romdir(bytes)) {
            std::string module;
            if (r.size >= 4 && bytes[r.offset] == 0x7f && bytes[r.offset + 1] == 'E') {
                irx::Module m;
                try {
                    m = irx::parse_irx(std::span(bytes).subspan(r.offset, r.size));
                } catch (const std::exception& x) {
                    throw std::runtime_error(e.path + " " + r.name + ": " + x.what());
                }
                module = m.name + " " + irx::version_text(m.version);
            }
            std::println("  {:<10} {:>7} bytes  ext version {:<5} date {:08x}  {}{}", r.name, r.size,
                         r.has_version ? irx::version_text(r.version) : std::string("-"), r.date, module,
                         r.comment.empty() ? std::string() : "  \"" + r.comment + "\"");
        }
    }
    std::println("{} IRX files", count);
    return 0;
}

int cmd_extract(const Args& a) {
    if (a.positional.size() < 2) {
        std::println(stderr, "qilin extract: give the game and the file's path on the disc");
        return 2;
    }
    const auto disc = disc::Disc::open(native_path(a.at(0)));
    const disc::Entry& e = disc->get(a.at(1));
    if (!disc->readable(e)) throw std::runtime_error(e.path + " lies past the end of the trimmed image");
    const std::filesystem::path out = native_path(a.option("out").value_or(e.path.substr(e.path.rfind('/') + 1)));
    // Opening the output empties it: never the disc image being read (nor, from a folder, the file itself; nor, from a
    // .cue sheet, the sheet or the track file it names, which is where the bytes are).
    {
        std::vector<std::filesystem::path> sources;
        if (disc->is_image()) {
            sources.push_back(native_path(a.at(0)));
            if (const auto image = disc_sectors::image_file(native_path(a.at(0)))) sources.push_back(image->path);
        } else {
            sources.push_back(disc->host_path(e));
        }
        for (const std::filesystem::path& source : sources) {
            std::error_code ec;
            if (std::filesystem::equivalent(out, source, ec))
                throw std::runtime_error("won't write " + utf8_path(out) + ": it is what " + e.path + " is read from (give another --out)");
        }
    }
    std::FILE* f = open_file(out, "wb");
    if (!f) throw std::runtime_error("can't create " + utf8_path(out) + ": " + errno_text(errno));
    std::vector<uint8_t> chunk(1u << 20);
    bool ok = true;
    for (uint64_t at = 0; at < e.size && ok; at += chunk.size()) {
        const size_t n = static_cast<size_t>(std::min<uint64_t>(chunk.size(), e.size - at));
        try {
            disc->read(e, at, std::span(chunk).first(n));
        } catch (...) {
            std::fclose(f);
            std::error_code ec;
            std::filesystem::remove(out, ec);
            throw;
        }
        ok = std::fwrite(chunk.data(), 1, n, f) == n;
    }
    int error = ok ? 0 : errno;
    if (std::fclose(f) != 0 && ok) {
        ok = false;
        error = errno;
    }
    if (!ok) {
        std::error_code ec;
        std::filesystem::remove(out, ec);
        throw std::runtime_error("can't write " + utf8_path(out) + ": " + errno_text(error));
    }
    std::println("{} -> {} ({} bytes)", e.path, utf8_path(out), e.size);
    return 0;
}

// The players' launcher's identify contract (tools/player-kit/launcher/ADOPTING.md): with --json, one JSON object on
// standard output and nothing else; exit 0 the supported build, 3 readable but not it, 2 unusable (unreadable, not a
// PS2 game, or an incomplete dump). Reasons for a developer go to standard error.
int cmd_identify(const Args& a) {
    const bool json = a.has("json");
    Identity id;
    if (a.at(0).empty() || a.positional.size() > 1) {
        id.exit = 2;
        id.message = "Choose a disc image (.iso, raw .bin or single-track .cue).";
        id.detail = "usage: qilin identify <iso-or-folder> [--json] [--build <name>]";
    } else {
        id = identify(native_path(a.at(0)), a.option("build").value_or(""));
    }
    if (!id.detail.empty()) std::println(stderr, "qilin identify: {}", id.detail);
    if (json) std::println("{}", identity_json(id));
    else std::println("{}", id.message);
    return id.exit;
}

int cmd_help(const Args&);

constexpr cli::Command kCommands[] = {
    {"info", "<game> [--any]", "the game, serial, ELF layout, entry and gp (--any: accept an unsupported build)", cmd_info, "any", 1},
    {"files", "<game>", "the disc's files: LBA, size, path", cmd_files, "", 1},
    {"irx", "<game>", "the IOP modules (IRX names and versions, IOPRP image contents)", cmd_irx, "", 1},
    {"extract", "<game> <path> [--out <file>]", "copy one file off the disc", cmd_extract, "out=", 2},
    {"identify", "<game> [--json] [--build <name>]", "which game and build the disc is, and whether the dump is whole (exit 0/3/2)", cmd_identify, "json build=", SIZE_MAX},
    // Parts C (insns, cfg, lift) and E (vu): one line each here.
    {"insns", "<game>", "the EE code's instruction profile: count per mnemonic, words that don't decode", ee::cmd_insns, "any", 1},
    {"cfg", "<game> [--functions] [--disasm]", "the EE control flow: functions, switches, every word accounted for", ee::cmd_cfg, "any functions disasm dump=", 1},
    {"lift", "<game> --out <dir> [--per-file N] [--unchecked]", "lift the EE program to C++ (ee_*.cpp, ee_functions.cpp; --unchecked: another version of either disc, docs/tools.md)", ee::cmd_lift, "out= per-file= any unchecked", 1},
    {"disasm", "<game> | <words.bin> --base <hex>", "R5900 disassembly (objdump's mips:5900 text): the code areas, or raw words", ee::cmd_disasm, "base= any", 1},
    {"vu", "<game> [--out <dir>] [--disasm] [--scan-disc] [--all-entries] [--unchecked]", "the VU microprograms: find, list, translate (docs/vu.md)", cmd_vu, "out= disasm scan-disc all-entries verbose unchecked", 1},
    {"help", "", "this list", cmd_help, "", 0},
};

int cmd_help(const Args&) {
    std::println("usage: qilin <command> ...  (<game>: a PS2 disc image (.iso) or a folder of its files)");
    std::println("       qilin --version");
    for (const cli::Command& c : kCommands) std::println("  qilin {} {}\n      {}", c.name, c.usage, c.summary);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const qilin::CommandLine line(argc, argv);
        if (line.count() < 2) {
            cmd_help({});
            return 2;
        }
        const std::string_view name = line.values()[1];
        if (name == "--help" || name == "-h" || name == "/?") return cmd_help({});
        if (name == "--version") {  // (the player kit's checks and the launcher's updater compare it with the release)
            std::println("qilin {}", QILIN_VERSION);
            return 0;
        }
        for (const cli::Command& c : kCommands) {
            if (c.name != name) continue;
            // A command line the command can't take, also one it finds so itself (a number that isn't one,
            // cli::parse_number): said with its usage, exit 2.
            try {
                const Args args = Args::parse(line.count() - 2, line.values() + 2, c.options, c.positional);
                return c.run(args);
            } catch (const cli::UsageError& e) {
                std::println(stderr, "qilin {}: {} (usage: qilin {} {})", name, e.what(), name, c.usage);
                return 2;
            }
        }
        std::println(stderr, "qilin: unknown command \"{}\" (qilin help lists them)", name);
        return 2;
    } catch (const std::exception& e) {
        std::println(stderr, "qilin: error: {}", e.what());
        return 1;
    }
}
