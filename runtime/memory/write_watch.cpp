#include "memory/write_watch.h"

#include <algorithm>

#include <windows.h>

namespace sly4 {

bool WriteWatch::written_since(GuestMemory& m, GuestAddr ea, uint32_t size, uint64_t& stamp) {
    if (!size) return false;
    const uint64_t first = ea / 4096, last = (uint64_t(ea) + size - 1) / 4096;
    const uint8_t* base = m.host(0);
    ++clock_;
    constexpr size_t kPages = 512;
    void* pages[kPages];
    for (uint64_t from = first; from <= last;) {
        ULONG_PTR n = kPages;
        ULONG granularity = 0;
        if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, m.host(GuestAddr(from * 4096)), size_t((last + 1 - from) * 4096), pages, &n,
                          &granularity) != 0)
            return true;  // part of the range has no memory
        for (size_t i = 0; i < n; ++i) page_[size_t(static_cast<uint8_t*>(pages[i]) - base) / 4096] = clock_;
        if (n < kPages) break;
        from = uint64_t(static_cast<uint8_t*>(pages[n - 1]) - base) / 4096 + 1;
    }
    const uint64_t newest = *std::max_element(page_.begin() + long(first), page_.begin() + long(last) + 1);
    const bool written = newest > stamp;
    stamp = clock_;
    return written;
}

const std::vector<GuestAddr>& RestWatch::refresh() {
    if (!take_touched(written_)) {
        written_.clear();
        return written_;
    }
    ++clock_;
    for (const GuestAddr ea : written_) page_[ea / 4096] = clock_;
    return written_;
}

bool RestWatch::untouched(GuestAddr ea, uint32_t size, uint64_t since) const {
    if (since == clock_) return true;
    const uint64_t last = (uint64_t(ea) + size - 1) / 4096;
    for (uint64_t p = ea / 4096; p <= last; ++p)
        if (page_[p] > since) return false;
    return true;
}

}  // namespace sly4
