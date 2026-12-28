#include "cpu/spu_native.h"

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>

#include "core/log.h"
#include "cpu/spu_blocks.h"
#include "cpu/spu_interpreter.h"

namespace sly4 {

namespace {

enum class Mode { On, Off, Check, Capture } g_mode = Mode::On;
uint32_t g_every = 1;
std::string g_dir;

struct Counters {
    std::atomic<uint64_t> calls{0}, compared{0}, different{0}, captured{0};
};
std::vector<Counters> g_counters;
std::atomic<uint64_t> g_declined{0};
thread_local bool t_declined = false;
std::mutex g_report_lock;

const SpuNative* region_at(const uint8_t* code) {
    for (const SpuNative& n : spu_natives())
        if (spu_code_hash(code, n.size) == n.hash) return &n;
    return nullptr;
}

bool save_state(const std::string& path, const uint8_t* ls, const SpuReg (&gpr)[128], uint32_t at) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fwrite(&at, 4, 1, f);
    std::fwrite(gpr, sizeof(gpr), 1, f);
    std::fwrite(ls, kSpuLsSize, 1, f);
    return std::fclose(f) == 0;
}

// Stands in for the loops in the modes that look at them.
SLY4_SPU_CC SpuStep watched(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    const SpuNative* r = region_at(ls + at);
    if (!r) [[clang::musttail]] return spu_native_decline(ls, x, n, at);
    Counters& c = g_counters[size_t(r - spu_natives().data())];
    const uint64_t call = c.calls.fetch_add(1);
    if (g_mode == Mode::Capture) {
        constexpr uint64_t kKept = 48;
        // Early ones close together, later ones far apart.
        const uint64_t k = c.captured.load();
        if (k < kKept && call >= k * k * 40) {
            c.captured.store(k + 1);
            save_state(g_dir + "/" + r->name + "_" + std::to_string(k) + ".bin", ls, x.gpr, at);
        }
        [[clang::musttail]] return spu_native_decline(ls, x, n, at);
    }
    if (call % g_every) [[clang::musttail]] return r->fn(ls, x, n, at);
    const uint64_t limit = x.run_limit;
    x.run_limit = 0;
    static thread_local SpuNativeState before;
    if (!g_dir.empty()) {
        before.ls.assign(ls, ls + kSpuLsSize);
        std::memcpy(before.gpr, x.gpr, sizeof(before.gpr));
    }
    const std::string what = spu_native_compare(*r, x);
    x.run_limit = limit;
    if (what != "declined") c.compared.fetch_add(1);
    if (!what.empty() && what != "declined") {
        std::lock_guard<std::mutex> g(g_report_lock);
        const uint64_t k = c.different.fetch_add(1);
        if (k < 5) SLY4_ERROR("SPU loop %s differs: %s", r->name, what.c_str());
        if (k < 5 && !g_dir.empty()) save_state(g_dir + "/" + r->name + "_" + std::to_string(k) + ".bin", before.ls.data(), before.gpr, at);
    }
    x.ran = n + 100;
    return SpuStep::Branch;
}

}  // namespace

uint64_t spu_code_hash(const uint8_t* code, uint32_t size) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < size; ++i) h = (h ^ code[i]) * 0x100000001B3ull;
    return h;
}

bool spu_native_mode(const std::string& mode) {
    if (mode == "on") g_mode = Mode::On;
    else if (mode == "off") g_mode = Mode::Off;
    else if (mode.starts_with("check")) {
        g_mode = Mode::Check;
        g_every = mode.size() > 6 ? std::max(1, std::atoi(mode.c_str() + 6)) : 1;
        if (const size_t dir = mode.find(',', 6); dir != std::string::npos) {
            g_dir = mode.substr(dir + 1);
            std::error_code ec;
            std::filesystem::create_directories(g_dir, ec);
        }
    } else if (mode.starts_with("capture,")) {
        g_mode = Mode::Capture;
        g_dir = mode.substr(8);
        std::error_code ec;
        std::filesystem::create_directories(g_dir, ec);
    } else return false;
    return true;
}

bool spu_native_add(const SpuNative& n, const uint8_t* code) {
    if (spu_code_hash(code, n.size) != n.hash) return false;
    spu_register_native({n.size, code, g_mode == Mode::On ? n.fn : watched});
    return true;
}

