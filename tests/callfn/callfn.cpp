// callfn ELF IN OUT [COVERAGE]: calls one function of the original in the interpreter, many times, and stores the memory
// that it leaves. Each call starts with the program as loaded and zeroed scratch memory at 0x50000000 (16 MiB).
// IN (host byte order): u32 function, regions, calls, watched; u64 r3..r10; f64 f1..f8; regions * {u32 address, size}; then per call the
// bytes of all regions as the guest sees them, and u64 r3..r10, f64 f1..f8 if bit 31 of `watched` is set.
// OUT: per call u64 r3 (all ones: it left the known code), f64 f1, u32 instructions, then the bytes of all regions.
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "cpu/ppu_interpreter.h"
#include "loader/elf_loader.h"

using namespace sly4;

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
    std::vector<Region> regions(head[1]);
    if (!regions.empty() && std::fread(regions.data(), 8, regions.size(), in) != regions.size()) return 1;
    std::map<uint32_t, uint64_t> ran;
    std::vector<uint8_t> hits(argc > 4 ? 0x01200000 / 4 : 0);
    size_t failed = 0;
    for (uint32_t call = 0; call < calls; ++call) {
        for (const Region& r : regions)
            if (r.size && std::fread(mem.host(r.at), 1, r.size, in) != r.size) return std::fprintf(stderr, "input ends in call %u\n", call), 1;
        if (registers && (std::fread(gpr, 8, 8, in) != 8 || std::fread(fpr, 8, 8, in) != 8)) return 1;
        PPUContext c;
        for (int i = 0; i < 8; ++i) c.gpr[3 + i] = gpr[i], c.set_f(uint32_t(1 + i), fpr[i]);
        c.gpr[1] = kStack + kStackSize - 0x1000;
        c.gpr[2] = image.toc;
        c.gpr[13] = kThread;
        c.lr = kReturn;
        c.cia = function;
        uint32_t steps = 0;
        bool good = true;
        while (c.cia != kReturn && steps < 50'000'000) {
            if (!hits.empty() && c.cia / 4 < hits.size()) hits[c.cia / 4] = 1;
            if (ppu_step(c, mem) != PpuStep::Ok) { good = false; break; }
            ++steps;
        }
        good &= c.cia == kReturn;
        if (!good && !failed++) std::fprintf(stderr, "call %u stopped at %08x\n", call, c.cia);
        const uint64_t r3 = good ? c.gpr[3] : ~0ull;
        const double f1 = c.f(1);
        std::fwrite(&r3, 8, 1, out), std::fwrite(&f1, 8, 1, out), std::fwrite(&steps, 4, 1, out);
        for (const Region& r : regions) std::fwrite(mem.host(r.at), 1, r.size, out);
    }
    std::fclose(out);
    if (argc > 4)
        if (std::FILE* f = std::fopen(argv[4], "w")) {
            for (size_t i = 0; i < hits.size(); ++i)
                if (hits[i]) std::fprintf(f, "%x\n", unsigned(i * 4));
            std::fclose(f);
        }
    std::printf("%u calls, %zu failed\n", calls, failed);
    return failed ? 1 : 0;
}
