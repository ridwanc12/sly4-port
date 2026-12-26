// Frame timeline (--timeline): what every thread did and waited for, kept in memory and written
// to a file only when the capture ends, so that it does not slow the game down.
// tools/play/timeline.py reads the file.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include <immintrin.h>

namespace sly4::timeline {

enum class Kind : uint32_t {
    CallBegin = 1,  // a: LR, b: name (const char*), c: r3 << 32 | r4
    CallEnd,        // c: r3
    SpuWait,        // a: pc, b: channel
    SpuWake,        // a: pc, b: channel, c: value
    SpuDma,         // a: pc, b: command << 32 | size, c: lsa << 32 | ea
    LineWrite,      // a: line, by the thread that wrote it
    RsxWait,        // a: address, b: value
    RsxWake,        // a: address
    RsxLabel,       // a: address, b: value
    RsxFlip,        // a: number
    RsxWork,        // a: 0 draw, 1 clear, 2 scaled copy, 3 flip; b: begin (time stamp)
    RsxIdle,        // a: 0 empty queue, 1 jump to itself; b: put
    Frame,          // a: number of the game's frame
    Mark,           // free use
};

struct Event {
    uint64_t t;
    uint32_t kind, a;
    uint64_t b, c;
};

extern std::atomic<bool> g_on;

void add(Kind k, uint32_t a, uint64_t b, uint64_t c);
inline bool on() { return g_on.load(std::memory_order_relaxed); }
inline void event(Kind k, uint32_t a = 0, uint64_t b = 0, uint64_t c = 0) {
    if (on()) [[unlikely]] add(k, a, b, c);
}

void start();
// Stops, waits for writers to leave and writes the file: "SLY4TL01", ticks per second, then for
// each thread its name and events, then the names used by CallBegin.
bool stop(const std::string& path);

}  // namespace sly4::timeline
