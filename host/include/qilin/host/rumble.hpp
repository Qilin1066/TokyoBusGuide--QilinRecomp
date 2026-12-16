#pragma once

#include <cstdint>

namespace qilin::host {

// Track the last command the device accepted. A failed command can leave
// the hardware state uncertain, so a later request must still reach it.
// Every start is sent with a lease (display.cpp: 300 ms) that SDL ends by
// itself, so a stop that keeps failing is retried only for longer than that
// lease: after it nothing this program started can still be running. (A pad
// that can't rumble fails every command, and was asked to stop every 20 ms
// for as long as the program ran.)
class RumbleOutput {
public:
    static constexpr uint64_t kStartRetryMs = 100, kStopRetryMs = 20;
    static constexpr unsigned kStopAttempts = 16;  // 16 attempts 20 ms apart: past a 300 ms lease

    template <class Send>
    void update(uint64_t now, uint16_t low, uint16_t high, Send send) {
        const bool active = low || high;
        if (!uncertain_ && low == low_ && high == high_ && (!active || now < renew_at_)) return;
        uint64_t& retry_at = active ? retry_start_at_ : retry_stop_at_;
        if (now < retry_at) return;
        if (active) failed_stops_ = 0;  // this start may itself be the one a stop has to end
        if (send(low, high)) {
            accepted(now, low, high);
        } else if (!active && ++failed_stops_ >= kStopAttempts) {
            accepted(now, 0, 0);  // every lease has run out: the motors are off
        } else {
            uncertain_ = true;
            retry_at = now + (active ? kStartRetryMs : kStopRetryMs);
        }
    }

private:
    void accepted(uint64_t now, uint16_t low, uint16_t high) {
        uncertain_ = false;
        low_ = low;
        high_ = high;
        renew_at_ = now + 100;
        retry_start_at_ = retry_stop_at_ = 0;
        failed_stops_ = 0;
    }

    bool uncertain_ = false;
    uint16_t low_ = 0, high_ = 0;
    uint64_t renew_at_ = 0, retry_start_at_ = 0, retry_stop_at_ = 0;
    unsigned failed_stops_ = 0;
};

}  // namespace qilin::host
