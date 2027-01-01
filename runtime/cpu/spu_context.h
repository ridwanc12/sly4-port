// Architectural state of one SPU: 128 registers of 128 bits, the 256 KiB local store,
// the PC and the MFC (DMA) channel state.
//
// Registers use the same layout as the PPU's VMX registers (Vec128): guest bytes fully
// reversed, so guest word k of a register is host little-endian lane 3 - k. The
// "preferred slot" (word 0, where scalars and addresses live) is lane 3.
#pragma once

#include <cstdint>
#include <cstring>
#include <memory>

#include <immintrin.h>

#include "memory/guest_memory.h"

namespace sly4 {

struct SpuReg {
    union {
        uint8_t b[16];
        uint16_t h[8];
        uint32_t w[4];
        uint64_t d[2];
        float f[4];
        double df[2];
    };
    // Guest element order (element 0 is the most significant / lowest address).
    uint8_t& u8(int i) { return b[15 - i]; }
    uint16_t& u16(int i) { return h[7 - i]; }
    uint32_t& u32(int i) { return w[3 - i]; }
    uint64_t& u64(int i) { return d[1 - i]; }
    float& f32(int i) { return f[3 - i]; }
    double& f64(int i) { return df[1 - i]; }
    uint8_t u8(int i) const { return b[15 - i]; }
    uint16_t u16(int i) const { return h[7 - i]; }
    uint32_t u32(int i) const { return w[3 - i]; }
    uint64_t u64(int i) const { return d[1 - i]; }
    float f32(int i) const { return f[3 - i]; }
    double f64(int i) const { return df[1 - i]; }
    uint32_t pref() const { return w[3]; }  // preferred word slot
};
static_assert(sizeof(SpuReg) == 16);

constexpr uint32_t kSpuLsSize = 0x40000;
constexpr uint32_t kSpuLsMask = kSpuLsSize - 1;  // local store limit (LSLR)

// Quadwords of a local store. The register keeps the bytes reversed: one pshufb (two 64-bit
// byte swaps without SSSE3).
inline void ls_read_quad(const uint8_t* ls, uint32_t a, SpuReg& r) {
    const uint8_t* p = ls + (a & kSpuLsMask & ~0xFu);
#ifdef __SSSE3__
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    const __m128i reverse = _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(r.b), _mm_shuffle_epi8(v, reverse));
#else
    uint64_t hi, lo;
    std::memcpy(&hi, p, 8);
    std::memcpy(&lo, p + 8, 8);
    r.d[1] = __builtin_bswap64(hi);
    r.d[0] = __builtin_bswap64(lo);
#endif
}
inline void ls_write_quad(uint8_t* ls, uint32_t a, const SpuReg& r) {
    SpuReg swapped;
    ls_read_quad(r.b, 0, swapped);
    std::memcpy(ls + (a & kSpuLsMask & ~0xFu), swapped.b, 16);
}

// MFC command queue parameters as written through channels 16-21.
struct SpuMfcParams {
    uint32_t lsa = 0, eah = 0, eal = 0, size = 0, tag = 0;
};

struct SpuIo;  // spu_channels.h

// Compiled blocks (spu_blocks.h). A block does not return to its caller: it jumps to the next
// one, with a calling convention in which nobody saves registers for anybody. `at` is where it
// sits in local store: the game loads the same job at many addresses.
enum class SpuStep : uint8_t;
struct SPUContext;
#define SLY4_SPU_CC __attribute__((preserve_none))
using SpuBlockFn = SpuStep(SLY4_SPU_CC*)(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at);
SLY4_SPU_CC SpuStep spu_dispatch(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at);

// A 4 KiB page of local store with code, known by its contents: the block that starts at each
// word, or spu_dispatch. Shared by the SPUs; entries only ever go from spu_dispatch to a block.
struct SpuCodePage {
    SpuBlockFn fn[1024];
    uint8_t image[4096];

    constexpr SpuCodePage() : fn{}, image{} {
        for (SpuBlockFn& f : fn) f = spu_dispatch;
    }
    SpuBlockFn at(uint32_t pc) const { return __atomic_load_n(&fn[(pc >> 2) & 1023], __ATOMIC_RELAXED); }
};
extern SpuCodePage spu_no_code;
// A store to a line marked in ls_code. Rare, so it saves every register it uses and the blocks
// keep theirs.
__attribute__((preserve_all, noinline, cold)) void spu_store_over_code(SPUContext& x, uint32_t a);

struct SPUContext {
    SpuReg gpr[128] = {};
    uint32_t pc = 0;
    uint32_t srr0 = 0;
    uint32_t stop_code = 0;  // signal of the last stop/stopd

    GuestMemory* mem = nullptr;  // main memory, for DMA
    SpuIo* io = nullptr;         // mailboxes, signals, events (thread group / SPURS)
    uint32_t fpscr[4] = {};  // SPU FPSCR (exception flags), read/written whole by fscrrd/fscrwr
    uint8_t* ls = nullptr;   // 256 KiB, guest byte order (big-endian)

    // MFC.
    SpuMfcParams mfc;
    uint32_t tag_mask = 0;
    uint32_t tag_update = 0;
    uint32_t atomic_stat = 0;   // MFC_RdAtomicStat
    bool reserved = false;      // getllar reservation (128-byte line)
    uint32_t reserve_ea = 0;
    uint8_t reserve_data[128] = {};
    uint32_t llr_lost = 0;  // set (atomically) by another writer of the reserved line
    // The line of the last getllar. Everyone who writes looks at it, so it is alone in its cache
    // line and stays as it is when the reservation ends.
    alignas(64) uint32_t reserve_line = ~0u;

