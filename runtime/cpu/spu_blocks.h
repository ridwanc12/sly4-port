// Recompiled SPU code (docs/SPU.md).
//
// SPU programs are not fixed: the SPURS kernel, its tasks and jobs are copied into local
// store by DMA at run time, often at the same addresses. So compiled code is kept per
// block, and a block runs only when the local store holds exactly the code it was
// generated from, at whatever address. A block is the straight run of words from an entry address up to and
// including the first one after which execution never goes on (unconditional branch,
// stop, a word that is not an instruction); conditional branches inside it leave it
// only when taken.
//
// The blocks come from the SPU cache: while the interpreter runs, the code of every
// block it enters can be recorded, and "sly4_recomp spu-emit" turns the cache (and SPU
// ELFs given to it) into C++.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "cpu/spu_narrow.h"

namespace sly4 {

// A block (SpuBlockFn, spu_context.h) runs from x.pc with `n` instructions run before it. After
// its last one it jumps to the next block, or leaves the count in x.ran and returns as the
// interpreter would.

// The block at x.pc, if blocks may go on from here without the dispatcher.
SLY4_SPU_INLINE SpuBlockFn spu_next(const SPUContext& x, uint64_t n) {
    if (n >= x.run_limit || x.interrupt_possible()) [[unlikely]] return spu_dispatch;
    return x.code_page[x.pc >> 12]->at(x.pc);
}
// An instruction that stopped the run after `before` instructions of the block; counts as
// spu_run does (not the one that waits).
SLY4_SPU_INLINE SpuStep spu_block_stop(SPUContext& x, SpuStep st, uint64_t n, uint64_t before) {
    x.ran = n + before + (st != SpuStep::Wait && st != SpuStep::Invalid ? 1 : 0);
    return st;
}
// The way out of a generated block after its instruction number `before`.
#define SLY4_SPU_LEAVE(st, before)                                       \
    do {                                                                 \
        if ((st) != SpuStep::Branch) return spu_block_stop(x, st, n, before); \
        n += (before) + 1;                                               \
        [[clang::musttail]] return spu_next(x, n)(ls, x, n, x.pc);       \
    } while (0)

// For generated blocks with a loop inside: another turn without going back to the
// dispatcher, while the code is unchanged, no interrupt is due and not too often in a row.
class SpuBlockGuard {
public:
    SLY4_SPU_INLINE SpuBlockGuard(const SPUContext& c, uint32_t page0, uint32_t page1)
        : page0_(page0), page1_(page1), epoch0_(c.ls_epoch[page0]), epoch1_(c.ls_epoch[page1]) {}
    SLY4_SPU_INLINE bool again(const SPUContext& c) {
        return --turns_ && !c.interrupt_possible() && c.ls_epoch[page0_] == epoch0_ && c.ls_epoch[page1_] == epoch1_;
    }

private:
    uint32_t page0_, page1_, epoch0_, epoch1_, turns_ = 1000;
};

// What a compiled block works on: the context, with the registers the block names in local
// copies that the compiler keeps in host registers. Every way out of the block writes back
// the ones that may have changed; until then those of the context are old.
struct SpuBlockState {
    SPUContext& ctx;
    uint8_t* const __restrict ls;
    SpuReg gpr[128];
    uint32_t &pc, &srr0, &stop_code, &event_stat, &event_mask;
    uint32_t (&fpscr)[4];
    bool& irq;

    SLY4_SPU_INLINE SpuBlockState(SPUContext& c, uint8_t* local_store)
        : ctx(c), ls(local_store), pc(c.pc), srr0(c.srr0), stop_code(c.stop_code), event_stat(c.event_stat),
          event_mask(c.event_mask), fpscr(c.fpscr), irq(c.irq) {}
    template <int... R>
    SLY4_SPU_INLINE void load() { ((gpr[R] = ctx.gpr[R]), ...); }
    template <int... R>
    SLY4_SPU_INLINE void save() const { ((ctx.gpr[R] = gpr[R]), ...); }
    // Only the first word, where nothing needs the others (recomp/emit/spu_flow.h).
    template <int... R>
    SLY4_SPU_INLINE void load_first() { (spusem::set_word<0>(gpr[R], ctx.gpr[R].pref()), ...); }
    template <int... R>
    SLY4_SPU_INLINE void save_first() const {
#ifdef SLY4_GEN_POISON
        dead<R...>();
#endif
        ((ctx.gpr[R].u32(0) = gpr[R].pref()), ...);
    }
    // Changed, but nothing reads them after the block (recomp/emit/spu_flow.h).
    template <int... R>
    SLY4_SPU_INLINE void dead() const {
#ifdef SLY4_GEN_POISON
        ((ctx.gpr[R].d[0] = ctx.gpr[R].d[1] = 0x7FDEAD017FDEAD01ull), ...);
#endif
    }

    SLY4_SPU_INLINE void read_quad(uint32_t a, SpuReg& r) const { ls_read_quad(ls, a, r); }
    SLY4_SPU_INLINE void write_quad(uint32_t a, const SpuReg& r) {
        ctx.store_over_code(a);
        ls_write_quad(ls, a, r);
    }
    SLY4_SPU_INLINE SPUContext& context() { return ctx; }
    // __restrict says that only the block uses the local store, but copies and other threads do too. Here
    // the compiler finishes all stores and forgets what it has loaded.
    SLY4_SPU_INLINE void share_ls() const { asm volatile("" : : "r"(ls) : "memory"); }
};

struct SpuBlockEntry {
    uint32_t size;        // bytes of code; the function may hand its last part to another block
    const uint8_t* code;  // as it sits in local store (big-endian words)
    SpuBlockFn fn;
};

constexpr uint32_t kSpuMaxBlockWords = 1024;

// Size in bytes of the block that starts at `pc` in this local store.
uint32_t spu_block_size(const uint8_t* ls, uint32_t pc);

// Compiled blocks (generated/spu); registered before any SPU runs.
void spu_register_blocks(const SpuBlockEntry* table, size_t count);
// Code that goes before the compiled blocks (spu_native.h). It may cross into a second page.
void spu_register_native(const SpuBlockEntry& e);
size_t spu_block_count();
const SpuBlockEntry* spu_block_table(size_t& count);
// The compiled block for c.pc whose code matches the local store, or nullptr. Remembers it, so
// that the next time blocks find it by themselves.
SpuBlockFn spu_find_block(SPUContext& c);
// The same without native code, and without remembering it.
SpuBlockFn spu_find_translated(const SPUContext& c);

// Same contract as spu_run, with compiled blocks where they exist (and the interpreter
// elsewhere). With the SPU cache on, interpreted blocks are recorded.
SpuStep spu_run_blocks(SPUContext& c, uint64_t max_steps, uint64_t& executed);

// Diagnostic (--spu-ls-watch): logs every block, on any SPU, after which this local store
// word changed. Slows all SPUs down; set before they start.
void spu_ls_watch(uint32_t lsa);

// ---------------------------------------------------------------- SPU cache
struct SpuCachedBlock {
    uint32_t pc = 0;  // where it was first seen
    std::vector<uint8_t> code;
};

void spu_cache_enable(bool on);
size_t spu_cache_size();
// Reads a cache file (missing file: empty, true).
bool spu_cache_read(const std::string& path, std::vector<SpuCachedBlock>& out);
// Writes what was recorded, together with what the file already had.
bool spu_cache_save(const std::string& path);

}  // namespace sly4
