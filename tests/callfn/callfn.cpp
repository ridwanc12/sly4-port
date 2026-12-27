// callfn ELF IN OUT [COVERAGE]: calls one function of the original in the interpreter, many times, and stores the memory
// that it leaves. Each call starts with the program as loaded and zeroed scratch memory at 0x50000000 (16 MiB).
// IN (host byte order): u32 function, regions, calls, watched; u64 r3..r10; f64 f1..f8; regions * {u32 address, size}; then per call the
// bytes of all regions as the guest sees them, and u64 r3..r10, f64 f1..f8 if bit 31 of `watched` is set.
// SLY4_CALL_SNAPSHOT=FILE: start each call with the memory of a running game (player_trace.cpp writes it) and its r1, r2
// and r13. Then the value of `watched` + 1 (bits 0 to 30) says how many calls go on with the memory of the call before.
// sly4_callfn_gen is the same with the compiled code of the game in place of the interpreter (no coverage, watches or stop).
// OUT: per call u64 r3 (all ones: it left the known code), f64 f1, u32 instructions, then the bytes of all regions.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "cpu/ppu_interpreter.h"
#include "loader/elf_loader.h"
#ifdef CALLFN_COMPILED
#include "cpu/ppu_rt.h"
#include "functions.h"
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

using namespace sly4;

