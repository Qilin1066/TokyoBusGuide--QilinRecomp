// The `qilin` tool's subcommands. Each is a function `int run(const qilin::cli::Args&)` returning the exit code,
// listed once in kCommands (main.cpp). To add one (docs/tools.md): declare `int cmd_<name>(const qilin::cli::Args&);`
// in your part's header, include that header in main.cpp, and add one line to kCommands.
#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qilin::cli {

// A command line the command doesn't take: an option it doesn't know or given twice, a value missing or given to a
// flag, a word too many. main.cpp reports it and exits with 2.
struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// The words after the subcommand's name, checked against what the command takes (`Command::options`, `positional`).
// "--name value" and "--name=value" give an option its value; a flag (an option without '=' in `options`) never
// takes the next word. Everything else is positional, in order. Strict, as the Dreamcast ports' tools: an unknown or
// repeated option, a missing value or an extra word is an error, never dropped without a word.
struct Args {
    std::vector<std::string> positional;
    std::vector<std::pair<std::string, std::string>> options;  // name without "--"

    bool has(std::string_view name) const {
        for (const auto& [k, v] : options)
            if (k == name) return true;
        return false;
    }
    std::optional<std::string> option(std::string_view name) const {
        for (const auto& [k, v] : options)
            if (k == name) return v;
        return std::nullopt;
    }
    // The positional argument at `index`, or empty.
    std::string at(size_t index) const { return index < positional.size() ? positional[index] : std::string(); }

    // `known`: the options taken, space-separated, each ending in '=' if it takes a value ("out= per-file= any");
    // `max_positional`: the most positional words.
    static Args parse(int count, char** values, std::string_view known, size_t max_positional) {
        // Whether `known` lists `name`, and if so whether it takes a value.
        const auto lookup = [known](std::string_view name) -> std::optional<bool> {
            for (size_t at = 0; at < known.size();) {
                size_t end = known.find(' ', at);
                if (end == std::string_view::npos) end = known.size();
                std::string_view entry = known.substr(at, end - at);
                const bool takes_value = entry.ends_with('=');
                if (takes_value) entry.remove_suffix(1);
                if (!entry.empty() && entry == name) return takes_value;
                at = end + 1;
            }
            return std::nullopt;
        };
        Args a;
        for (int i = 0; i < count; ++i) {
            std::string_view w = values[i];
            if (w.size() > 2 && w.starts_with("--")) {
                w.remove_prefix(2);
                std::string name(w), value;
                const size_t eq = w.find('=');
                if (eq != std::string_view::npos) name = std::string(w.substr(0, eq));
                const std::optional<bool> takes_value = lookup(name);
                if (!takes_value) throw UsageError("unknown option --" + name);
                if (a.has(name)) throw UsageError("--" + name + " is given twice");
                if (eq != std::string_view::npos) {
                    if (!*takes_value) throw UsageError("--" + name + " takes no value");
                    value = std::string(w.substr(eq + 1));
                } else if (*takes_value) {
                    if (i + 1 >= count) throw UsageError("--" + name + " needs a value");
                    value = values[++i];
                }
                a.options.emplace_back(std::move(name), std::move(value));
            } else {
                if (a.positional.size() == max_positional) throw UsageError("unexpected argument \"" + std::string(w) + "\"");
                a.positional.emplace_back(w);
            }
        }
        return a;
    }
};

// An option's number ("--per-file 200", "--base 0x100000"): digits only (in `base`; 16 also takes a leading 0x),
// within 32 bits, else a UsageError naming the option (not std::stoul's bare "stoul", nor "-1" taken as 4294967295).
inline uint32_t parse_number(std::string_view option, std::string_view text, int base = 10) {
    std::string_view digits = text;
    if (base == 16 && (digits.starts_with("0x") || digits.starts_with("0X"))) digits.remove_prefix(2);
    uint32_t value = 0;
    const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), value, base);
    if (digits.empty() || ec != std::errc() || end != digits.data() + digits.size())
        throw UsageError("--" + std::string(option) + " takes a " + (base == 16 ? "hexadecimal " : "") + "number up to " +
                         (base == 16 ? "ffffffff" : "4294967295") + ", not \"" + std::string(text) + "\"");
    return value;
}

using CommandFn = int (*)(const Args&);

struct Command {
    std::string_view name;
    std::string_view usage;    // "<game> [--out <dir>]"
    std::string_view summary;  // one line
    CommandFn run;
    std::string_view options;  // the options it takes, for Args::parse: "out= per-file= any"
    size_t positional;         // the most positional words it takes
};

}  // namespace qilin::cli
