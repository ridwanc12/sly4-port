// Compares the vector forms of the SPU float instructions with the lane by lane reference
// (spu_sem_float_reference.inl) on random and special values: spu_vector_check [ROUNDS] [SEED]
#include "cpu/spu_semantics.h"

namespace sly4::ref {
using namespace sly4::spusem;
template <spu::Op O>
struct Sem;
template <spu::Op O>
SpuStep op(SPUContext& c, spu::Insn in) {
    return Sem<O>::run(c, in);
}
}  // namespace sly4::ref

#define spusem ref
#include "spu_sem_float_reference.inl"
#undef spusem

#include <cstdio>
#include <cstdlib>
#include <random>

using namespace sly4;
using spu::Insn;
using spu::Op;

template <Op O>
bool check(const char* name, uint32_t w, long rounds, std::mt19937& g) {
    static const uint32_t kSpecial[] = {0,          0x80000000u, 1,           0x807FFFFFu, 0x00800000u, 0x80800000u, 0x3F800000u, 0xBF800000u,
                                        0x7F7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7FFFFFFFu, 0xFFFFFFFFu, 0x4F000000u, 0xCF000000u,
                                        0x4F800000u, 0x4EFFFFFFu, 0x7F800001u, 0x33800000u, 0x00FFFFFFu, 0x4F7FFFFFu};
    SPUContext a{}, b{};
    for (long n = 0; n < rounds; ++n) {
        for (int r = 1; r < 5; ++r)
            for (int i = 0; i < 4; ++i) {
                const uint32_t k = g();
                uint32_t v = g();
                if ((k & 7) == 0) v = kSpecial[(k >> 3) % (sizeof(kSpecial) / 4)];
                else if ((k & 7) < 4) v = (v & 0x807FFFFFu) | (0x70 + ((k >> 3) & 31)) << 23;  // ordinary sizes
                a.gpr[r].u32(i) = b.gpr[r].u32(i) = v;
            }
        const SPUContext before = a;
        const Insn in{O, w | ((g() & 0xFF) << 14 & (name[0] == 'c' ? 0x003FC000u : 0))};
        spusem::op<O>(a, in);
        ref::op<O>(b, in);
        for (int r = 1; r < 8; ++r)
            for (int i = 0; i < 4; ++i)
                if (a.gpr[r].u32(i) != b.gpr[r].u32(i)) {
                    std::printf("%s w=%08X lane %d: A %08X B %08X C %08X: vector %08X, reference %08X\n", name, in.w, i, before.gpr[1].u32(i),
                                before.gpr[2].u32(i), before.gpr[4].u32(i), a.gpr[r].u32(i), b.gpr[r].u32(i));
                    return false;
                }
        a = b = SPUContext{};
    }
    std::printf("%-8s ok\n", name);
    return true;
}

int main(int argc, char** argv) {
    const long rounds = argc > 1 ? std::atol(argv[1]) : 300000;
    std::mt19937 g(argc > 2 ? unsigned(std::atoi(argv[2])) : 1);
    spusem::SpuFloatMode mode;
    constexpr uint32_t rr = 2u << 14 | 1u << 7 | 3;                // rb 2, ra 1, rt 3
    constexpr uint32_t rrr = 3u << 21 | 2u << 14 | 1u << 7 | 4;    // rt 3, rb 2, ra 1, rc 4
    bool ok = true;
#define RR(n) ok &= check<Op::n>(#n, rr, rounds, g);
#define RRR(n) ok &= check<Op::n>(#n, rrr, rounds, g);
    RR(fa) RR(fs) RR(fm) RR(frest) RR(frsqest) RR(fi) RR(fceq) RR(fcgt) RR(fcmeq) RR(fcmgt)
    RR(cflts) RR(cfltu) RR(csflt) RR(cuflt)
    RRR(fma) RRR(fms) RRR(fnms)
    return ok ? 0 : 1;
}
