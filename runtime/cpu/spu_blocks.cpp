#include "cpu/spu_blocks.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

#include "core/log.h"
#include "cpu/spu_interpreter.h"

namespace sly4 {

namespace {

// Code is a multiple of 4 bytes. The library's memcmp is made for strings that differ early.
bool same_code(const uint8_t* a, const uint8_t* b, uint32_t size) {
    const auto at = [](const uint8_t* p) { return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)); };
    uint32_t i = 0;
    for (; i + 128 <= size; i += 128) {
        __m256i differ = _mm256_xor_si256(at(a + i), at(b + i));
        for (uint32_t k = 32; k < 128; k += 32) differ = _mm256_or_si256(differ, _mm256_xor_si256(at(a + i + k), at(b + i + k)));
        if (!_mm256_testz_si256(differ, differ)) return false;
    }
    for (; i + 32 <= size; i += 32)
        if (const __m256i differ = _mm256_xor_si256(at(a + i), at(b + i)); !_mm256_testz_si256(differ, differ)) return false;
    for (; i < size; i += 4) {
        uint32_t x, y;
        std::memcpy(&x, a + i, 4);
        std::memcpy(&y, b + i, 4);
        if (x != y) return false;
    }
    return true;
}

// ---------------------------------------------------------------- compiled blocks
// Entries by a hash of their first bytes: head[hash] is 1 + the index of the first entry, and
// next[i] chains the others.
struct BlockTable {
    static constexpr uint32_t kHeads = 1u << 17, kKeyBytes = 16;
    std::vector<SpuBlockEntry> entries;
    std::vector<uint32_t> next;
    std::unique_ptr<uint32_t[]> head = std::make_unique<uint32_t[]>(kHeads);

    static uint32_t hash(const uint8_t* code, uint32_t bytes) {
        uint64_t h = bytes;
        for (uint32_t i = 0; i < bytes; i += 4) {
            uint32_t w;
            std::memcpy(&w, code + i, 4);
            h = (h ^ w) * 0x9E3779B97F4A7C15ull;
            h ^= h >> 32;
        }
        return uint32_t(h) % kHeads;
    }
    void add(const SpuBlockEntry& e) {
        uint32_t& first = head[hash(e.code, std::min(e.size, kKeyBytes))];
        entries.push_back(e);
        next.push_back(first);
        first = uint32_t(entries.size());
    }
    // The entry with the code at `code`, of which `room` bytes can belong to a block.
    const SpuBlockEntry* find(const uint8_t* code, uint32_t room) const {
        for (uint32_t bytes = std::min(room, kKeyBytes) & ~3u; bytes; bytes -= 4)
            for (uint32_t i = head[hash(code, bytes)]; i; i = next[i - 1]) {
                const SpuBlockEntry& e = entries[i - 1];
                if (std::min(e.size, kKeyBytes) == bytes && e.size <= room && std::memcmp(code, e.code, e.size) == 0) return &e;
            }
        return nullptr;
    }
};
BlockTable g_blocks;
std::vector<SpuBlockEntry> g_natives;  // a handful, all longer than 8 bytes

const SpuBlockEntry* find_native(const uint8_t* code, uint32_t room) {
    if (room < 8) return nullptr;
    uint64_t first, now;
    std::memcpy(&now, code, 8);
    for (const SpuBlockEntry& e : g_natives) {
        std::memcpy(&first, e.code, 8);
        if (first == now && e.size <= room && std::memcmp(code, e.code, e.size) == 0) return &e;
    }
    return nullptr;
}

// ---------------------------------------------------------------- SPU cache
uint64_t fnv1a(const uint8_t* p, size_t n) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

std::atomic<bool> g_recording{false};
std::mutex g_cache_lock;
std::unordered_map<uint64_t, SpuCachedBlock> g_cache;  // key: hash of the code

void record(const uint8_t* ls, uint32_t pc) {
    thread_local std::unordered_set<uint64_t> seen;  // most entries repeat: no lock for them
    const uint32_t size = spu_block_size(ls, pc);
    const uint64_t key = fnv1a(ls + pc, size);
    if (!seen.insert(key).second) return;
    std::lock_guard<std::mutex> g(g_cache_lock);
    if (g_cache.count(key)) return;
    SpuCachedBlock& b = g_cache[key];
    b.pc = pc;
    b.code.assign(ls + pc, ls + pc + size);
}

constexpr char kMagic[8] = {'S', 'L', 'Y', '4', 'S', 'P', 'U', 'C'};

}  // namespace

