// The wait for a disc image that can't be read (disc_wait.hpp).
#include "disc_wait.hpp"

#include <thread>

namespace tokyobus {

namespace {
thread_local bool t_goes_on = false;
}

void DiscWait::goes_on() { t_goes_on = true; }

bool DiscWait::read(const qilin::host::DiscRead& read) {
    ++trouble_;
    bool got = false;
    const auto once = [&] { return ended_ || (got = read()); };
    if (asks_) help_.read(once);
    else (void)qilin::host::read_patiently(once, patience_, every_);
    while (!got && ended_ && !t_goes_on) std::this_thread::sleep_for(std::chrono::hours(1));
    --trouble_;
    return got;
}

DiscWait& disc_wait() {
    static DiscWait* const one = new DiscWait;  // (never destroyed: threads wait in it as the process ends)
    return *one;
}

}  // namespace tokyobus
