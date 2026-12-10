// The `qilin` tool's subcommands. Each is a function `int run(const qilin::cli::Args&)` returning the exit code,
// listed once in kCommands (main.cpp). To add one (docs/tools.md): declare `int cmd_<name>(const qilin::cli::Args&);`
// in your part's header, include that header in main.cpp, and add one line to kCommands.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qilin::cli {

// The words after the subcommand's name. "--name value" and "--name=value" are options ("--name" alone, or followed
// by another "--option", is a flag with an empty value); everything else is positional, in order.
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

    static Args parse(int count, char** values) {
        Args a;
        for (int i = 0; i < count; ++i) {
            std::string_view w = values[i];
            if (w.size() > 2 && w.starts_with("--")) {
                w.remove_prefix(2);
                if (const size_t eq = w.find('='); eq != std::string_view::npos) {
                    a.options.emplace_back(std::string(w.substr(0, eq)), std::string(w.substr(eq + 1)));
                } else if (i + 1 < count && !std::string_view(values[i + 1]).starts_with("--")) {
                    a.options.emplace_back(std::string(w), values[++i]);
                } else {
                    a.options.emplace_back(std::string(w), std::string());
                }
            } else {
                a.positional.emplace_back(w);
            }
        }
        return a;
    }
};

using CommandFn = int (*)(const Args&);

struct Command {
    std::string_view name;
    std::string_view usage;    // "<game> [--out <dir>]"
    std::string_view summary;  // one line
    CommandFn run;
};

}  // namespace qilin::cli
