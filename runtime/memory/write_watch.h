// Which pages of guest memory were written, as Windows records it for memory reserved with
// MEM_WRITE_WATCH. Asking about 1 MB takes 2 us, reading it to compare a hash about 100 us.
#pragma once

#include <cstdint>
#include <vector>

#include "memory/guest_memory.h"

namespace sly4 {

// Used by one thread. Any number of ranges can share a page.
class WriteWatch {
public:
    // True if a page of [ea, ea + size) was written since the call that set `stamp` (0: never
    // asked). Sets `stamp`; a write that comes after this call is reported by the next one.
    bool written_since(GuestMemory& m, GuestAddr ea, uint32_t size, uint64_t& stamp);

private:
    uint64_t clock_ = 0;
    std::vector<uint64_t> page_ = std::vector<uint64_t>(GuestMemory::kSize / 4096);  // when it was found written
};

// The writes to resting pages (rest_pages), for one thread. An answer costs no call of Windows.
class RestWatch {
public:
    // Learns of the writes since the last call and names their pages.
    const std::vector<GuestAddr>& refresh();
    uint64_t now() const { return clock_; }
    // True if no page of [ea, ea + size) was written after `since`, when all of them rested.
    bool untouched(GuestAddr ea, uint32_t size, uint64_t since) const;

private:
    uint64_t clock_ = 1;
    std::vector<GuestAddr> written_;
    std::vector<uint64_t> page_ = std::vector<uint64_t>(GuestMemory::kSize / 4096);  // when it was written last
};

}  // namespace sly4
