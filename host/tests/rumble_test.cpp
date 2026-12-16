// RumbleOutput: what is sent to a pad's motors, and when a failed command is retried.
#include "qilin/host/rumble.hpp"

#include <cstdint>
#include <cstdio>

int main() {
    using qilin::host::RumbleOutput;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    {
        // A pad that can't rumble: every command fails.
        RumbleOutput rumble;
        unsigned sent = 0;
        const auto refuse = [&](uint16_t, uint16_t) {
            ++sent;
            return false;
        };
        uint64_t now = 1000;
        rumble.update(now, 0x8000, 0, refuse);
        check(sent == 1, "a start is sent");
        rumble.update(now + 50, 0x8000, 0, refuse);
        check(sent == 1, "a failed start waits before it is sent again");
        now += 200;
        sent = 0;
        for (unsigned ms = 0; ms < 2000; ms += 5) rumble.update(now + ms, 0, 0, refuse);
        check(sent == RumbleOutput::kStopAttempts, "a failing stop is given up once every lease has run out");
        check(RumbleOutput::kStopAttempts * RumbleOutput::kStopRetryMs > 300, "the stop is retried for longer than a start's lease");
        sent = 0;
        rumble.update(now + 5000, 0, 0, refuse);
        check(sent == 0, "and nothing more is sent while the game asks for none");
        rumble.update(now + 6000, 0x4000, 0, refuse);
        check(sent == 1, "a later start is tried again");
    }
    {
        // A stop that fails once, then succeeds.
        RumbleOutput rumble;
        unsigned sent = 0;
        bool accept = true;
        uint16_t last_low = 1;
        const auto send = [&](uint16_t low, uint16_t) {
            ++sent;
            last_low = low;
            return accept;
        };
        rumble.update(0, 0x8000, 0, send);
        accept = false;
        rumble.update(10, 0, 0, send);
        accept = true;
        rumble.update(20, 0, 0, send);
        check(sent == 2, "a failed stop waits its retry interval");
        rumble.update(30, 0, 0, send);
        check(sent == 3 && last_low == 0, "a failed stop is retried");
        rumble.update(1000, 0, 0, send);
        check(sent == 3, "an accepted stop is not sent again");
    }
    {
        // While it rumbles, the start is renewed before its lease ends.
        RumbleOutput rumble;
        unsigned sent = 0;
        const auto send = [&](uint16_t, uint16_t) {
            ++sent;
            return true;
        };
        rumble.update(0, 0x8000, 0x8000, send);
        rumble.update(50, 0x8000, 0x8000, send);
        check(sent == 1, "an unchanged strength is not sent again at once");
        rumble.update(100, 0x8000, 0x8000, send);
        check(sent == 2, "it is renewed every 100 ms");
    }
    return failures == 0 ? 0 : 1;
}
