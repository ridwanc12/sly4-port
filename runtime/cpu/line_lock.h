// The lock of a 128-byte line (guest_atomic.h). It is held for a few nanoseconds and taken
// millions of times per second, mostly without contention, so it is a spin lock: a
// std::mutex took a sixth of the time of a busy SPU.
#pragma once

#include <atomic>

#include "memory/guest_memory.h"

namespace sly4 {

class alignas(64) LineLock {
public:
    void lock() {
        if (taken_.exchange(true, std::memory_order_acquire)) [[unlikely]] wait();
    }
    void unlock() { taken_.store(false, std::memory_order_release); }

private:
    void wait();
    std::atomic<bool> taken_{false};
};

constexpr size_t kLineLocks = 1024;
extern LineLock g_line_locks[kLineLocks];

// The lock of the 128-byte line holding `ea` (striped: several lines share one).
inline LineLock& guest_line_lock(GuestAddr ea) { return g_line_locks[(ea >> 7) % kLineLocks]; }

}  // namespace sly4