uint32_t spu_block_size(const uint8_t* ls, uint32_t pc) {
    uint32_t n = 0;
    for (uint32_t a = pc; a < kSpuLsSize && n < kSpuMaxBlockWords; a += 4) {
        ++n;
        if (spu::ends_block(spu::decode(load_be<uint32_t>(ls + a)).op)) break;
    }
    return n * 4;
}

void spu_register_blocks(const SpuBlockEntry* table, size_t count) {
    for (size_t i = 0; i < count; ++i) g_blocks.add(table[i]);
}
void spu_register_native(const SpuBlockEntry& e) { g_natives.push_back(e); }

size_t spu_block_count() { return g_blocks.entries.size(); }

const SpuBlockEntry* spu_block_table(size_t& count) {
    count = g_blocks.entries.size();
    return g_blocks.entries.data();
}

// ---------------------------------------------------------------- code pages
constinit SpuCodePage spu_no_code;

// As ls_code_written, written out for general registers only: with a vector instruction in it the
// compiler ends the function with vzeroupper, which clears half of the caller's registers.
__attribute__((preserve_all, noinline, cold, target("general-regs-only"))) void spu_store_over_code(SPUContext& x,
                                                                                                    uint32_t a) {
    const uint32_t page = (a & kSpuLsMask) >> 12;
    ++x.ls_epoch[page];
    for (uint32_t i = 0; i < 4; ++i) reinterpret_cast<uint64_t*>(x.ls_code + page * 32)[i] = 0;
    x.code_page[page] = &spu_no_code;
    x.ls_loaded &= ~(1ull << page);
}

namespace {

constexpr size_t kMaxCodePages = 4096;  // 12 KiB each; the game has a few hundred
std::shared_mutex g_pages_lock;
std::unordered_multimap<uint64_t, std::unique_ptr<SpuCodePage>> g_pages;  // key: page_hash

uint64_t page_hash(const uint8_t* p) {
    uint64_t h = 1;
    for (uint32_t i = 0; i < 4096; i += 8) {
        uint64_t v;
        std::memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    }
    return h;
}

// Different pages nearly always differ in these words already.
uint64_t page_key(const uint8_t* p) {
    uint64_t h = 1;
    for (uint32_t i = 0; i < 4096; i += 520) {
        uint64_t v;
        std::memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    }
    return h;
}

SpuCodePage* page_with(const uint8_t* now) {
    const uint64_t key = page_hash(now);
    const auto find = [&]() -> SpuCodePage* {
        const auto [first, last] = g_pages.equal_range(key);
        for (auto it = first; it != last; ++it)
            if (std::memcmp(it->second->image, now, 4096) == 0) return it->second.get();
        return nullptr;
    };
    {
        std::shared_lock<std::shared_mutex> g(g_pages_lock);
        if (SpuCodePage* p = find()) return p;
        if (g_pages.size() >= kMaxCodePages) return nullptr;
    }
    std::lock_guard<std::shared_mutex> g(g_pages_lock);
    if (SpuCodePage* p = find()) return p;
    auto fresh = std::make_unique<SpuCodePage>();
    std::memcpy(fresh->image, now, 4096);
    return g_pages.emplace(key, std::move(fresh))->second.get();
}

// Looks up a page that a transfer filled.
void find_page(SPUContext& c, uint32_t page) {
    c.ls_loaded &= ~(1ull << page);
    const uint32_t epoch = __atomic_load_n(&c.ls_epoch[page], __ATOMIC_SEQ_CST);
    const uint8_t* now = c.ls + page * 4096;
    SpuCodePage*(&seen)[SPUContext::kSeenPages] = c.seen_pages[page];
    uint64_t(&keys)[SPUContext::kSeenPages] = c.seen_keys[page];
    const uint64_t key = page_key(now);
    uint32_t i = 0;
    while (i < SPUContext::kSeenPages - 1 && seen[i] && keys[i] != key) ++i;
    SpuCodePage* p = seen[i];
    if (!p || keys[i] != key || !same_code(p->image, now, 4096)) p = page_with(now);
    if (!p) return;
    for (; i; --i) {
        seen[i] = seen[i - 1];
        keys[i] = keys[i - 1];
    }
    seen[0] = p;
    keys[0] = key;
    __atomic_store_n(&c.code_page[page], p, __ATOMIC_SEQ_CST);
    // Another thread wrote it meanwhile (ls_written_outside).
    if (__atomic_load_n(&c.ls_epoch[page], __ATOMIC_SEQ_CST) != epoch)
        __atomic_store_n(&c.code_page[page], &spu_no_code, __ATOMIC_SEQ_CST);
}

SLY4_SPU_INLINE SpuBlockFn cached_block(const SPUContext& c) {
    const SPUContext::CachedBlock& b = c.block_cache[(c.pc >> 2) % SPUContext::kBlockCache];
    return b.pc == c.pc && c.ls_epoch[b.page0] == b.epoch0 && c.ls_epoch[b.page1] == b.epoch1 ? b.fn : nullptr;
}

// Puts a block in block_cache. Another thread may write local store meanwhile: compared again
// with the epochs in hand.
SpuBlockFn remember(SPUContext& c, const SpuBlockEntry& e) {
    const uint32_t page0 = c.pc >> 12, page1 = (c.pc + e.size - 1) >> 12;
    const uint32_t epoch0 = __atomic_load_n(&c.ls_epoch[page0], __ATOMIC_ACQUIRE);
    const uint32_t epoch1 = __atomic_load_n(&c.ls_epoch[page1], __ATOMIC_ACQUIRE);
    if (!same_code(c.ls + c.pc, e.code, e.size)) return nullptr;
    c.ls_has_code(c.pc, e.size);
    c.block_cache[(c.pc >> 2) % SPUContext::kBlockCache] = {c.pc, page0, page1, epoch0, epoch1, e.fn, &e};
    return e.fn;
}

}  // namespace