void spu_native_start(const GuestMemory& mem) {
    if (g_mode == Mode::Off) return;
    g_counters = std::vector<Counters>(spu_natives().size());
    size_t found = 0;
    for (const SpuNative& n : spu_natives()) {
        if (!mem.is_committed(n.ea, n.size)) continue;
        // A copy: the game may use the memory for something else later.
        auto* code = new uint8_t[n.size];
        std::memcpy(code, mem.host(n.ea), n.size);
        found += spu_native_add(n, code);
    }
    SLY4_INFO("SPU: %zu of %zu loops written for the host found in the game", found, spu_natives().size());
}

void spu_native_summary() {
    if (const uint64_t d = g_declined.load(); d && g_mode != Mode::Capture)
        SLY4_INFO("SPU: loops left to the translated code %" PRIu64 " times", d);
    if (g_mode != Mode::Check && g_mode != Mode::Capture) return;
    for (size_t i = 0; i < g_counters.size(); ++i)
        SLY4_INFO("SPU loop %s: %" PRIu64 " calls, %" PRIu64 " compared, %" PRIu64 " different, %" PRIu64 " captured",
                  spu_natives()[i].name, g_counters[i].calls.load(), g_counters[i].compared.load(),
                  g_counters[i].different.load(), g_counters[i].captured.load());
}

SLY4_SPU_CC SpuStep spu_native_decline(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    t_declined = true;
    g_declined.fetch_add(1, std::memory_order_relaxed);
    if (SpuBlockFn fn = spu_find_translated(x)) [[clang::musttail]] return fn(ls, x, n, at);
    SpuStep st;
    do {
        st = spu_step(x);
        if (st == SpuStep::Ok || st == SpuStep::Branch || st == SpuStep::Stop || st == SpuStep::Halt) ++n;
    } while (st == SpuStep::Ok);
    x.ran = n;
    return st;
}
SLY4_SPU_CC SpuStep spu_native_return(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t) {
    x.pc = x.gpr[0].pref() & kSpuLsMask & ~3u;
    ++n;
    [[clang::musttail]] return spu_next(x, n)(ls, x, n, x.pc);
}
bool spu_native_declined() { return std::exchange(t_declined, false); }

bool spu_native_read(const std::string& path, SpuNativeState& s) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    s.ls.resize(kSpuLsSize);
    const bool ok = std::fread(&s.at, 4, 1, f) == 1 && std::fread(s.gpr, sizeof(s.gpr), 1, f) == 1 &&
                    std::fread(s.ls.data(), kSpuLsSize, 1, f) == 1;
    std::fclose(f);
    return ok;
}

std::string spu_native_compare(const SpuNative& n, SPUContext& x) {
    struct Reference {
        SpuLocalStore ls;
        SPUContext c;
    };
    static thread_local std::unique_ptr<Reference> ref = std::make_unique<Reference>();
    const uint32_t at = x.pc;
    std::memcpy(ref->ls.data, x.ls, kSpuLsSize);
    std::memcpy(ref->c.gpr, x.gpr, sizeof(x.gpr));
    ref->c.ls = ref->ls.data;
    ref->c.pc = at;
    spu_native_declined();
    n.fn(x.ls, x, 0, at);
    if (spu_native_declined()) return "declined";
    for (uint64_t steps = 0;; ++steps) {
        const SpuStep st = spu_step(ref->c);
        if ((st != SpuStep::Ok && st != SpuStep::Branch) || steps > 20'000'000) return "the interpreter did not get there";
        if (ref->c.pc == x.pc) break;
    }
    char text[200];
    if (std::memcmp(ref->ls.data, x.ls, kSpuLsSize) != 0) {
        uint32_t first = 0, count = 0;
        for (uint32_t a = 0; a < kSpuLsSize; a += 4)
            if (std::memcmp(ref->ls.data + a, x.ls + a, 4) != 0 && !count++) first = a;
        std::snprintf(text, sizeof(text), "local store at 0x%05X is %08X, should be %08X (%u words differ)", first,
                      x.ls_u32(first), ref->c.ls_u32(first), count);
        return text;
    }
    for (uint8_t r : n.results)
        if (std::memcmp(&ref->c.gpr[r], &x.gpr[r], 16) != 0) {
            std::snprintf(text, sizeof(text), "$%d is %08X, should be %08X", r, x.gpr[r].pref(), ref->c.gpr[r].pref());
            return text;
        }
    return "";
}

}  // namespace sly4
