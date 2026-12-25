// Inline forms of the frequent PPU float instructions for the game's threads. The value is
// the one of the exact core (ppu_fpu.h), which takes over for NaNs, single results near a
// rounding midpoint or outside the normal range, and rounding modes other than nearest.
// The status bits of the FPSCR are not kept: the game has one mffs and no Rc=1 float
// instruction, and keeping them costs up to six MXCSR writes per operation.
// tests/vectorcheck compares both.
#pragma once

#include <bit>

#include <immintrin.h>

#include "cpu/ppu_fpu.h"

namespace sly4::fp::fast {

#define SLY4_FP_INLINE inline __attribute__((always_inline))

SLY4_FP_INLINE bool on(const PPUContext& c) { return (c.fpscr & fpscr::RN) == c.fast_rn; }
SLY4_FP_INLINE double dbl(uint64_t u) { return std::bit_cast<double>(u); }
SLY4_FP_INLINE uint64_t bits(double d) { return std::bit_cast<uint64_t>(d); }

SLY4_FP_INLINE uint64_t load_single(uint32_t w) {
    if ((w & 0x7FFFFFFFu) > 0x7F800000u) [[unlikely]] return single_to_double(w);
    return bits(double(std::bit_cast<float>(w)));
}
SLY4_FP_INLINE uint32_t store_single(uint64_t x) {
    if (((x >> 52) & 0x7FF) > 896 || (x << 1) == 0) [[likely]]
        return uint32_t((x >> 32) & 0xC0000000) | uint32_t((x >> 29) & 0x3FFFFFFF);
    return double_to_single_store(x);
}

template <Arith K, bool Single>
SLY4_FP_INLINE void arith(PPUContext& c, uint32_t frt, uint64_t A, uint64_t B, uint64_t C) {
    if (on(c)) [[likely]] {
        const double a = dbl(A), b = dbl(B), cc = dbl(C);
        double r;
        if constexpr (K == Arith::Add) r = a + b;
        else if constexpr (K == Arith::Sub) r = a - b;
        else if constexpr (K == Arith::Mul) r = a * cc;
        else if constexpr (K == Arith::Div) r = a / b;
        else if constexpr (K == Arith::Sqrt) r = _mm_cvtsd_f64(_mm_sqrt_pd(_mm_set_sd(b)));
        else if constexpr (K == Arith::MAdd || K == Arith::NMAdd) r = __builtin_fma(a, cc, b);
        else r = __builtin_fma(a, cc, -b);
        const uint64_t x = bits(r);
        bool ok;
        if constexpr (Single) {
            // The double is off by less than half its last bit, so rounding it again is right
            // unless it is a midpoint of two singles. Exponents: 2^-126 up to below 2^127.
            ok = (x << 1) == 0 || (((x >> 52) & 0x7FF) - 897 < 1150 - 897 && (x & 0x1FFFFFFF) != 0x10000000);
            r = double(float(r));
        } else {
            ok = (x << 1) <= 0xFFE0000000000000ull;
        }
        if (ok) [[likely]] {
            if constexpr (K == Arith::NMAdd || K == Arith::NMSub) c.fpr[frt] = bits(r) ^ 0x8000000000000000ull;
            else c.fpr[frt] = bits(r);
            return;
        }
    }
    fp::arith(c, frt, A, B, C, K, Single);
}
SLY4_FP_INLINE void frsqrte(PPUContext& c, uint32_t frt, uint64_t B) {
    if (on(c) && dbl(B) > 0) [[likely]] {
        c.fpr[frt] = bits(1.0 / _mm_cvtsd_f64(_mm_sqrt_pd(_mm_set_sd(dbl(B)))));
        return;
    }
    fp::frsqrte(c, frt, B);
}
SLY4_FP_INLINE void frsp(PPUContext& c, uint32_t frt, uint64_t B) {
    if (on(c) && (B << 1) <= 0xFFE0000000000000ull) [[likely]] {
        c.fpr[frt] = bits(double(float(dbl(B))));
        return;
    }
    fp::frsp(c, frt, B);
}
SLY4_FP_INLINE void fcfid(PPUContext& c, uint32_t frt, uint64_t B) {
    if (on(c)) [[likely]] {
        c.fpr[frt] = bits(double(int64_t(B)));
        return;
    }
    fp::fcfid(c, frt, B);
}
template <bool Word, bool TowardZero>
SLY4_FP_INLINE void convert_to_int(PPUContext& c, uint32_t frt, uint64_t B) {
    constexpr uint64_t limit = Word ? 0x41DFFFFFFFC00000ull : 0x43DFFFFFFFFFFFFFull;  // 2^31 - 1, below 2^63
    if (on(c) && (B & 0x7FFFFFFFFFFFFFFFull) <= limit) [[likely]] {
        const __m128d b = _mm_set_sd(dbl(B));
        if constexpr (Word) c.fpr[frt] = uint32_t(TowardZero ? _mm_cvttsd_si32(b) : _mm_cvtsd_si32(b));
        else c.fpr[frt] = uint64_t(TowardZero ? _mm_cvttsd_si64(b) : _mm_cvtsd_si64(b));
        return;
    }
    fp::convert_to_int(c, frt, B, Word, TowardZero);
}
SLY4_FP_INLINE void fcmp(PPUContext& c, uint32_t bf, uint64_t A, uint64_t B, bool ordered) {
    const double a = dbl(A), b = dbl(B);
    if (on(c) && !__builtin_isunordered(a, b)) [[likely]] {
        c.set_crf(bf, a < b ? 8 : a > b ? 4 : 2);
        return;
    }
    fp::fcmp(c, bf, A, B, ordered);
}

#undef SLY4_FP_INLINE

}  // namespace sly4::fp::fast
