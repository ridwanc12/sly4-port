#include "cpu/ppu_rt.h"
#include "cpu/ppu_hook.h"
#include "cpu/ppu_rt_trace.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <map>
#include <utility>
#include <vector>

#include "core/log.h"
#include "cpu/ppu_interpreter.h"

namespace sly4::rt {

namespace {

// Every generated table registered so far (the game's and each firmware module's),
// merged and sorted by address.
std::vector<FnEntry> g_functions;

// The same functions by address, for call_indirect: one array for each MiB that has code.
constexpr uint32_t kSegmentBits = 20;
using Segment = std::array<GenFn, (1u << kSegmentBits) / 4>;
Segment g_no_code{};
std::array<Segment*, 1u << (32 - kSegmentBits)> g_segments = [] {
    std::array<Segment*, 1u << (32 - kSegmentBits)> s;
    s.fill(&g_no_code);
    return s;
}();
GenFn& slot(uint32_t addr) { return (*g_segments[addr >> kSegmentBits])[(addr & ((1u << kSegmentBits) - 1)) >> 2]; }
void set_slot(uint32_t addr, GenFn fn) {
    Segment*& s = g_segments[addr >> kSegmentBits];
    if (s == &g_no_code) s = new Segment{};
    slot(addr) = fn;
}

constexpr uint64_t kCellEnosys = 0x80010003;

void fault(PPUContext& c, GuestMemory& m, const char* what) {
    if (hooks().fault) {
        hooks().fault(c, m, what);
        return;
    }
    SLY4_ERROR("PPU: %s at 0x%08X (LR 0x%08llX)", what, c.cia, static_cast<unsigned long long>(c.lr));
    std::abort();
}

}  // namespace

Hooks& hooks() {
    static Hooks h;
    return h;
}

// Adds a generated table (each generated module registers its own).
void set_function_table(const FnEntry* table, size_t count) {
    g_functions.insert(g_functions.end(), table, table + count);
    std::sort(g_functions.begin(), g_functions.end(), [](const FnEntry& a, const FnEntry& b) { return a.addr < b.addr; });
    for (size_t i = 0; i < count; ++i) set_slot(table[i].addr, table[i].fn);
}

const FnEntry* function_table(size_t& count) {
    count = g_functions.size();
    return g_functions.data();
}

GenFn find_function(uint32_t addr) {
    return addr & 3 ? nullptr : slot(addr);
}

static std::map<uint32_t, GenFn*>& direct_calls() {
    static std::map<uint32_t, GenFn*> all;
    return all;
}
void set_direct_call(uint32_t addr, GenFn* pointer) { direct_calls()[addr] = pointer; }
bool has_direct_call(uint32_t addr) { return direct_calls().contains(addr); }

GenFn replace_function(uint32_t addr, GenFn fn) {
    // The function table leads to the same pointer.
    if (const auto it = direct_calls().find(addr); it != direct_calls().end()) return std::exchange(*it->second, fn);
    for (FnEntry& e : g_functions)
        if (e.addr == addr) {
            set_slot(addr, fn);
            return std::exchange(e.fn, fn);
        }
    return nullptr;
}

static bool is_hle(uint32_t target) {
    const Hooks& h = hooks();
    return h.hle && target - h.hle_base < h.hle_size;
}

namespace {
LleTraceFn g_lle_trace = nullptr;
uint32_t g_lle_base = 0, g_lle_size = 0;
}  // namespace

void set_lle_trace(LleTraceFn fn, uint32_t base, uint32_t size) {
    g_lle_base = base;
    g_lle_size = size;
    g_lle_trace = fn;
}

void call_indirect(PPUContext& c, GuestMemory& m, uint32_t target) {
    if (g_lle_trace && target - g_lle_base < g_lle_size) g_lle_trace(c, target);
    if (GenFn fn = find_function(target)) {
        fn(c, m);
        return;
    }
    if (is_hle(target)) {
        hooks().hle(c, m, target);
        return;
    }
    interpret_until_return(c, m, target);
}

namespace {
std::atomic<uint64_t> g_interp_calls{0}, g_interp_steps{0};
}  // namespace

void interpreter_stats(uint64_t& calls, uint64_t& steps) {
    calls = g_interp_calls.load();
    steps = g_interp_steps.load();
}

static bool writes_fpscr(ppu::Op op) {
    using ppu::Op;
    return op == Op::mtfsf || op == Op::mtfsfi || op == Op::mtfsb0 || op == Op::mtfsb1 || op == Op::mcrfs;
}

void interpret_until_return(PPUContext& c, GuestMemory& m, uint32_t entry) {
    const uint32_t ret = uint32_t(c.lr) & ~3u;
    c.cia = entry;
    g_interp_calls.fetch_add(1, std::memory_order_relaxed);
    uint64_t steps = 0;
    struct Count {  // added once, on every way out
        uint64_t& n;
        ~Count() { g_interp_steps.fetch_add(n, std::memory_order_relaxed); }
    } count{steps};
    while (c.cia != ret) {
        if (is_hle(c.cia)) {  // reached by bctr/bctrl: run it and return to LR
            hooks().hle(c, m, c.cia);
            c.cia = uint32_t(c.lr) & ~3u;
            continue;
        }
        if (--c.budget < 0) {
            budget_exceeded(c, m);
            return;
        }
        ++steps;
        const uint32_t at = c.cia, fpscr = c.fpscr;
        const PpuStep step = ppu_step(c, m);
        if (hooks().plain_fpscr && c.fpscr != fpscr && !writes_fpscr(ppu::decode(m.read<uint32_t>(at)).op)) c.fpscr = fpscr;
        switch (step) {
            case PpuStep::Ok: break;
            case PpuStep::Syscall: syscall(c, m); break;
            case PpuStep::Trap: trap(c, m); return;
            case PpuStep::Halt:
            case PpuStep::Invalid: invalid(c, m); return;
        }
    }
}

void syscall(PPUContext& c, GuestMemory& m) {
    if (hooks().syscall) {
        hooks().syscall(c, m);
        return;
    }
    SLY4_WARN("syscall %llu is not implemented (0x%08X)", static_cast<unsigned long long>(c.gpr[11]), c.cia - 4);
    c.gpr[3] = kCellEnosys;
}

void trap(PPUContext& c, GuestMemory& m) { fault(c, m, "trap (tw/td)"); }
void invalid(PPUContext& c, GuestMemory& m) { fault(c, m, "invalid instruction"); }
void bad_jump(PPUContext& c, GuestMemory& m, uint32_t from, uint32_t target) {
    c.cia = from;
    c.ctr = target;
    fault(c, m, "target outside the jump table");
}
void lr_mismatch(PPUContext& c, GuestMemory& m, uint32_t at, uint32_t expected) {
    if (hooks().lr_mismatch) {
        hooks().lr_mismatch(c, m, at, expected);
        return;
    }
    SLY4_WARN("blr at 0x%08X returns to 0x%08X, expected 0x%08X", at, uint32_t(c.lr) & ~3u, expected);
}
void budget_exceeded(PPUContext& c, GuestMemory& m) { fault(c, m, "the budget of instructions is used up"); }

}  // namespace sly4::rt
