// The file writer (qilin/host/file_writer.hpp): jobs off the poster's thread, in order; a keyed job not yet
// begun replaced by a newer one; wait() for everything posted before it, with and without a limit; a job's
// exception dropped; the destructor running what is left.
#include "qilin/host/file_writer.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
int g_failures = 0;
void check(bool ok, const char* label) {
    if (ok) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", label);
}
}  // namespace

int main() {
    using namespace std::chrono_literals;
    const std::thread::id me = std::this_thread::get_id();
    {
        qilin::host::FileWriter writer;
        std::mutex m;
        std::vector<std::string> ran;
        std::atomic<bool> elsewhere{true};
        // A first job held until released, so the keyed ones after it are still waiting.
        std::atomic<bool> release{false};
        writer.post([&] {
            while (!release.load()) std::this_thread::sleep_for(1ms);
            if (std::this_thread::get_id() == me) elsewhere = false;
            const std::lock_guard g(m);
            ran.push_back("first");
        });
        for (int i = 1; i <= 5; ++i)
            writer.post([&, i] {
                const std::lock_guard g(m);
                ran.push_back("settings " + std::to_string(i));
            }, "settings");
        writer.post([&] {
            const std::lock_guard g(m);
            ran.push_back("capture");
        });
        writer.post([] { throw std::runtime_error("a failed write"); });
        writer.post([&] {
            const std::lock_guard g(m);
            ran.push_back("after the throw");
        });
        check(writer.busy(), "busy while jobs wait");
        check(!writer.wait(20ms), "a wait with a limit gives up while the first job is held");
        release = true;
        check(writer.wait(), "wait returns once everything posted has run");
        check(!writer.busy(), "idle after the wait");
        check(elsewhere.load(), "jobs run off the poster's thread");
        const std::vector<std::string> want{"first", "settings 5", "capture", "after the throw"};
        check(ran == want, "in order; the newest settings written once, in the first one's place; a throw dropped");

        // A keyed job already running isn't replaced: the next one runs after it.
        std::atomic<bool> go{false};
        std::atomic<int> runs{0};
        std::atomic<bool> begun{false};
        writer.post([&] {
            begun = true;
            while (!go.load()) std::this_thread::sleep_for(1ms);
            ++runs;
        }, "k");
        while (!begun.load()) std::this_thread::sleep_for(1ms);
        writer.post([&] { ++runs; }, "k");
        go = true;
        check(writer.wait(2s) && runs.load() == 2, "a keyed job that has begun is followed, not replaced");

        // A job waiting for its own writer doesn't hang.
        std::atomic<bool> inner{true};
        writer.post([&] { inner = writer.wait(); });
        check(writer.wait() && !inner.load(), "a wait from the writer's own thread returns at once");
    }
    {
        std::atomic<int> left{0};
        {
            qilin::host::FileWriter writer;
            for (int i = 0; i < 10; ++i)
                writer.post([&] {
                    std::this_thread::sleep_for(1ms);
                    ++left;
                });
        }
        check(left.load() == 10, "the destructor runs what is left");
    }
    {
        std::atomic<bool> ran{false};
        qilin::host::file_writer().post([&] { ran = true; });
        check(qilin::host::wait_for_file_writes() && ran.load(), "the program's writer, waited for");
    }
    if (g_failures == 0) std::printf("file writer: all passed\n");
    return g_failures ? 1 : 0;
}
