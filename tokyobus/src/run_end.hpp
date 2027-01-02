// Whether the run before ended as one should, by the last of its log: "the game just closes" from a player can be a
// crash, which the log tells (fault.cpp, rt::fatal: "stopped: "), or the system ending it (no memory left, the power, a task
// manager), which it can't.
#pragma once

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus {

inline constexpr std::string_view kProgramEnds = "the program ends here";
// The log's last line on every way out the program takes itself.
inline void log_program_end() { qilin::rt::log("%s", kProgramEnds.data()); }

enum class RunEnd { well, error, unexplained };
inline RunEnd run_end(std::string_view log) {
    if (log.size() > 65536) log.remove_prefix(log.size() - 65536);
    if (log.empty() || log.find(kProgramEnds) != log.npos) return RunEnd::well;
    return log.find("\nstopped: ") != log.npos ? RunEnd::error : RunEnd::unexplained;
}

// The log of the run before kept as tokyobus.old.log, before this run's takes its name (it was written over: a player who
// started the game again after a crash had nothing left to send). How that run ended.
inline RunEnd keep_last_log(const std::filesystem::path& folder) {
    const std::filesystem::path log = folder / "tokyobus.log";
    std::string tail;
    if (std::FILE* f = qilin::open_file(log, "rb")) {
        if (std::fseek(f, 0, SEEK_END) == 0) {
            const long size = std::ftell(f);
            if (size > 0 && std::fseek(f, size > 65536 ? size - 65536 : 0, SEEK_SET) == 0) {
                tail.resize(65536);
                tail.resize(std::fread(tail.data(), 1, tail.size(), f));
            }
        }
        std::fclose(f);
    }
    std::error_code ec;
    std::filesystem::rename(log, folder / "tokyobus.old.log", ec);
    return run_end(tail);
}

}  // namespace tokyobus
