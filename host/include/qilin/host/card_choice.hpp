// What each of the computer's graphics cards is chosen by (the settings' `gpu`): its name, as their
// order changes with a driver, a dock or a cable; two of one name told apart. No Vulkan here, so the
// tests need no card. (Wii Party's.)
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace qilin::host {

struct Card {
    std::string name;              // as its driver gives it
    std::array<uint8_t, 16> id{};  // its own (deviceUUID): two of one make have two
    std::string label{};           // what the player chooses it by (label_cards)
};

// Two alike are "X" and "X (2)". One listed twice (its driver installed twice) is one card: both
// entries have its label.
inline void label_cards(std::vector<Card>& cards) {
    for (size_t i = 0; i < cards.size(); ++i) {
        Card& c = cards[i];
        c.label.clear();
        int alike = 1;
        for (size_t k = 0; k < i && c.label.empty(); ++k) {
            if (cards[k].name != c.name) continue;
            if (cards[k].id == c.id) c.label = cards[k].label;
            else if (cards[k].label == (alike == 1 ? c.name : c.name + " (" + std::to_string(alike) + ")")) ++alike;
        }
        if (c.label.empty()) c.label = alike == 1 ? c.name : c.name + " (" + std::to_string(alike) + ")";
    }
}

}  // namespace qilin::host
