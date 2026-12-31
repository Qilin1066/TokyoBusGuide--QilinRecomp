// A disc read that fails (disc_help.hpp): tried again by itself, then only when the player says so, and never lost.
#include "qilin/host/disc_help.hpp"

#include <atomic>
#include <cstdio>
#include <new>
#include <thread>

namespace {
using namespace std::chrono_literals;

int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
template <class F>
bool soon(F f) {
    for (const auto until = std::chrono::steady_clock::now() + 10s; std::chrono::steady_clock::now() < until; std::this_thread::sleep_for(1ms))
        if (f()) return true;
    return false;
}
}  // namespace

int main() {
    using namespace qilin::host;
    int tries = 0;
    check(read_patiently([&] { return ++tries == 4; }, 10s, 1ms) && tries == 4, "a drive that wakes: read at the fourth try");
    tries = 0;
    check(!read_patiently([&] { return ++tries, false; }, 0ms, 1ms) && tries == 2, "one that doesn't: given up, after two tries at least");
    tries = 0;
    check(read_patiently([&] { return ++tries == 1 ? throw std::bad_alloc() : true; }, 10s, 1ms), "a try that throws is a failed one");

    DiscHelp help(5ms, 1ms);
    std::atomic<bool> connected{false};
    std::atomic<int> done{0}, reads{0};
    const auto body = [&] { help.read([&] { return ++reads, connected.load(); }), ++done; };
    std::thread one(body), two(body);
    check(soon([&] { return help.wanted(); }) && done == 0, "the player is asked, and the read waits");
    help.again();
    check(soon([&] { return help.wanted(); }) && done == 0, "tried again too early: asked once more");
    std::this_thread::sleep_for(50ms);  // (both wait by now)
    const int before = reads;
    std::this_thread::sleep_for(20ms);
    check(reads == before, "nothing is read while the player is asked");
    connected = true;
    help.again();
    check(soon([&] { return done == 2; }) && !help.wanted(), "connected again: every waiting read gets its bytes");
    if (done != 2) std::_Exit(1);
    one.join(), two.join();
    return g_failures ? 1 : 0;
}
