// Names for devices the player chooses by name (sound outputs, displays), where the system gives
// two of them the same one (two monitors of a model, two of the same headset): "Name", "Name (2)",
// "Name (3)" ... in the system's order. The first keeps its plain name, so a choice kept before
// means what it meant. A device really called "Name (2)" keeps that name.
#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace qilin::host {

inline std::vector<std::string> numbered_names(std::vector<std::string> names) {
    std::map<std::string, std::size_t> seen;
    for (const std::string& name : names) seen.try_emplace(name, 0);
    for (std::string& name : names) {
        std::size_t& number = seen.find(name)->second;
        if (name.empty() || ++number == 1) continue;
        const std::string base = name + " (";
        std::string numbered = base + std::to_string(number) + ")";
        while (seen.contains(numbered)) numbered = base + std::to_string(++number) + ")";
        name = numbered;
    }
    return names;
}

}  // namespace qilin::host
