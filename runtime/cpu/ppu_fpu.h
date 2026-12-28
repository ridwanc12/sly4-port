// PPU floating point core, shared by the interpreter and the recompiled code: PowerPC
// NaN rules, full FPSCR updates, conversions and the bit-exact lfs/stfs formats.
// The per-instruction wrappers live in ppu_sem_fpu.inl.
#pragma once

#include <cstdint>
#include <cstring>

#include <immintrin.h>

#include "cpu/ppu_context.h"

namespace sly4::fp {

enum class Arith { Add, Sub, Mul, Div, Sqrt, MAdd, MSub, NMAdd, NMSub };

// The float mode of a host thread that runs translated code. DAZ and FTZ do the flushing of
// VMX (VSCR[NJ]), and the rounding control follows FPSCR[RN]. The inline forms
// (ppu_fpu_fast.h) send every scalar case that DAZ or FTZ would change to the exact core.
class HostFloatMode {
public:
    static constexpr unsigned kDazFtz = 0x8040;
    HostFloatMode() : saved_(_mm_getcsr()) { _mm_setcsr(0x1F80 | kDazFtz); }
    ~HostFloatMode() { _mm_setcsr(saved_); }
    HostFloatMode(const HostFloatMode&) = delete;
    HostFloatMode& operator=(const HostFloatMode&) = delete;

private:
    unsigned saved_;
};
// After a write of FPSCR[RN]: the rounding control of a thread in HostFloatMode.
void set_host_rounding(uint32_t fpscr);

// fadd/fsub/fmul/fdiv/fsqrt/fmadd/... (single or double); A, B, C as in the A-form
// (fmul uses A*C, fsqrt only B). Writes FRT and updates the FPSCR.
void arith(PPUContext& c, uint32_t frt, uint64_t A, uint64_t B, uint64_t C, Arith k, bool single);
void frsqrte(PPUContext& c, uint32_t frt, uint64_t B);
void frsp(PPUContext& c, uint32_t frt, uint64_t B);
void fcfid(PPUContext& c, uint32_t frt, uint64_t B);
void convert_to_int(PPUContext& c, uint32_t frt, uint64_t B, bool word, bool toward_zero);  // fcti[w|d][z]
void fcmp(PPUContext& c, uint32_t bf, uint64_t A, uint64_t B, bool ordered);
// The same results for the rare cases of the inline forms, rounding as the host thread does.
// No context: registers that sit in locals of the translated code must not have an address.
// Doubles in and out, so that the values stay in float registers.
[[gnu::cold, gnu::noinline]] double load_single_value(uint32_t w);
[[gnu::cold, gnu::noinline]] uint32_t store_single_value(double x);
[[gnu::cold, gnu::noinline]] double arith_value(double a, double b, double c, Arith k, bool single);
// arith_value for a single result, without a change of the host mode where the operands allow it.
[[gnu::cold, gnu::noinline]] double arith_single_value(double a, double b, double c, Arith k);
[[gnu::cold, gnu::noinline]] double frsqrte_value(double b);
[[gnu::cold, gnu::noinline]] double frsp_value(double b);
[[gnu::cold, gnu::noinline]] uint64_t convert_to_int_value(double b, bool word, bool toward_zero);
void mtfsf(PPUContext& c, uint32_t flm, uint64_t B);
void mtfsfi(PPUContext& c, uint32_t bf, uint32_t imm);
void mtfsb0(PPUContext& c, uint32_t bt);
void mtfsb1(PPUContext& c, uint32_t bt);
void mcrfs(PPUContext& c, uint32_t bf, uint32_t bfa);

// lfs / stfs conversions as the ISA defines them (bit exact, SNaN preserved, no rounding).
uint64_t single_to_double(uint32_t w);
uint32_t double_to_single_store(uint64_t x);

// Rc=1 on FP instructions: CR1 = FPSCR[FX FEX VX OX].
inline void set_cr1(PPUContext& c) { c.set_crf(1, c.fpscr >> 28); }

}  // namespace sly4::fp
