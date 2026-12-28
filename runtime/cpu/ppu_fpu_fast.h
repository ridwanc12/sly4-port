// Inline forms of the frequent PPU float instructions, for translated code on a thread in
// HostFloatMode (ppu_fpu.h). The value is the one of the exact core, which takes over for
// NaNs, single results near a rounding midpoint or below the normal range, and singles that
// DAZ would change. Only doubles below 2^-1022 differ: they count as zero.
// The status bits of the FPSCR are not kept: the game has one mffs and no Rc=1 float
// instruction, and keeping them costs up to six MXCSR writes per operation.
// tests/vectorcheck compares both.
#pragma once

#include <bit>

#include <immintrin.h>

#include "cpu/ppu_fpu.h"

namespace sly4::fp::fast {

#define SLY4_FP_INLINE inline __attribute__((always_inline))

SLY4_FP_INLINE uint64_t bits(double d) { return std::bit_cast<uint64_t>(d); }

SLY4_FP_INLINE double load_single(uint32_t w) {
    // 2^-126 to infinity, or zero: neither DAZ nor the quieting of NaNs changes it.
    const uint32_t twice = w << 1;
    if (twice - 0x01000000u > 0xFE000000u && twice) [[unlikely]] return load_single_value(w);
    return double(std::bit_cast<float>(w));
}
SLY4_FP_INLINE uint32_t store_single(double x) {
    const float f = float(x);
    if (double(f) == x) [[likely]] return std::bit_cast<uint32_t>(f);
    return store_single_value(x);
}

// The same condition for a double that becomes a single.
SLY4_FP_INLINE bool single_ok(double r) {
    const uint64_t twice = bits(r) << 1;
    return !(twice - (0x381ull << 53) > ((0x7FFull - 0x381) << 53) && twice);
}

template <Arith K, bool Single>
SLY4_FP_INLINE double arith(double a, double b, double c) {
    double r;
    if constexpr (K == Arith::Add) r = a + b;
    else if constexpr (K == Arith::Sub) r = a - b;
    else if constexpr (K == Arith::Mul) r = a * c;
    else if constexpr (K == Arith::Div) r = a / b;
    else if constexpr (K == Arith::Sqrt) r = _mm_cvtsd_f64(_mm_sqrt_pd(_mm_set_sd(b)));
    else if constexpr (K == Arith::MAdd || K == Arith::NMAdd) r = __builtin_fma(a, c, b);
    else r = __builtin_fma(a, c, -b);
    if constexpr (Single) {
        // Rounding the double again is right for the simple operations on singles (the ISA
        // asks for singles), and for the fused ones unless it is a midpoint of two singles.
        if (!single_ok(r) || (K >= Arith::MAdd && (bits(r) & 0x1FFFFFFF) == 0x10000000)) [[unlikely]]
            return arith_single_value(a, b, c, K);
        r = double(float(r));
    } else if (r != r) [[unlikely]] {
        return arith_value(a, b, c, K, false);
    }
    return K == Arith::NMAdd || K == Arith::NMSub ? -r : r;
}
SLY4_FP_INLINE double frsqrte(double b) {
    if (b > 0) [[likely]] return 1.0 / _mm_cvtsd_f64(_mm_sqrt_pd(_mm_set_sd(b)));
    return frsqrte_value(b);
}
SLY4_FP_INLINE double frsp(double b) {
    if (single_ok(b)) [[likely]] return double(float(b));
    return frsp_value(b);
}
template <bool Word, bool TowardZero>
SLY4_FP_INLINE uint64_t convert_to_int(double value) {
    // Out of range and NaN give the smallest integer.
    const __m128d b = _mm_set_sd(value);
    if constexpr (Word) {
        const uint32_t v = uint32_t(TowardZero ? _mm_cvttsd_si32(b) : _mm_cvtsd_si32(b));
        if (v != 0x80000000u) [[likely]] return v;
    } else {
        const uint64_t v = uint64_t(TowardZero ? _mm_cvttsd_si64(b) : _mm_cvtsd_si64(b));
        if (v != 0x8000000000000000ull) [[likely]] return v;
    }
    return convert_to_int_value(value, Word, TowardZero);
}
SLY4_FP_INLINE uint32_t fcmp(double a, double b) { return a < b ? 8 : a > b ? 4 : a == b ? 2 : 1; }

#undef SLY4_FP_INLINE

}  // namespace sly4::fp::fast