namespace {

// the pages of a snapshot are read only; the first write to one keeps its bytes, to put them back after the call
uint8_t* g_base = nullptr;
std::map<uint32_t, std::vector<uint8_t>> g_changed;
const PPUContext* g_context = nullptr;
LONG stopped_by(uint64_t at) {
    if (g_context) std::printf("no memory at %08llx: instruction %08x, called from %08x, callers", static_cast<unsigned long long>(at), g_context->cia, uint32_t(g_context->lr));
    // each frame starts with the address of the one before it, which keeps its return address at +16
    if (g_context)
        for (uint32_t frame = uint32_t(g_context->gpr[1]), n = 0; frame && n < 24; ++n) {
            const auto word = [](uint32_t a) { return _byteswap_ulong(*reinterpret_cast<const uint32_t*>(g_base + a)); };
            MEMORY_BASIC_INFORMATION info;
            if (!VirtualQuery(g_base + frame, &info, sizeof info) || info.State != MEM_COMMIT) break;
            const uint32_t before = word(frame + 4);
            if (before <= frame) break;
            std::printf(" %08x", word(before + 20)), frame = before;
        }
    std::puts(""), std::fflush(stdout);
    return EXCEPTION_CONTINUE_SEARCH;
}
LONG CALLBACK on_write(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD& r = *e->ExceptionRecord;
    if (r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t at = uint64_t(r.ExceptionInformation[1]) - uint64_t(g_base);
    if (r.ExceptionInformation[0] != 1 || at >= GuestMemory::kSize) return stopped_by(at);
    uint8_t* page = g_base + (at & ~0xFFFull);
    MEMORY_BASIC_INFORMATION info;
    if (!VirtualQuery(page, &info, sizeof info) || info.State != MEM_COMMIT || info.Protect != PAGE_READONLY) return stopped_by(at);
    g_changed[uint32_t(at) & ~0xFFFu].assign(page, page + 4096);
    DWORD old;
    return VirtualProtect(page, 4096, PAGE_READWRITE, &old) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
void put_back() {
    for (const auto& [at, bytes] : g_changed) {
        std::memcpy(g_base + at, bytes.data(), 4096);
        DWORD old;
        VirtualProtect(g_base + at, 4096, PAGE_READONLY, &old);
    }
    g_changed.clear();
}
bool load_snapshot(const char* path, GuestMemory& mem, uint32_t (&head)[5]) {
    std::FILE* f = std::fopen(path, "rb");
    if (f) std::setvbuf(f, nullptr, _IOFBF, 1 << 22);
    if (!f || std::fread(head, 4, 5, f) != 5 || head[0] != 0x4E533453) return false;
    std::vector<uint32_t> pages;
    for (uint32_t record[2]; std::fread(record, 4, 2, f) == 2;) {
        if (!mem.is_committed(record[0], 4096) && !mem.commit(record[0], 4096, Protection::ReadWrite)) return false;
        DWORD old;
        VirtualProtect(mem.host(record[0]), 4096, PAGE_READWRITE, &old);
        if (record[1]) {
            if (std::fread(mem.host(record[0]), 1, 4096, f) != 4096) return false;
        } else {
            std::memset(mem.host(record[0]), 0, 4096);
        }
        pages.push_back(record[0]);
    }
    std::fclose(f);
    DWORD old;
    for (const uint32_t page : pages) VirtualProtect(mem.host(page), 4096, PAGE_READONLY, &old);
    g_base = mem.base();
    AddVectoredExceptionHandler(1, on_write);
    return true;
}

// SLY4_CALL_WATCH=CALL,ADDRESS:REGISTER:OFFSET:SIZE,... prints this memory each time the call comes to the address
// (register 32: the offset is the address; 33: also that, and it prints the instruction after each change of the first word)
struct Watch {
    uint32_t at, reg, offset, size;
};
uint32_t g_watched = ~0u;
std::vector<Watch> read_watches() {
    std::vector<Watch> all;
    const char* text = std::getenv("SLY4_CALL_WATCH");
    if (!text) return all;
    char* next = nullptr;
    g_watched = uint32_t(std::strtoul(text, &next, 10));
    for (Watch w; *next == ',' && std::sscanf(next, ",%x:%u:%x:%x", &w.at, &w.reg, &w.offset, &w.size) == 4;) {
        all.push_back(w), ++next;
        while (*next && *next != ',') ++next;
    }
    return all;
}
void show(const Watch& w, const PPUContext& c, GuestMemory& mem) {
    const uint32_t at = (w.reg < 32 ? uint32_t(c.gpr[w.reg]) : 0) + w.offset;
    std::printf("watch %08x from %08x r%u %08x\n", w.at, uint32_t(c.lr), w.reg, at - w.offset);
    for (uint32_t i = 0; i < w.size; i += 16) {
        std::printf("  +%03x", w.offset + i);
        for (uint32_t k = 0; k < 16; k += 4)
            if (mem.is_committed(at + i + k, 4)) {
                const uint32_t v = mem.read<uint32_t>(at + i + k);
                float f;
                std::memcpy(&f, &v, 4);
                std::printf(" %08x %-14.7g", v, double(f));
            }
        std::puts("");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return std::fprintf(stderr, "callfn ELF IN OUT [COVERAGE]\n"), 2;
    static GuestMemory mem;
    LoadedImage image;
    std::string error;
    if (!mem.reserve() || !load_elf(argv[1], mem, image, error)) return std::fprintf(stderr, "%s\n", error.c_str()), 1;
    constexpr GuestAddr kScratch = 0x50000000, kStack = 0x60000000;
    constexpr uint32_t kScratchSize = 16u << 20, kStackSize = 1u << 20, kReturn = 0xFFFFFFF0u;
    if (!mem.commit(kScratch, kScratchSize, Protection::ReadWrite) || !mem.commit(kStack, kStackSize, Protection::ReadWrite)) return 1;

    // the thread's block (r13): the physics library keeps its timer stream there; an empty one records nothing
    constexpr GuestAddr kThread = kStack + 0x18000, kTimers = kStack + 0x20000;
    mem.write<uint32_t>(kThread - 0x6EA8, kTimers);

    uint32_t state[5]{};
    if (const char* path = std::getenv("SLY4_CALL_SNAPSHOT"))
        if (!load_snapshot(path, mem, state)) return std::fprintf(stderr, "cannot read the snapshot\n"), 1;

    std::FILE* in = std::fopen(argv[2], "rb");
    std::FILE* out = std::fopen(argv[3], "wb");
    if (!in || !out) return std::fprintf(stderr, "cannot open the files\n"), 1;
    uint32_t head[4];
    uint64_t gpr[8];
    double fpr[8];
    if (std::fread(head, 4, 4, in) != 4 || std::fread(gpr, 8, 8, in) != 8 || std::fread(fpr, 8, 8, in) != 8) return 1;
    const uint32_t function = head[0], calls = head[2];
    const bool registers = head[3] >> 31;
    struct Region { uint32_t at, size; };
    // not given but only read after the call; at a pointer; in a list of pointers, the number is in the last two bits
    constexpr uint32_t kOnlyRead = 0x80000000, kPointer = 0x40000000, kList = 0x20000000;
    std::vector<Region> regions(head[1]);
    if (!regions.empty() && std::fread(regions.data(), 8, regions.size(), in) != regions.size()) return 1;
    std::map<uint32_t, uint64_t> system;
    std::vector<uint8_t> hits(argc > 4 ? 0x01200000 / 4 : 0);
    size_t failed = 0;
    // a call that comes to this function ends there, with -2 as its result
    const char* stop = std::getenv("SLY4_CALL_STOP");
    const uint32_t stop_at = stop ? uint32_t(std::strtoul(stop, nullptr, 16)) : kReturn;
    std::vector<Watch> watches = read_watches();
    const uint32_t together = (head[3] & 0x7FFFFFFF) + 1;
    bool broken = false;   // a call that did not reach its end leaves half-finished memory, so the rest of its group does not run: result -3
    for (uint32_t call = 0; call < calls; ++call) {
        if (state[0] && call % together == 0) put_back();
        if (call % together == 0) broken = false;
        for (const Region& r : regions)
            if (r.size && !(r.size & kOnlyRead) && std::fread(mem.host(r.at), 1, r.size, in) != r.size) return std::fprintf(stderr, "input ends in call %u\n", call), 1;
        if (registers && (std::fread(gpr, 8, 8, in) != 8 || std::fread(fpr, 8, 8, in) != 8)) return 1;
        PPUContext c;
        g_context = &c;
        for (int i = 0; i < 8; ++i) c.gpr[3 + i] = gpr[i], c.set_f(uint32_t(1 + i), fpr[i]);
        c.gpr[1] = kStack + kStackSize - 0x1000;
        c.gpr[2] = image.toc;
        c.gpr[13] = kThread;
        if (state[0]) c.gpr[1] = state[1] - 0x1000, c.gpr[2] = state[2], c.gpr[13] = state[3];
        c.lr = kReturn;
        c.cia = function;
        uint32_t steps = 0;
        bool good = true;
#ifdef CALLFN_COMPILED
        static const bool known = (gen::register_functions(), true);
        if (known && !broken) rt::call_indirect(c, mem, function), c.cia = kReturn;
#endif
        while (!broken && c.cia != kReturn && c.cia != stop_at && steps < 50'000'000) {
            if (call == g_watched)
                for (Watch& w : watches) {
                    if (w.reg == 33) {
                        const uint32_t now = mem.is_committed(w.offset, 4) ? mem.read<uint32_t>(w.offset) : 0;
                        if (now == w.size) continue;
                        float f;
                        std::memcpy(&f, &now, 4);
                        std::printf("changed %08x before %08x, lr %08x: %08x %.9g\n", w.offset, c.cia, uint32_t(c.lr), now, double(f)), w.size = now;
                    } else if (w.at == c.cia) {
                        show(w, c, mem);
                    }
                }
            if (!hits.empty() && c.cia / 4 < hits.size()) hits[c.cia / 4] = 1;
            if (state[0] && mem.is_committed(c.cia, 4) && mem.read<uint32_t>(c.cia) == 0) {   // the place of a system function: only one thread runs, so a lock is always free
                ++system[c.cia], c.gpr[3] = 0, c.cia = uint32_t(c.lr);
                continue;
            }
            if (ppu_step(c, mem) != PpuStep::Ok) { good = false; break; }
            ++steps;
        }
        const bool stopped = c.cia == stop_at && stop_at != kReturn;
        good &= c.cia == kReturn || stopped || broken;
        if (!good && !failed++) std::fprintf(stderr, "call %u stopped at %08x from %08x, r1 %08x\n", call, c.cia, uint32_t(c.lr), uint32_t(c.gpr[1]));
        const uint64_t r3 = broken ? ~2ull : stopped ? ~1ull : good ? c.gpr[3] : ~0ull;
        broken |= stopped || !good;
        const double f1 = c.f(1);
        std::fwrite(&r3, 8, 1, out), std::fwrite(&f1, 8, 1, out), std::fwrite(&steps, 4, 1, out);
        for (const Region& r : regions) {
            const uint32_t size = r.size & ~(kOnlyRead | kPointer | kList);
            uint32_t at = r.at;
            const auto follow = [&](uint32_t a) { return mem.is_committed(a, 4) ? mem.read<uint32_t>(a) : 0; };
            if (r.size & kPointer) at = follow(at);
            if (r.size & kList) at = follow(follow(at & ~3u) + (at & 3) * 4);
            const std::vector<uint8_t> nothing(size);
            std::fwrite(size && mem.is_committed(at, size) ? mem.host(at) : nothing.data(), 1, size, out);
        }
    }
    std::fclose(out);
    if (argc > 4)
        if (std::FILE* f = std::fopen(argv[4], "w")) {
            for (size_t i = 0; i < hits.size(); ++i)
                if (hits[i]) std::fprintf(f, "%x\n", unsigned(i * 4));
            std::fclose(f);
        }
    for (const auto& [at, times] : system) std::printf("system function %08x: %llu times\n", at, static_cast<unsigned long long>(times));
    std::printf("%u calls, %zu failed\n", calls, failed);
    return failed ? 1 : 0;
}
