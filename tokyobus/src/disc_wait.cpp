// The wait for a disc image that can't be read (disc_wait.hpp).
#include "disc_wait.hpp"

#include <exception>
#include <thread>

namespace tokyobus {

namespace {
thread_local bool t_goes_on = false;
}

void DiscWait::goes_on() { t_goes_on = true; }

int64_t DiscWait::now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool DiscWait::trouble() const {
    return trouble_ != 0 || (reading_ != 0 && now_ms() - moved_ > patience_.count() / 2);
}

bool DiscWait::read(const qilin::host::DiscRead& read) {
    bool got = false;
    // (The first try is no trouble yet, and is made as the game ends too: most of these are the image's first opening.)
    try {
        const Reading now(*this);
        got = read();
    } catch (const std::exception&) {  // (out of memory: again below)
    }
    if (got) return true;
    ++trouble_;
    const auto once = [&] { return ended_ || (got = read()); };
    if (!asks_) (void)qilin::host::read_patiently(once, patience_, every_);
    if (!got && !ended_ && asks_) help_.read(once);  // (there may be a window only now)
    while (!got && ended_ && !t_goes_on) std::this_thread::sleep_for(std::chrono::hours(1));
    if (!got && ended_) gave_up_ = true;
    --trouble_;
    return got;
}

DiscWait& disc_wait() {
    static DiscWait* const one = new DiscWait;  // (never destroyed: threads wait in it as the process ends)
    return *one;
}

}  // namespace tokyobus