SpuBlockFn spu_find_translated(const SPUContext& c) {
    const SpuBlockEntry* e = g_blocks.find(c.ls + c.pc, kSpuLsSize - c.pc);
    return e ? e->fn : nullptr;
}

SpuBlockFn spu_find_block(SPUContext& c) {
    if (SpuBlockFn fn = cached_block(c)) return fn;
    const BlockTable& t = g_blocks;
    const uint32_t page = c.pc >> 12;
    if (const SpuBlockEntry* e = find_native(c.ls + c.pc, kSpuLsSize - c.pc))
        if (SpuBlockFn fn = remember(c, *e)) return fn;
    if (c.ls_loaded >> page & 1) find_page(c, page);
    if (SpuCodePage* p = c.code_page[page]; p != &spu_no_code) {
        if (SpuBlockFn fn = p->at(c.pc); fn != spu_dispatch) return fn;
        const uint32_t in = c.pc & 4095;
        if (const SpuBlockEntry* e = t.find(p->image + in, 4096 - in)) {
            __atomic_store_n(&p->fn[in / 4], e->fn, __ATOMIC_RELAXED);
            return e->fn;
        }
    }
    // The program that was here before often comes back: a comparison instead of a search.
    if (const SPUContext::CachedBlock& b = c.block_cache[(c.pc >> 2) % SPUContext::kBlockCache]; b.pc == c.pc && b.entry)
        if (SpuBlockFn fn = remember(c, *b.entry)) return fn;
    const SpuBlockEntry* e = t.find(c.ls + c.pc, kSpuLsSize - c.pc);
    return e ? remember(c, *e) : nullptr;
}

// Where blocks go when the next one is not in a code page: on to it if block_cache has it, or
// back to run_blocks.
SLY4_SPU_CC SpuStep spu_dispatch(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    if (n < x.run_limit && !x.interrupt_possible()) {
        if (SpuBlockFn fn = cached_block(x)) [[clang::musttail]] return fn(ls, x, n, at);
    }
    x.ran = n;
    return SpuStep::Branch;
}

