// Pausing the game under the settings menu (pause.hpp). Runtime code: no std::format.
#include "pause.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <mutex>

namespace tokyobus {

namespace {

std::mutex g_mutex;
std::condition_variable g_changed;
std::atomic<bool> g_requested{false};  // read without the lock on every vertical blank and block of sound
std::atomic<uint32_t> g_ended{0};
std::array<bool, static_cast<size_t>(HoldPoint::count)> g_held{};

}  // namespace

void request_pause(bool on) {
    {
        const std::lock_guard lock(g_mutex);
        if (!on && g_requested.load(std::memory_order_relaxed)) g_ended.fetch_add(1);  // (first: a clock read right after sees it)
        g_requested.store(on, std::memory_order_release);
    }
    g_changed.notify_all();
}

bool pause_requested() { return g_requested.load(std::memory_order_acquire); }

uint32_t pauses_ended() { return g_ended.load(); }

bool held_at(HoldPoint where) {
    const std::lock_guard lock(g_mutex);
    return g_held[static_cast<size_t>(where)];
}

bool hold_while_paused(HoldPoint where) {
    if (!g_requested.load(std::memory_order_acquire)) return false;
    std::unique_lock lock(g_mutex);
    if (!g_requested.load(std::memory_order_relaxed)) return false;
    bool& held = g_held[static_cast<size_t>(where)];
    held = true;
    g_changed.wait(lock, [] { return !g_requested.load(std::memory_order_relaxed); });
    held = false;
    return true;
}

}  // namespace tokyobus
