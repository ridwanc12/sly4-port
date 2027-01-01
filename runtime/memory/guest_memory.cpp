#include "memory/guest_memory.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "core/log.h"

namespace sly4 {

namespace {

DWORD to_win32(Protection p) {
    switch (p) {
        case Protection::ReadOnly: return PAGE_READONLY;
        case Protection::ReadWrite: return PAGE_READWRITE;
        default: return PAGE_NOACCESS;
    }
}

// [addr, addr + size) widened to whole pages; false if it leaves the 4 GiB space.
bool page_range(GuestAddr addr, uint32_t size, uint64_t& start, uint64_t& length) {
    if (size == 0) return false;
    start = addr & ~uint64_t(GuestMemory::kPageSize - 1);
    uint64_t end = (uint64_t(addr) + size + GuestMemory::kPageSize - 1) & ~uint64_t(GuestMemory::kPageSize - 1);
    if (end > GuestMemory::kSize) return false;
    length = end - start;
    return true;
}

// One byte for each page, 1 when committed, in the host memory right after the 4 GiB. VirtualQuery
// walks the whole region of equal pages, about 0.1 ms for one question about a large region.
constexpr uint64_t kPageMapSize = GuestMemory::kSize / GuestMemory::kPageSize;
uint8_t* page_map(uint8_t* base) { return base + GuestMemory::kSize; }
void mark_pages(uint8_t* base, uint64_t start, uint64_t length, uint8_t committed) {
    std::memset(page_map(base) + start / GuestMemory::kPageSize, committed, length / GuestMemory::kPageSize);
}

void wake_pages(const GuestMemory* mem, uint64_t start, uint64_t length);

}  // namespace

bool GuestMemory::reserve() {
    if (base_) return true;
    // Windows records the pages that are written (write_watch.h).
    void* p = VirtualAlloc(nullptr, kSize + kPageMapSize, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_NOACCESS);
    if (!p || !VirtualAlloc(page_map(static_cast<uint8_t*>(p)), kPageMapSize, MEM_COMMIT, PAGE_READWRITE)) {
        SLY4_ERROR("cannot reserve 4 GiB for the PS3 memory (error %lu)", GetLastError());
        return false;
    }
    base_ = static_cast<uint8_t*>(p);
    return true;
}

void GuestMemory::release() {
    if (base_) VirtualFree(base_, 0, MEM_RELEASE);
    base_ = nullptr;
}

bool GuestMemory::commit(GuestAddr addr, uint32_t size, Protection prot) {
    uint64_t start, length;
    if (!base_ || !page_range(addr, size, start, length)) return false;
    if (!VirtualAlloc(base_ + start, length, MEM_COMMIT, to_win32(prot))) {
        SLY4_ERROR("commit of 0x%08X (+0x%X) failed (error %lu)", addr, size, GetLastError());
        return false;
    }
    mark_pages(base_, start, length, 1);
    return true;
}

bool GuestMemory::protect(GuestAddr addr, uint32_t size, Protection prot) {
    uint64_t start, length;
    if (!base_ || !page_range(addr, size, start, length)) return false;
    wake_pages(this, start, length);
    DWORD old;
    return VirtualProtect(base_ + start, length, to_win32(prot), &old) != 0;
}

void GuestMemory::decommit(GuestAddr addr, uint32_t size) {
    uint64_t start, length;
    if (!base_ || !page_range(addr, size, start, length)) return;
    wake_pages(this, start, length);
    mark_pages(base_, start, length, 0);
    VirtualFree(base_ + start, length, MEM_DECOMMIT);
}

bool GuestMemory::is_committed(GuestAddr addr, uint32_t size) const {
    uint64_t start, length;
    if (!base_ || !page_range(addr, size, start, length)) return false;
    const uint8_t* first = page_map(base_) + start / kPageSize;
    return std::memchr(first, 0, length / kPageSize) == nullptr;
}

uint64_t GuestMemory::committed_bytes() const {
    uint64_t total = 0, pos = 0;
    while (base_ && pos < kSize) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(base_ + pos, &mbi, sizeof(mbi))) break;
        uint64_t region_end = static_cast<uint64_t>(static_cast<uint8_t*>(mbi.BaseAddress) - base_) + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT) total += std::min(region_end, kSize) - pos;
        pos = region_end;
    }
    return total;
}

