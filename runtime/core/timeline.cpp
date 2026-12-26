#include "core/timeline.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace sly4::timeline {

std::atomic<bool> g_on{false};

namespace {

constexpr size_t kPerThread = 3u << 20;

struct Buffer {
    std::string name;
    std::unique_ptr<Event[]> events{new Event[kPerThread]};
    std::atomic<size_t> n{0};
};
std::mutex g_lock;
std::vector<std::unique_ptr<Buffer>> g_buffers;  // kept until the process ends
uint64_t g_tsc0;
std::chrono::steady_clock::time_point g_t0;

Buffer& mine() {
    thread_local Buffer* b = nullptr;
    if (b) return *b;
    auto made = std::make_unique<Buffer>();
    PWSTR w = nullptr;
    if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &w)) && w)
        for (PWSTR p = w; *p; ++p) made->name += char(*p);
    LocalFree(w);
    std::lock_guard<std::mutex> g(g_lock);
    g_buffers.push_back(std::move(made));
    return *(b = g_buffers.back().get());
}

}  // namespace

void add(Kind k, uint32_t a, uint64_t b, uint64_t c) {
    Buffer& buf = mine();
    const size_t i = buf.n.load(std::memory_order_relaxed);
    if (i >= kPerThread) return;
    buf.events[i] = {__rdtsc(), uint32_t(k), a, b, c};
    buf.n.store(i + 1, std::memory_order_release);
}

void start() {
    g_tsc0 = __rdtsc();
    g_t0 = std::chrono::steady_clock::now();
    g_on = true;
}

bool stop(const std::string& path) {
    g_on = false;
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count();
    const double hz = double(__rdtsc() - g_tsc0) / seconds;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const auto str = [&](const std::string& s) {
        const uint32_t n = uint32_t(s.size());
        std::fwrite(&n, 4, 1, f);
        std::fwrite(s.data(), 1, n, f);
    };
    std::fwrite("SLY4TL01", 1, 8, f);
    std::fwrite(&hz, 8, 1, f);
    std::lock_guard<std::mutex> g(g_lock);
    const uint32_t threads = uint32_t(g_buffers.size());
    std::fwrite(&threads, 4, 1, f);
    std::map<uint64_t, const char*> names;
    for (const auto& b : g_buffers) {
        const uint64_t n = b->n.load(std::memory_order_acquire);
        str(b->name);
        std::fwrite(&n, 8, 1, f);
        std::fwrite(b->events.get(), sizeof(Event), n, f);
        for (uint64_t i = 0; i < n; ++i)
            if (b->events[i].kind == uint32_t(Kind::CallBegin)) names[b->events[i].b] = reinterpret_cast<const char*>(b->events[i].b);
    }
    const uint32_t count = uint32_t(names.size());
    std::fwrite(&count, 4, 1, f);
    for (const auto& [key, name] : names) {
        std::fwrite(&key, 8, 1, f);
        str(name ? name : "?");
    }
    return std::fclose(f) == 0;
}

}  // namespace sly4::timeline
