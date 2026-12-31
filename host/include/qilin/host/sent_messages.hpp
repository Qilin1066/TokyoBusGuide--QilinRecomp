// Windows: what another thread's SendMessage to this thread's window waits for. A graphics driver may send some from
// the thread that makes or shows the window's images (it covers the screen, or changes its mode). The window's thread
// answers them as it reads its events; standing in a wait for the very thread that sent one it never did, and the game
// stood still for good. A wait of the window's thread therefore looks here once it lasts. (From Grabbed by the
// Ghoulies'.) Runtime code: no std::format.
#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace qilin::host {

// Answers those that wait now. The events posted (the mouse, the keys) stay for the window's own poll. Nothing on the
// other systems, or on a thread without a window.
void answer_sent_messages() noexcept;

// `condition`'s wait until `ready()`, with `lock` held, answering what is sent once it has lasted `patience`: a wait of
// the usual length costs nothing, and runs no window code beside the thread waited for.
template <class Ready>
void wait_answering(std::condition_variable& condition, std::unique_lock<std::mutex>& lock, Ready ready,
                    [[maybe_unused]] std::chrono::milliseconds patience = std::chrono::milliseconds(100)) {
#if defined(_WIN32)
    while (!condition.wait_for(lock, patience, ready)) {
        lock.unlock();
        answer_sent_messages();
        lock.lock();
        patience = std::chrono::milliseconds(5);  // (one often follows another, each waited for)
    }
#else
    condition.wait(lock, ready);
#endif
}

}  // namespace qilin::host
