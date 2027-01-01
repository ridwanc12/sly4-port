// The lock of a 128-byte line (guest_atomic.h). It is held for a few nanoseconds and taken
// millions of times per second, mostly without contention, so it is a spin lock: a
// std::mutex took a sixth of the time of a busy SPU.
#pragma once

#include <atomic>

#include <emmintrin.h>

#include "memory/guest_memory.h"

namespace sly4 {

class alignas(64) LineLock {
public:
    void lock() {
        if (!try_lock()) [[unlikely]] wait();
    }
    bool try_lock() {
        uint32_t v = version_.load(std::memory_order_relaxed);
        return !(v & 1) && version_.compare_exchange_strong(v, v + 1, std::memory_order_acquire);
    }
    void unlock() { version_.store(version_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

    // Runs `copy`, which only reads the line, again until nobody held the lock meanwhile. It writes
    // nothing here, so that the lock stays in the caches of all SPUs that read.
    template <class Copy>
    void read(Copy copy) {
        for (int tries = 0; tries < 16; ++tries) {
            const uint32_t v = version_.load(std::memory_order_acquire);
            if (v & 1) {
                _mm_pause();
                continue;
            }
            copy();
            std::atomic_thread_fence(std::memory_order_acquire);
            if (version_.load(std::memory_order_relaxed) == v) return;
        }
        lock();
        copy();
        unlock();
    }

private:
    void wait();
    std::atomic<uint32_t> version_{0};  // odd while taken
};

constexpr size_t kLineLocks = 1024;
extern LineLock g_line_locks[kLineLocks];

// The lock of the 128-byte line holding `ea` (striped: several lines share one).
inline LineLock& guest_line_lock(GuestAddr ea) { return g_line_locks[(ea >> 7) % kLineLocks]; }

// The lines that an SPU has ever written, a bit for each. Only an SPU writes more than a word of a line
// in one step, so nobody can see half of such a step in any other line, and a copy of those needs no
// lock: most of what the SPUs read is code and data that stays as it was loaded.
extern std::atomic<uint64_t> g_spu_lines[1u << 19];
template <class Test>  // test(word, mask) for each word until it returns true
inline bool any_line_word(GuestAddr ea, uint32_t size, Test test) {
    const uint32_t first = ea >> 7, last = (ea + size - 1) >> 7;
    for (uint32_t w = first >> 6; w <= last >> 6; ++w) {
        uint64_t mask = ~0ull;
        if (w == first >> 6) mask &= ~0ull << (first & 63);
        if (w == last >> 6) mask &= ~0ull >> (63 - (last & 63));
        if (test(g_spu_lines[w], mask)) return true;
    }
    return false;
}
// After a copy without locks this must be asked again: the mark is set before the first write.
inline bool spu_wrote(GuestAddr ea, uint32_t size) {
    std::atomic_thread_fence(std::memory_order_acquire);
    return any_line_word(ea, size, [](std::atomic<uint64_t>& w, uint64_t mask) { return (w.load(std::memory_order_acquire) & mask) != 0; });
}
// Before an SPU writes there.
inline void spu_will_write(GuestAddr ea, uint32_t size) {
    any_line_word(ea, size, [](std::atomic<uint64_t>& w, uint64_t mask) {
        if ((w.load(std::memory_order_relaxed) & mask) != mask) w.fetch_or(mask);
        return false;
    });
}

}  // namespace sly4