namespace {

std::atomic<uint32_t> g_ls_watch{~0u};
std::atomic<int> g_ls_watch_logged{0};

// --spu-ls-watch: the block that changed the watched word, with the registers it started
// with (arguments, saved registers) and where it left.
void ls_watch_report(const SPUContext& c, uint32_t lsa, uint32_t old, uint32_t now, uint32_t pc,
                     const SpuReg (&entry)[128]) {
    if (g_ls_watch_logged.fetch_add(1) >= 200) return;
    std::string s;
    char buf[64];
    for (int r = 0; r < 128; ++r) {
        const uint32_t v = entry[r].pref();
        if (r >= 10 && r < 75 && v == 0) continue;  // the volatile ones only when set
        std::snprintf(buf, sizeof(buf), " $%d=%08X", r, v);
        s += buf;
    }
    std::fprintf(stderr,
                 "[spu-ls-watch] LS %p (SPURS taskset 0x%08X): [0x%05X] %08X -> %08X in block 0x%05X, which left at 0x%05X "
                 "($0 %08X $3 %08X)\n  registers at the entry:%s\n",
                 static_cast<const void*>(c.ls), c.ls_u32(0x27BC), lsa, old, now, pc, c.pc,
                 c.gpr[0].pref(), c.gpr[3].pref(), s.c_str());
}

template <bool kWatch>
SpuStep run_blocks(SPUContext& c, uint64_t max_steps, uint64_t& executed) {
    spusem::SpuFloatMode fp;
    uint64_t n = 0;
    const bool rec = g_recording.load(std::memory_order_relaxed);
    const uint32_t watch = kWatch ? g_ls_watch.load(std::memory_order_relaxed) : 0;
    c.run_limit = kWatch ? 0 : max_steps;
    while (n < max_steps) {
        SpuStep st;
        spu_check_interrupt(c);
        uint32_t watch_pc = 0, watch_old = 0;
        SpuReg entry[kWatch ? 128 : 1];
        if constexpr (kWatch) {
            watch_pc = c.pc;
            watch_old = c.ls_u32(watch);
            std::memcpy(entry, c.gpr, sizeof(entry));
        }
        SpuBlockFn fn = c.code_page[c.pc >> 12]->at(c.pc);
        if (fn == spu_dispatch) fn = spu_find_block(c);
        if (fn) {
            st = fn(c.ls, c, n, c.pc);
            n = c.ran;
        } else {
            if (rec) record(c.ls, c.pc);
            // Interpret up to the first instruction that leaves the straight line.
            do {
                st = spu_step(c);
                if (st == SpuStep::Ok || st == SpuStep::Branch || st == SpuStep::Stop || st == SpuStep::Halt) ++n;
            } while (st == SpuStep::Ok);
        }
        if constexpr (kWatch) {
            if (const uint32_t now = c.ls_u32(watch); now != watch_old)
                ls_watch_report(c, watch, watch_old, now, watch_pc, entry);
        }
        if (st != SpuStep::Ok && st != SpuStep::Branch) {
            executed += n;
            return st;
        }
    }
    executed += n;
    return SpuStep::Ok;
}

}  // namespace

void spu_ls_watch(uint32_t lsa) { g_ls_watch = lsa & kSpuLsMask & ~3u; }

SpuStep spu_run_blocks(SPUContext& c, uint64_t max_steps, uint64_t& executed) {
    if (g_ls_watch.load(std::memory_order_relaxed) != ~0u) [[unlikely]]
        return run_blocks<true>(c, max_steps, executed);
    return run_blocks<false>(c, max_steps, executed);
}

// ---------------------------------------------------------------- SPU cache file
// "SLY4SPUC", then per block: u32 pc, u32 size, size bytes of code (little-endian
// header fields; the code as in local store).
void spu_cache_enable(bool on) { g_recording = on; }

size_t spu_cache_size() {
    std::lock_guard<std::mutex> g(g_cache_lock);
    return g_cache.size();
}

bool spu_cache_read(const std::string& path, std::vector<SpuCachedBlock>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return true;
    char magic[8];
    bool ok = std::fread(magic, 1, 8, f) == 8 && std::memcmp(magic, kMagic, 8) == 0;
    uint32_t head[2];
    while (ok && std::fread(head, 4, 2, f) == 2) {
        if (head[0] >= kSpuLsSize || head[1] == 0 || head[1] > kSpuMaxBlockWords * 4 || head[0] + head[1] > kSpuLsSize) {
            ok = false;
            break;
        }
        SpuCachedBlock b;
        b.pc = head[0];
        b.code.resize(head[1]);
        ok = std::fread(b.code.data(), 1, head[1], f) == head[1];
        if (ok) out.push_back(std::move(b));
    }
    std::fclose(f);
    if (!ok) SLY4_ERROR("SPU cache %s: invalid file", path.c_str());
    return ok;
}

bool spu_cache_save(const std::string& path) {
    std::vector<SpuCachedBlock> old;
    spu_cache_read(path, old);
    std::lock_guard<std::mutex> g(g_cache_lock);
    for (SpuCachedBlock& b : old) {
        const uint64_t key = fnv1a(b.code.data(), b.code.size());
        if (!g_cache.count(key)) g_cache[key] = std::move(b);
    }
    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    std::fwrite(kMagic, 1, 8, f);
    for (const auto& [key, b] : g_cache) {
        const uint32_t head[2] = {b.pc, uint32_t(b.code.size())};
        std::fwrite(head, 4, 2, f);
        std::fwrite(b.code.data(), 1, b.code.size(), f);
    }
    const bool ok = std::fclose(f) == 0;
    std::remove(path.c_str());
    return ok && std::rename(tmp.c_str(), path.c_str()) == 0;
}

}  // namespace sly4
