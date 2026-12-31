// Counts the memory that the program holds, by the code that asked for it.
// Replaces operator new and delete in sly4_alloc.exe. SLY4_ALLOC_OUT names a folder:
// each minute it gets a file NNNN.txt that tools/play/allocs.py compares.
#include <windows.h>
#include <psapi.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace {

constexpr uint32_t kSites = 1u << 16, kDepth = 10, kMinute = 60000;

struct Site {
    std::atomic<uint64_t> key{0};
    void* frames[kDepth]{};
    std::atomic<int64_t> bytes{0}, blocks{0};
    std::atomic<uint64_t> requests{0};
};
Site g_sites[kSites];
std::atomic<int64_t> g_bytes{0}, g_blocks{0};

// Directly in front of each block.
struct Header {
    uint32_t site;
    uint32_t offset;  // from the start of the memory that malloc returned
    uint64_t size;
};
static_assert(sizeof(Header) == 16);

uint32_t find_site() {
    void* frames[kDepth]{};
    RtlCaptureStackBackTrace(2, kDepth, frames, nullptr);
    uint64_t key = 14695981039346656037ull;
    for (void* f : frames) key = (key ^ uint64_t(f)) * 1099511628211ull;
    key |= 1;
    for (uint32_t i = uint32_t(key >> 40) % kSites, n = 0; n < kSites; ++n, i = (i + 1) % kSites) {
        uint64_t seen = g_sites[i].key.load(std::memory_order_acquire);
        if (seen == 0 && g_sites[i].key.compare_exchange_strong(seen, key)) {
            std::memcpy(g_sites[i].frames, frames, sizeof(frames));
            return i;
        }
        if (seen == key) return i;
    }
    return 0;
}

void* take(size_t size, size_t align) {
    if (align < 16) align = 16;
    uint8_t* const start = static_cast<uint8_t*>(std::malloc(size + align + sizeof(Header)));
    if (!start) return nullptr;
    uint8_t* const block = reinterpret_cast<uint8_t*>((uintptr_t(start) + sizeof(Header) + align - 1) & ~uintptr_t(align - 1));
    const uint32_t site = find_site();
    *reinterpret_cast<Header*>(block - sizeof(Header)) = {site, uint32_t(block - start), size};
    Site& s = g_sites[site];
    s.bytes += int64_t(size);
    ++s.blocks;
    ++s.requests;
    g_bytes += int64_t(size);
    ++g_blocks;
    return block;
}

void* take_or_throw(size_t size, size_t align) {
    void* const p = take(size, align);
    if (!p) throw std::bad_alloc();
    return p;
}

void give(void* block) {
    if (!block) return;
    const Header h = *reinterpret_cast<Header*>(static_cast<uint8_t*>(block) - sizeof(Header));
    Site& s = g_sites[h.site];
    s.bytes -= int64_t(h.size);
    --s.blocks;
    g_bytes -= int64_t(h.size);
    --g_blocks;
    std::free(static_cast<uint8_t*>(block) - h.offset);
}

void write_heaps(std::FILE* f) {
    struct Summary { DWORD cb; SIZE_T allocated, committed, reserved, max_reserve; };
    using Function = BOOL(WINAPI*)(HANDLE, DWORD, Summary*);
    static const auto summary = reinterpret_cast<Function>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernelbase.dll"), "HeapSummary")));
    HANDLE heaps[256];
    const DWORD n = GetProcessHeaps(256, heaps);
    for (DWORD i = 0; i < n && i < 256; ++i) {
        Summary s{sizeof(Summary), 0, 0, 0, 0};
        if (summary && summary(heaps[i], 0, &s))
            std::fprintf(f, "heap %p used %llu committed %llu%s\n", heaps[i], (unsigned long long)s.allocated, (unsigned long long)s.committed, heaps[i] == GetProcessHeap() ? " main" : "");
    }
}

DWORD WINAPI report(void* folder) {
    const uintptr_t base = uintptr_t(GetModuleHandleA(nullptr));
    for (int minute = 1;; ++minute) {
        Sleep(kMinute);
        char name[MAX_PATH];
        std::snprintf(name, sizeof(name), "%s/%04d.txt", static_cast<const char*>(folder), minute);
        std::FILE* const f = std::fopen(name, "w");
        if (!f) return 1;
        PROCESS_MEMORY_COUNTERS_EX memory{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
        std::fprintf(f, "private %llu\nours %lld in %lld blocks\n", (unsigned long long)memory.PrivateUsage, (long long)g_bytes.load(), (long long)g_blocks.load());
        write_heaps(f);
        for (const Site& s : g_sites) {
            if (!s.key.load(std::memory_order_acquire) || !s.requests.load()) continue;
            std::fprintf(f, "site %lld %lld %llu", (long long)s.bytes.load(), (long long)s.blocks.load(), (unsigned long long)s.requests.load());
            for (void* p : s.frames)
                if (p) std::fprintf(f, " %llx", (unsigned long long)(uintptr_t(p) - base));
            std::fputc('\n', f);
        }
        std::fclose(f);
    }
}

const bool g_started = [] {
    static char folder[MAX_PATH];
    if (GetEnvironmentVariableA("SLY4_ALLOC_OUT", folder, sizeof(folder))) CreateThread(nullptr, 1 << 20, report, folder, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    return true;
}();

}  // namespace

void* operator new(size_t n) { return take_or_throw(n, 16); }
void* operator new[](size_t n) { return take_or_throw(n, 16); }
void* operator new(size_t n, const std::nothrow_t&) noexcept { return take(n, 16); }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { return take(n, 16); }
void* operator new(size_t n, std::align_val_t a) { return take_or_throw(n, size_t(a)); }
void* operator new[](size_t n, std::align_val_t a) { return take_or_throw(n, size_t(a)); }
void* operator new(size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return take(n, size_t(a)); }
void* operator new[](size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return take(n, size_t(a)); }
void operator delete(void* p) noexcept { give(p); }
void operator delete[](void* p) noexcept { give(p); }
void operator delete(void* p, size_t) noexcept { give(p); }
void operator delete[](void* p, size_t) noexcept { give(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { give(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { give(p); }
void operator delete(void* p, std::align_val_t) noexcept { give(p); }
void operator delete[](void* p, std::align_val_t) noexcept { give(p); }
void operator delete(void* p, size_t, std::align_val_t) noexcept { give(p); }
void operator delete[](void* p, size_t, std::align_val_t) noexcept { give(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { give(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { give(p); }
