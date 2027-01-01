// A second copy of the PS3's video memory, in memory the card reads (docs/GPU.md). Most vertices stay the same for many
// frames. A page that did is copied here once and made read-only (rest_pages), and draws use the copy until someone writes
// the page.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "memory/guest_memory.h"
#include "rsx/rsx.h"

namespace sly4::rsx {

class VertexMirror {
public:
    static constexpr uint32_t kSize = kLocalSize;

    // copy: kSize bytes.
    void start(GuestMemory& mem, uint8_t* copy);
    // These pages were written and leave the copy. Work up to number `submission` may still read them.
    void written(const std::vector<GuestAddr>& pages, uint64_t submission);
    // The copy has these bytes, at ea - kLocalBase.
    bool holds(GuestAddr ea, uint32_t bytes) const;
    // A draw of this frame took these bytes from memory instead. The card is done with the work up to number `done`.
    void used(GuestAddr ea, uint32_t bytes, uint64_t frame, uint64_t done);

    uint32_t pages() const { return held_count_; }
    uint64_t dropped() const { return dropped_; }

private:
    static constexpr uint32_t kPage = GuestMemory::kPageSize, kPages = kSize / kPage;
    static constexpr uint32_t kFramesAlike = 4;       // before a page is copied, twice as many after each time it was wrong
    static constexpr uint32_t kCopiesPerFrame = 256;  // so that no frame gets long

    struct Page {
        uint64_t frame = 0, hash = 0;
        uint64_t read_until = 0;  // the last work that may read the copy
        uint32_t seen = 0;        // frames in which it was drawn
        uint8_t changes = 0;
        uint32_t needed() const { return kFramesAlike << std::min<uint32_t>(changes, 12); }
    };
    void changed(Page& p);

    GuestMemory* mem_ = nullptr;
    uint8_t* copy_ = nullptr;
    std::vector<Page> page_;
    std::vector<uint64_t> held_;  // one bit for each page
    uint64_t frame_ = 0, dropped_ = 0;
    uint32_t copies_ = 0, held_count_ = 0;
};

}  // namespace sly4::rsx
