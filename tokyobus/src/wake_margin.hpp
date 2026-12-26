// How long before its time a sleeping thread asks to be woken, learned from how late this computer wakes it: the rest is
// waited for awake (kernel::idle_wait). A wake late by more than the margin raises it at once, half the way (a single hitch
// isn't the rule); wakes in time let it sink slowly. At most 2 ms, so that a sleep, which alone can correct it, still
// happens in every wait worth one.
#pragma once

#include <algorithm>
#include <cstdint>

namespace tokyobus {

class WakeMargin {
public:
    static constexpr int64_t kLeast = 200'000, kMost = 2'000'000;  // ns
    int64_t ns() const { return margin_; }
    // A sleep that ran out woke `late` ns after the time it asked for.
    void woke(int64_t late) {
        const int64_t want = late + late / 4 + 50'000;
        margin_ += want > margin_ ? (want - margin_ + 1) / 2 : (want - margin_) / 32;
        margin_ = std::clamp(margin_, kLeast, kMost);
    }

private:
    int64_t margin_ = 1'000'000;
};

}  // namespace tokyobus
