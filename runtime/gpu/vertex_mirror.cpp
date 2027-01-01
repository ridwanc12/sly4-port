#include "gpu/vertex_mirror.h"

#include <cstring>

#include "gpu/rsx_shader_util.h"

namespace sly4::rsx {

void VertexMirror::start(GuestMemory& mem, uint8_t* copy) {
    mem_ = &mem;
    copy_ = copy;
    page_.assign(kPages, {});
    held_.assign(kPages / 64 + 1, 0);
}

void VertexMirror::changed(Page& p) {
    p.seen = 0;
    if (p.changes < 255) ++p.changes;
}

void VertexMirror::written(const std::vector<GuestAddr>& pages, uint64_t submission) {
    for (const GuestAddr ea : pages) {
        const uint32_t i = (ea - kLocalBase) / kPage;
        if (!copy_ || ea < kLocalBase || i >= kPages || !(held_[i / 64] >> (i % 64) & 1)) continue;
        held_[i / 64] &= ~(1ull << (i % 64));
        page_[i].read_until = submission;
        changed(page_[i]);
        --held_count_;
        ++dropped_;
    }
}

bool VertexMirror::holds(GuestAddr ea, uint32_t bytes) const {
    if (!copy_ || ea < kLocalBase || uint64_t(ea - kLocalBase) + bytes > uint64_t(kPages) * kPage || !bytes) return false;
    const uint32_t first = (ea - kLocalBase) / kPage, last = (ea - kLocalBase + bytes - 1) / kPage;
    for (uint32_t w = first / 64; w <= last / 64; ++w) {
        uint64_t wanted = ~0ull;
        if (w == first / 64) wanted &= ~0ull << (first % 64);
        if (w == last / 64) wanted &= ~0ull >> (63 - last % 64);
        if ((held_[w] & wanted) != wanted) return false;
    }
    return true;
}

void VertexMirror::used(GuestAddr ea, uint32_t bytes, uint64_t frame, uint64_t done) {
    if (!copy_ || ea < kLocalBase || uint64_t(ea - kLocalBase) + bytes > uint64_t(kPages) * kPage || !bytes) return;
    if (frame_ != frame) {
        frame_ = frame;
        copies_ = 0;
    }
    const uint32_t last = (ea - kLocalBase + bytes - 1) / kPage;
    for (uint32_t i = (ea - kLocalBase) / kPage; i <= last; ++i) {
        Page& p = page_[i];
        if (p.frame == frame || (held_[i / 64] >> (i % 64) & 1)) continue;
        p.frame = frame;
        if (p.seen < p.needed()) ++p.seen;
        if (p.seen + 1 < p.needed()) continue;
        const GuestAddr at = kLocalBase + i * kPage;
        if (p.seen < p.needed()) {
            p.hash = hash_bytes(mem_->host(at), kPage);
            continue;
        }
        if (copies_ >= kCopiesPerFrame || p.read_until > done) continue;
        if (hash_bytes(mem_->host(at), kPage) != p.hash) {
            changed(p);
            continue;
        }
        // Read-only first: a write during the copy is noticed and drops it again.
        if (!rest_pages(at, kPage)) continue;
        std::memcpy(copy_ + size_t(i) * kPage, mem_->host(at), kPage);
        held_[i / 64] |= 1ull << (i % 64);
        ++held_count_;
        ++copies_;
    }
}

}  // namespace sly4::rsx