std::optional<GuestAddr> GuestMemory::guest_of(const void* p) const {
    auto q = static_cast<const uint8_t*>(p);
    if (!base_ || q < base_ || q >= base_ + kSize) return std::nullopt;
    return static_cast<GuestAddr>(q - base_);
}

Vec128 GuestMemory::read128(GuestAddr addr) const {
    Vec128 v;
    const uint8_t* src = host(addr);
    for (int i = 0; i < 16; ++i) v.b[i] = src[15 - i];
    return v;
}

void GuestMemory::write128(GuestAddr addr, const Vec128& v) {
    uint8_t* dst = host(addr);
    for (int i = 0; i < 16; ++i) dst[i] = v.b[15 - i];
}

std::string GuestMemory::read_cstring(GuestAddr addr, size_t max_len) const {
    std::string s;
    uint64_t a = addr;
    while (s.size() < max_len && a < kSize) {
        if ((a & (kPageSize - 1)) == 0 || s.empty()) {
            if (!is_committed(static_cast<GuestAddr>(a), 1)) break;
        }
        char c = static_cast<char>(base_[a++]);
        if (!c) break;
        s.push_back(c);
    }
    return s;
}

namespace {

const GuestMemory* g_fault_memory = nullptr;
constexpr uint32_t kPage = GuestMemory::kPageSize;

void set_protection(GuestAddr page, bool read_only) {
    DWORD old = 0;
    VirtualProtect(g_fault_memory->host(page), kPage, read_only ? PAGE_READONLY : PAGE_READWRITE, &old);
}

// --watch-write: one guest page kept read-only; each write to it is reported and then let
// through, one instruction with the page writable (single step), after which it is
// protected again.
struct WriteWatch {
    GuestAddr page = 0, first = 0, last = 0;  // the page, and the watched bytes [first, last)
    WriteWatchHook hook = nullptr;
    bool armed = false;
};
WriteWatch g_watch;

// Tracked ranges (track_writes): their pages read-only, counted per page because ranges
// can share one. A write inside a range ends its tracking and is recorded; a write to a
// tracked page outside every range passes like a watched one.
std::mutex g_track_lock;
std::map<GuestAddr, uint32_t> g_tracked;                 // start -> size
std::vector<std::pair<GuestAddr, uint32_t>> g_written;  // ranges ended by a write
std::atomic<bool> g_any_written{false};
std::unique_ptr<std::atomic<uint8_t>[]> g_page_count;   // per 4 KiB page of the 4 GiB space
thread_local GuestAddr t_reprotect = 0;  // page to protect again after the single step (+1)
thread_local int t_host_writes = 0;     // HostWriteScope: this thread writes for the renderer

std::atomic<uint8_t>& page_count(GuestAddr page) { return g_page_count[page / kPage]; }

// Resting pages (rest_pages), one byte for each page of the 4 GiB space.
std::unique_ptr<std::atomic<uint8_t>[]> g_rests;
std::vector<GuestAddr> g_touched;
std::atomic<bool> g_any_touched{false};

// A page about to be written no longer rests. Under g_track_lock.
bool wake_page(GuestAddr page) {
    if (!g_rests[page / kPage].exchange(0)) return false;
    g_touched.push_back(page);
    g_any_touched.store(true, std::memory_order_release);
    if (!page_count(page)) set_protection(page, false);
    return true;
}
void wake_pages(const GuestMemory* mem, uint64_t start, uint64_t length) {
    if (!g_rests || mem != g_fault_memory) return;
    std::lock_guard<std::mutex> lk(g_track_lock);
    for (uint64_t p = start; p < start + length; p += kPage) wake_page(GuestAddr(p));
}

// Counts the range's pages up or down; the pages whose count leaves or reaches zero change
// protection, consecutive ones in a single call (a 1280x720 surface is 900 pages, and one
// VirtualProtect each cost milliseconds per frame).
void change_range(GuestAddr addr, uint32_t size, bool protect) {
    GuestAddr run = 0;
    uint32_t pages = 0;
    auto apply = [&] {
        if (!pages) return;
        DWORD old = 0;
        VirtualProtect(g_fault_memory->host(run), size_t(pages) * kPage, protect ? PAGE_READONLY : PAGE_READWRITE, &old);
        pages = 0;
    };
    for (GuestAddr p = addr & ~(kPage - 1); p < addr + size; p += kPage) {
        const bool flips = (protect ? page_count(p)++ == 0 : --page_count(p) == 0) && !g_rests[p / kPage];
        if (!flips) {
            apply();
            continue;
        }
        if (!pages) run = p;
        ++pages;
    }
    apply();
}
void protect_range(GuestAddr addr, uint32_t size) { change_range(addr, size, true); }
void unprotect_range(GuestAddr addr, uint32_t size) { change_range(addr, size, false); }

// Ends the tracking of every range overlapping [addr, addr + size); with `record` they go
// to the written list. Under g_track_lock.
bool end_tracking(GuestAddr addr, uint32_t size, bool record) {
    bool found = false;
    auto it = g_tracked.upper_bound(addr);
    if (it != g_tracked.begin()) --it;
    while (it != g_tracked.end() && it->first < addr + size) {
        if (it->first + it->second > addr) {
            unprotect_range(it->first, it->second);
            if (record) g_written.emplace_back(it->first, it->second);
            it = g_tracked.erase(it);
            found = true;
        } else {
            ++it;
        }
    }
    if (found && record) g_any_written = true;
    return found;
}

// Lets one write to `page` through: writable for one instruction, then protected again.
LONG pass_once(EXCEPTION_POINTERS* info, GuestAddr page) {
    set_protection(page, false);
    info->ContextRecord->EFlags |= 0x100;  // trap after this one instruction
    t_reprotect = page + 1;
    return EXCEPTION_CONTINUE_EXECUTION;
}

LONG CALLBACK guest_fault_handler(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* rec = info->ExceptionRecord;
    if (rec->ExceptionCode == EXCEPTION_SINGLE_STEP && t_reprotect) {
        const GuestAddr page = t_reprotect - 1;
        t_reprotect = 0;
        if (g_watch.armed && page == g_watch.page) {
            set_protection(page, true);
        } else if (g_page_count) {
            // Under the lock: another thread may have ended the last range on this page
            // meanwhile, and protecting it then would leave it read-only for good.
            std::lock_guard<std::mutex> lk(g_track_lock);
            if (page_count(page) > 0) set_protection(page, true);
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || rec->NumberParameters < 2 || !g_fault_memory)
        return EXCEPTION_CONTINUE_SEARCH;
    auto guest = g_fault_memory->guest_of(reinterpret_cast<const void*>(rec->ExceptionInformation[1]));
    if (guest && rec->ExceptionInformation[0] == 1) {
        const GuestAddr page = *guest & ~(kPage - 1);
        if (g_watch.armed && page == g_watch.page) {
            if (*guest >= g_watch.first && *guest < g_watch.last) g_watch.hook(*guest, rec->ExceptionAddress);
            return pass_once(info, page);
        }
        if (g_page_count) {
            std::lock_guard<std::mutex> lk(g_track_lock);
            if (wake_page(page) && !page_count(page)) return EXCEPTION_CONTINUE_EXECUTION;
            if (page_count(page) > 0) {
                // The renderer writing a surface back passes without ending anything; a
                // write inside a range ends it; one beside them passes once.
                if (t_host_writes || !end_tracking(*guest, 1, true)) {
                    if (page_count(page) > 0) return pass_once(info, page);
                }
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            // Its last range may have ended between the fault and here: then the page is
            // writable again and the write is simply retried.
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(g_fault_memory->host(page), &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT &&
                mbi.Protect == PAGE_READWRITE)
                return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (guest) {
        const char* kind = rec->ExceptionInformation[0] == 1 ? "write" : rec->ExceptionInformation[0] == 8 ? "execute" : "read";
        const uintptr_t exe = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        SLY4_ERROR("invalid access to PS3 memory: %s at 0x%08X (host code: RVA 0x%llX in sly4.exe; page %s, "
                   "%u watched ranges in it)",
                   kind, *guest, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(rec->ExceptionAddress) - exe),
                   g_fault_memory->is_committed(*guest & ~(kPage - 1), 1) ? "committed" : "not committed",
                   g_page_count ? unsigned(page_count(*guest & ~(kPage - 1))) : 0u);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void install_guest_fault_handler(const GuestMemory& mem) {
    if (!g_fault_memory) AddVectoredExceptionHandler(1, guest_fault_handler);
    g_fault_memory = &mem;
    if (!g_rests) g_rests = std::make_unique<std::atomic<uint8_t>[]>(0x100000);
    if (!g_page_count) g_page_count = std::make_unique<std::atomic<uint8_t>[]>(0x100000);
}

bool watch_writes(GuestAddr addr, uint32_t size, WriteWatchHook hook) {
    if (!g_fault_memory || !hook || !g_fault_memory->is_committed(addr, 1)) return false;
    g_watch.page = addr & ~(kPage - 1);
    g_watch.first = addr;
    g_watch.last = addr + size;
    g_watch.hook = hook;
    g_watch.armed = true;
    set_protection(g_watch.page, true);
    return true;
}

void track_writes(GuestAddr addr, uint32_t size) {
    if (!g_page_count || !size || !g_fault_memory->is_committed(addr, size)) return;
    std::lock_guard<std::mutex> lk(g_track_lock);
    end_tracking(addr, size, false);  // a range drawn again replaces the old one
    g_tracked[addr] = size;
    protect_range(addr, size);
}

void untrack_writes(GuestAddr addr, uint32_t size) {
    if (!g_page_count || !size) return;
    std::lock_guard<std::mutex> lk(g_track_lock);
    end_tracking(addr, size, false);
}

void before_host_write(GuestAddr addr, uint32_t size) {
    if (!g_page_count || !size) return;
    std::lock_guard<std::mutex> lk(g_track_lock);
    for (uint64_t p = addr & ~(kPage - 1); p < uint64_t(addr) + size; p += kPage) wake_page(GuestAddr(p));
    end_tracking(addr, size, true);
}

void before_host_write(const void* host, uint64_t size) {
    if (!g_fault_memory) return;
    if (auto g = g_fault_memory->guest_of(host)) before_host_write(*g, uint32_t(size));
}

bool take_written(std::vector<std::pair<GuestAddr, uint32_t>>& out) {
    if (!g_any_written.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lk(g_track_lock);
    out.swap(g_written);
    g_written.clear();
    g_any_written = false;
    return !out.empty();
}

bool rest_pages(GuestAddr addr, uint32_t size) {
    if (!g_rests || !size || !g_fault_memory->is_committed(addr, size)) return false;
    std::lock_guard<std::mutex> lk(g_track_lock);
    uint64_t run = 0, pages = 0;  // neighbours change in one call
    const auto apply = [&] {
        DWORD old = 0;
        if (pages) VirtualProtect(g_fault_memory->host(GuestAddr(run)), pages * kPage, PAGE_READONLY, &old);
        pages = 0;
    };
    for (uint64_t p = addr & ~(kPage - 1); p < uint64_t(addr) + size; p += kPage) {
        if (g_rests[p / kPage].exchange(1) || page_count(GuestAddr(p))) {
            apply();
            continue;
        }
        if (!pages++) run = p;
    }
    apply();
    return true;
}

bool take_touched(std::vector<GuestAddr>& pages) {
    if (!g_any_touched.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lk(g_track_lock);
    pages.clear();
    pages.swap(g_touched);
    g_any_touched = false;
    return !pages.empty();
}

HostWriteScope::HostWriteScope() { ++t_host_writes; }
HostWriteScope::~HostWriteScope() { --t_host_writes; }

}  // namespace sly4