    // Events and decrementer (the SPU thread / SPURS layer supplies the rest).
    alignas(64) uint32_t event_mask = 0;
    uint32_t event_stat = 0;
    uint32_t decrementer = 0;
    bool dec_armed = false;  // the decrementer event fires when it next goes negative
    // Interrupts (bie/bid, iret): with them on, a pending event in the mask makes the SPU
    // branch to 0 with the next PC in SRR0 and interrupts off.
    bool irq = false;

    // DMA lists stopped by an element with the stall-and-notify flag, by tag: they go on
    // when the SPU acknowledges (MFC_WrListStallAck).
    struct StalledList {
        bool active = false, put = false;
        uint32_t lsa = 0;   // local store address of the next element's data
        uint32_t list = 0;  // local store address of the next element
        uint32_t left = 0;  // bytes of list still to go
    };
    StalledList stalled[32];
    uint32_t list_stall_stat = 0;  // MFC_RdListStallStat

    // Compiled blocks run only when local store holds the code they came from. Comparing it on
    // every entry cost ~10% of a busy SPU, so what was compared is remembered in two ways:
    // - A 4 KiB page that a transfer filled is looked up by its whole contents. code_page then
    //   leads from an address in it to the block, and a program that comes back costs one
    //   comparison per page.
    // - Elsewhere (SPURS keeps its data next to its code) block_cache holds single blocks, each
    //   trusted until an epoch of its pages moves.
    // A write to a 128-byte line marked in ls_code ends both for its page.
    static constexpr uint32_t kLsPages = kSpuLsSize / 4096;
    SpuCodePage* code_page[kLsPages];  // never null: spu_no_code where nothing is known
    alignas(32) uint8_t ls_code[kSpuLsSize / 128] = {};
    uint32_t ls_epoch[kLsPages] = {};
    uint64_t ls_loaded = 0;  // pages a transfer filled, not looked up yet
    uint64_t run_limit = 0;  // blocks go straight on to the next one below this many instructions
    uint64_t ran = 0;        // instructions run so far, when blocks go back to the dispatcher
    struct CachedBlock {
        uint32_t pc = ~0u;
        uint32_t page0 = 0, page1 = 0, epoch0 = 0, epoch1 = 0;
        SpuBlockFn fn = nullptr;
        const struct SpuBlockEntry* entry = nullptr;
    };
    static constexpr uint32_t kBlockCache = 4096;
    CachedBlock block_cache[kBlockCache];
    static constexpr uint32_t kSeenPages = 4;
    SpuCodePage* seen_pages[kLsPages][kSeenPages] = {};  // the last ones at each place
    uint64_t seen_keys[kLsPages][kSeenPages] = {};       // and a few words of each, mixed

    SPUContext() {
        for (SpuCodePage*& p : code_page) p = &spu_no_code;
    }

    void ls_code_written(uint32_t page) {
        ++ls_epoch[page];
        std::memset(ls_code + page * 32, 0, 32);
        code_page[page] = &spu_no_code;
        ls_loaded &= ~(1ull << page);
    }
    void ls_has_code(uint32_t lsa, uint32_t size) {
        for (uint32_t line = lsa >> 7; line <= (lsa + size - 1) >> 7; ++line) ls_code[line] = 1;
    }
    // Written by a transfer.
    void ls_written(uint32_t lsa, uint32_t size) {
        for (uint32_t a = lsa & kSpuLsMask; size;) {
            const uint32_t page = a >> 12, in = a & 4095, n = size < 4096 - in ? size : 4096 - in;
            uint8_t code = 0;
            for (uint32_t line = a >> 7; line <= (a + n - 1) >> 7; ++line) code |= ls_code[line];
            if (code) ls_code_written(page);
            if (n == 4096) {
                ls_loaded |= 1ull << page;
                std::memset(ls_code + page * 32, 1, 32);
            }
            a = (a + n) & kSpuLsMask;
            size -= n;
        }
    }
    // Written by another thread, which must not touch what this one keeps for itself.
    void ls_written_outside(uint32_t lsa, uint32_t size) {
        for (uint32_t page = lsa >> 12; page <= (lsa + size - 1) >> 12 && page < kLsPages; ++page) {
            __atomic_fetch_add(&ls_epoch[page], 1, __ATOMIC_SEQ_CST);
            __atomic_store_n(&code_page[page], &spu_no_code, __ATOMIC_SEQ_CST);
        }
    }
    // Local store changed by means that do not say where (tests, loaders): forget everything.
    void ls_rewritten() {
        for (uint32_t p = 0; p < kLsPages; ++p) ls_code_written(p);
    }

    uint32_t ls_u32(uint32_t a) const { return load_be<uint32_t>(ls + (a & kSpuLsMask)); }
    void read_quad(uint32_t a, SpuReg& r) const { ls_read_quad(ls, a, r); }
    void write_quad(uint32_t a, const SpuReg& r) {
        store_over_code(a);
        ls_write_quad(ls, a, r);
    }
    void store_over_code(uint32_t a) {
        if (ls_code[(a & kSpuLsMask) >> 7]) [[unlikely]] spu_store_over_code(*this, a);
    }
    SPUContext& context() { return *this; }
    void share_ls() const {}  // for SpuBlockState
    // Must the events be looked at before the next block? The list stall event (0x2) comes from
    // this SPU's own transfers. Every other one can come from outside or from the clock.
    bool interrupt_possible() const { return irq && ((event_mask & ~0x2u) || (event_stat & event_mask)); }
};

// Local store with the alignment SIMD loads like (one per SPU).
struct SpuLocalStore {
    alignas(128) uint8_t data[0x40000];
};

}  // namespace sly4
