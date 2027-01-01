// Compares the SPU instructions that do not touch memory with reference forms (spu_sem_float_reference.inl,
// spu_sem_int_reference.inl) on random and special values: spu_vector_check [ROUNDS] [SEED]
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
#include "spu_sem_int_reference.inl"
#undef spusem

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>

using namespace sly4;
using spu::Insn;
using spu::Op;

template <Op O>
bool check(const char* name, uint32_t w, long rounds, std::mt19937& g, uint32_t immediate = 0) {
    static const uint32_t kSpecial[] = {0,          0x80000000u, 1,           0x807FFFFFu, 0x00800000u, 0x80800000u, 0x3F800000u, 0xBF800000u,
                                        0x7F7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7FFFFFFFu, 0xFFFFFFFFu, 0x4F000000u, 0xCF000000u,
                                        0x4F800000u, 0x4EFFFFFFu, 0x7F800001u, 0x33800000u, 0x00FFFFFFu, 0x4F7FFFFFu};
    static SPUContext a, b;  // large: only the registers are set again
    for (long n = 0; n < rounds; ++n) {
        for (int r = 1; r < 5; ++r)
            for (int i = 0; i < 4; ++i) {
                const uint32_t k = g();
                uint32_t v = g();
                if ((k & 7) == 0) v = kSpecial[(k >> 3) % (sizeof(kSpecial) / 4)];
                else if ((k & 7) < 4) v = (v & 0x807FFFFFu) | (0x70 + ((k >> 3) & 31)) << 23;  // ordinary sizes
                else if ((k & 7) == 4) v &= k & 8 ? 0x3F : 0x1F1F1F1F;                          // counts and selectors
                a.gpr[r].u32(i) = b.gpr[r].u32(i) = v;
            }
        for (int r = 5; r < 8; ++r) a.gpr[r] = b.gpr[r] = SpuReg{};
        SpuReg before[8];
        std::copy_n(a.gpr, 8, before);
        const Insn in{O, w | (g() & immediate)};
        spusem::op<O>(a, in);
        ref::op<O>(b, in);
        for (int r = 1; r < 8; ++r)
            for (int i = 0; i < 4; ++i)
                if (a.gpr[r].u32(i) != b.gpr[r].u32(i)) {
                    std::printf("%s w=%08X lane %d: A %08X B %08X C %08X: vector %08X, reference %08X\n", name, in.w, i, before[1].u32(i),
                                before[2].u32(i), before[4].u32(i), a.gpr[r].u32(i), b.gpr[r].u32(i));
                    return false;
                }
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
    constexpr uint32_t ri = 1u << 7 | 3, i7 = 0x7Fu << 14, i8 = 0xFFu << 14, i10 = 0x3FFu << 14, i16 = 0xFFFFu << 7, i18 = 0x3FFFFu << 7;
#define RR(n) ok &= check<Op::n>(#n, rr, rounds, g);
#define RI(n, field) ok &= check<Op::n>(#n, ri, rounds, g, field);
#define IMM(n, field) ok &= check<Op::n>(#n, 3, rounds, g, field);
#define RRR(n) ok &= check<Op::n>(#n, rrr, rounds, g);
    RR(fa) RR(fs) RR(fm) RR(frest) RR(frsqest) RR(fi) RR(fceq) RR(fcgt) RR(fcmeq) RR(fcmgt)
    RI(cflts, i8) RI(cfltu, i8) RI(csflt, i8) RI(cuflt, i8)
    RRR(fma) RRR(fms) RRR(fnms)
    RI(cbd, i7) RI(chd, i7) RI(cwd, i7) RI(cdd, i7) RR(cbx) RR(chx) RR(cwx) RR(cdx)
    IMM(il, i16) IMM(ilh, i16) IMM(ilhu, i16) IMM(iohl, i16) IMM(fsmbi, i16) IMM(ila, i18)
    RR(a) RR(ah) RR(sf) RR(sfh) RI(ai, i10) RI(ahi, i10) RI(sfi, i10) RI(sfhi, i10)
    RR(addx) RR(sfx) RR(cg) RR(cgx) RR(bg) RR(bgx)
    RR(mpy) RR(mpyu) RI(mpyi, i10) RI(mpyui, i10) RR(mpyh) RR(mpys) RR(mpyhh) RR(mpyhhu) RR(mpyhha) RR(mpyhhau) RRR(mpya)
    RR(clz) RR(cntb) RR(avgb) RR(absdb) RR(sumb) RR(xsbh) RR(xshw) RR(xswd)
    RR(fsmb) RR(fsmh) RR(fsm) RR(gbb) RR(gbh) RR(gb)
    RR(and_) RR(andc) RR(nand) RR(or_) RR(orc) RR(nor) RR(xor_) RR(eqv) RR(orx) RRR(selb) RRR(shufb)
    RI(andbi, i10) RI(andhi, i10) RI(andi, i10) RI(orbi, i10) RI(orhi, i10) RI(ori, i10) RI(xorbi, i10) RI(xorhi, i10) RI(xori, i10)
    RR(shlh) RR(shl) RR(roth) RR(rot) RR(rothm) RR(rotm) RR(rotmah) RR(rotma)
    RI(shlhi, i7) RI(shli, i7) RI(rothi, i7) RI(roti, i7) RI(rothmi, i7) RI(rotmi, i7) RI(rotmahi, i7) RI(rotmai, i7)
    RR(shlqbi) RR(rotqbi) RR(rotqmbi) RR(shlqby) RR(rotqby) RR(rotqmby) RR(shlqbybi) RR(rotqbybi) RR(rotqmbybi)
    RI(shlqbii, i7) RI(rotqbii, i7) RI(rotqmbii, i7) RI(shlqbyi, i7) RI(rotqbyi, i7) RI(rotqmbyi, i7)
    RR(ceqb) RR(ceqh) RR(ceq) RR(cgtb) RR(cgth) RR(cgt) RR(clgtb) RR(clgth) RR(clgt)
    RI(ceqbi, i10) RI(ceqhi, i10) RI(ceqi, i10) RI(cgtbi, i10) RI(cgthi, i10) RI(cgti, i10) RI(clgtbi, i10) RI(clgthi, i10) RI(clgti, i10)
    return ok ? 0 : 1;
}
