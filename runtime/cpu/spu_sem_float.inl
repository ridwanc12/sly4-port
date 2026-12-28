// SPU floating point. Included by spu_semantics.h; see the note there on precision.
#pragma once

namespace sly4::spusem {

// ---------------------------------------------------------------- single precision
// 2^e as a double (|e| well inside the normal range here): multiplying by it is exact,
// like the std::ldexp it replaces, which was a library call (1.5% of an SPU thread).
SLY4_SPU_INLINE double pow2(int e) { return std::bit_cast<double>(u64(e + 1023) << 52); }

// The SPU's single precision has no infinities or NaNs: exponent 255 is one more binade
// (up to ~6.8e38, 0x7FFFFFFF being the largest value). Like RPCS3 by default ("approximate
// xfloat"), only the comparisons follow it (below); the arithmetic is the host's IEEE with
// one SPU rule, zero times anything is zero, and NaN results made the default NaN (which
// input NaN an x86 FMA passes on depends on the operand order the compiler picks: the
// interpreter and the generated code must agree bit for bit). Emulating the extended range
// in the arithmetic too (saturating at 0x7FFFFFFF) turned the overflows of the game's
// post-processing on the SPUs, black there, into white dots at the edge of characters.
//
// Written with vector operations: with -frounding-math and strict exceptions Clang keeps a loop
// over the lanes scalar, ~100 host instructions for one fma. tests/test_spu_float_vector.cpp
// compares every operation here with the lane by lane reference.
SLY4_SPU_INLINE __m128 vf(const SpuReg& r) { return _mm_castsi128_ps(vq(r)); }
SLY4_SPU_INLINE __m128i vset(u32 v) { return _mm_set1_epi32(int(v)); }
SLY4_SPU_INLINE __m128i blend(__m128i no, __m128i yes, __m128i mask) { return _mm_blendv_epi8(no, yes, mask); }
SLY4_SPU_INLINE __m128i vfnan(__m128 f) { return blend(_mm_castps_si128(f), vset(0x7FC00000u), _mm_castps_si128(_mm_cmpunord_ps(f, f))); }
SLY4_SPU_INLINE __m128i exp_zero(__m128i v) { return _mm_cmpeq_epi32(_mm_and_si128(v, vset(0x7F800000u)), _mm_setzero_si128()); }
// Zero (or a denormal, zero on the SPU) times anything is zero: x when y is not zero.
SLY4_SPU_INLINE __m128 nz(__m128i x, __m128i y) {
    return _mm_castsi128_ps(_mm_andnot_si128(_mm_and_si128(exp_zero(y), vset(0x7FFFFFFFu)), x));
}
// Denormals as zero, NaNs as the default one (ftz of spu_semantics.h).
SLY4_SPU_INLINE __m128i vftz(__m128i v) {
    const __m128i z = _mm_andnot_si128(_mm_and_si128(exp_zero(v), vset(0x7FFFFFFFu)), v);
    return blend(z, vset(0x7FC00000u), _mm_cmpgt_epi32(_mm_and_si128(v, vset(0x7FFFFFFFu)), vset(0x7F800000u)));
}

// These rules only matter where the host's plain result is a NaN (zero times infinity or NaN is
// one, zero times a number has the right sign already), so the plain result is taken and the
// rules are applied out of line in the rare case: a branch never taken instead of ten
// operations in the way of every result.
SLY4_SPU_INLINE bool any_nan(__m128 f) { return __builtin_expect(_mm_movemask_ps(_mm_cmpunord_ps(f, f)), 0) != 0; }
// The third rule is for the largest number, 0x7FFFFFFF with either sign. No arithmetic here gives
// it, so it is a mask or a limit of the program, and the program counts on what the SPU makes of
// it: EDGE joins two masks with fnms (c - a * ~0 is ~0 where either is set), and as a NaN they
// lost the last bit, so that no triangle was ever culled. Such a lane is worked out in doubles.
SLY4_SPU_INLINE bool spu_largest(u32 v) { return (v & 0x7FFFFFFFu) == 0x7FFFFFFFu; }
inline double spu_number(u32 v) {
    const int e = int(v >> 23 & 0xFF);
    const double m = e ? double(0x800000u | (v & 0x7FFFFFu)) * pow2(e - 150) : 0.0;
    return v >> 31 ? -m : m;
}
inline u32 spu_bits(double v) {
    const double m = std::fabs(v);
    if (m < 0x1p128) return std::bit_cast<u32>(ftz(float(v)));
    return (v < 0 ? 0x80000000u : 0u) | (m >= 0x1p129 ? 0x7FFFFFFFu : 0x7F800000u | u32((m * 0x1p-128 - 1.0) * 0x1p23));
}
// The lanes of r that are a NaN and come from the largest number: a * b * product + t * term.
[[gnu::cold, gnu::noinline]] inline __m128i with_largest(__m128i r, __m128i a, __m128i b, __m128i t, double product, double term) {
    alignas(16) u32 w[4][4];
    const __m128i in[4] = {r, a, b, t};
    for (int k = 0; k < 4; ++k) _mm_store_si128(reinterpret_cast<__m128i*>(w[k]), in[k]);
    for (int i = 0; i < 4; ++i)
        if (w[0][i] == 0x7FC00000u && (spu_largest(w[1][i]) || spu_largest(w[2][i]) || spu_largest(w[3][i])))
            w[0][i] = spu_bits(spu_number(w[1][i]) * spu_number(w[2][i]) * product + spu_number(w[3][i]) * term);
    return _mm_load_si128(reinterpret_cast<const __m128i*>(w[0]));
}
[[gnu::cold, gnu::noinline]] inline __m128i fa_rare(__m128 a, __m128 b) {
    return with_largest(vfnan(_mm_add_ps(a, b)), _mm_castps_si128(a), vset(0x3F800000u), _mm_castps_si128(b), 1, 1);
}
[[gnu::cold, gnu::noinline]] inline __m128i fs_rare(__m128 a, __m128 b) {
    return with_largest(vfnan(_mm_sub_ps(a, b)), _mm_castps_si128(a), vset(0x3F800000u), _mm_castps_si128(b), 1, -1);
}
[[gnu::cold, gnu::noinline]] inline __m128i fm_rare(__m128i a, __m128i b) {
    return with_largest(vfnan(_mm_mul_ps(nz(a, b), nz(b, a))), a, b, _mm_setzero_si128(), 1, 0);
}
[[gnu::cold, gnu::noinline]] inline __m128i fma_rare(__m128i a, __m128i b, __m128 t) {
    return with_largest(vfnan(_mm_fmadd_ps(nz(a, b), nz(b, a), t)), a, b, _mm_castps_si128(t), 1, 1);
}
[[gnu::cold, gnu::noinline]] inline __m128i fms_rare(__m128i a, __m128i b, __m128 t) {
    return with_largest(vfnan(_mm_fmsub_ps(nz(a, b), nz(b, a), t)), a, b, _mm_castps_si128(t), 1, -1);
}
[[gnu::cold, gnu::noinline]] inline __m128i fnms_rare(__m128i a, __m128i b, __m128 t) {
    return with_largest(vfnan(_mm_xor_ps(_mm_fmsub_ps(nz(a, b), nz(b, a), t), _mm_castsi128_ps(vset(0x80000000u)))), a, b,
                        _mm_castps_si128(t), -1, 1);
}

// Denormal operands and results are zero through DAZ/FTZ (SpuFloatMode).
SPU_SEM(fa, const __m128 r = _mm_add_ps(vf(RA), vf(RB)); set_vq(RT, any_nan(r) ? fa_rare(vf(RA), vf(RB)) : _mm_castps_si128(r)))
SPU_SEM(fs, const __m128 r = _mm_sub_ps(vf(RA), vf(RB)); set_vq(RT, any_nan(r) ? fs_rare(vf(RA), vf(RB)) : _mm_castps_si128(r)))
SPU_SEM(fm, const __m128 r = _mm_mul_ps(vf(RA), vf(RB));
        set_vq(RT, any_nan(r) ? fm_rare(vq(RA), vq(RB)) : _mm_castps_si128(r)))

// frest/frsqest give an estimate in the form fi completes: the result carries the
// estimate's sign and exponent, a 13-bit base in mantissa bits 10..22 and a 10-bit step in
// bits 0..9 of a piecewise-linear 1/x (1/sqrt(x)) over 16 intervals of the operand's
// mantissa, and fi evaluates base - step * y with y the operand's low 19 mantissa bits
// (as RPCS3 does it). The base cannot hold 2.0, so the estimate is a little below the
// exact value even for powers of two: 1/1.0 comes out 1 - 2^-14. The game's MLAA on the
// SPUs counts on that: its "1.0" blend weight must stay under 0x10000 in 16.16, since the
// pixel weight is w + 1 of 8 bits, and an exact 1.0 made one of 257 (white dots at the
// edge of characters). The tables here are the chord of each interval (within 2^-10 of
// 1/x); the hardware's are a little tighter.
struct SpuEstimates {
    u32 rest[16], rsqest_even[16], rsqest_odd[16];  // base << 10 | step for each interval
};
consteval double const_sqrt(double v) {
    double r = v;
    for (int i = 0; i < 64; ++i) r = 0.5 * (r + v / r);
    return r;
}
consteval u32 spu_estimate(double at_lo, double at_hi) {
    const double base = at_lo - 1.0, step = at_lo - at_hi;
    const u32 b13 = base >= 1.0 ? 0x1FFFu : u32(base * 8192.0);
    const u32 s10 = u32(step * 8192.0 + 0.5) < 0x3FF ? u32(step * 8192.0 + 0.5) : 0x3FF;
    return b13 << 10 | s10;
}
consteval SpuEstimates spu_estimates() {
    SpuEstimates t{};
    for (int i = 0; i < 16; ++i) {
        const double lo = 1.0 + i / 16.0, hi = 1.0 + (i + 1) / 16.0;
        t.rest[i] = spu_estimate(2.0 / lo, 2.0 / hi);
        t.rsqest_even[i] = spu_estimate(2.0 / const_sqrt(lo), 2.0 / const_sqrt(hi));
        t.rsqest_odd[i] = spu_estimate(const_sqrt(2.0) / const_sqrt(lo), const_sqrt(2.0) / const_sqrt(hi));
    }
    return t;
}
inline constexpr SpuEstimates kSpuEstimates = spu_estimates();
SLY4_SPU_INLINE u32 spu_frest(u32 a) {
    const u32 sign = a & 0x80000000u, exp = (a >> 23) & 0xFF, i = (a >> 19) & 15;
    if (exp == 0) return sign | 0x7F800000u;  // 1/0: the largest binade
    const int rexp = 253 - int(exp);
    return rexp <= 0 ? sign : sign | u32(rexp) << 23 | kSpuEstimates.rest[i];  // underflow: zero
}
SLY4_SPU_INLINE u32 spu_frsqest(u32 a) {
    const u32 exp = (a >> 23) & 0xFF, i = (a >> 19) & 15;  // sign ignored: |x|
    if (exp == 0) return 0x7F800000u;
    const int e = int(exp) - 127;
    // x = 2^e (1 + f): even e gives 2^(-e/2) / sqrt(1 + f), odd e gives 2^(-(e-1)/2) / sqrt(2 (1 + f));
    // both scaled into [1, 2) for the result's exponent.
    const bool odd = e & 1;
    const int rexp = 127 - (odd ? (e - 1) / 2 : e / 2) - 1;
    return u32(rexp) << 23 | (odd ? kSpuEstimates.rsqest_odd[i] : kSpuEstimates.rsqest_even[i]);
}
SLY4_SPU_INLINE __m128i spu_fi(__m128i a, __m128i b) {
    const __m128 base = _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(b, vset(0x007FFC00u)), vset(0x3F800000u)));
    const __m128 step = _mm_mul_ps(_mm_cvtepi32_ps(_mm_and_si128(b, vset(0x3FFu))), _mm_set1_ps(0x1p-13f));
    const __m128 y = _mm_mul_ps(_mm_cvtepi32_ps(_mm_and_si128(a, vset(0x7FFFFu))), _mm_set1_ps(0x1p-19f));
    const __m128i r = _mm_castps_si128(_mm_fnmadd_ps(step, y, base));  // rounds once
    return vftz(_mm_or_si128(_mm_and_si128(b, vset(0xFF800000u)), _mm_and_si128(r, vset(0x007FFFFFu))));
}
SPU_SEM(frest, SpuReg r; for (int i = 3; i >= 0; --i) r.u32(i) = spu_frest(std::bit_cast<u32>(ftz(RA.f32(i)))); RT = r)
SPU_SEM(frsqest, SpuReg r; for (int i = 3; i >= 0; --i) r.u32(i) = spu_frsqest(std::bit_cast<u32>(ftz(RA.f32(i)))); RT = r)
SPU_SEM(fi, set_vq(RT, spu_fi(vftz(vq(RA)), vq(RB))))

// RRR fused forms: C = A * B (+/-) T.
#define SPU_FMA(name, ...) SPU_SEM(name, const __m128 x = vf(RA), y = vf(RB), z = vf(RT), r = __VA_ARGS__; \
    set_vq(c.gpr[cc], any_nan(r) ? name##_rare(vq(RA), vq(RB), z) : _mm_castps_si128(r)))
SPU_FMA(fma, _mm_fmadd_ps(x, y, z))
SPU_FMA(fms, _mm_fmsub_ps(x, y, z))
SPU_FMA(fnms, _mm_xor_ps(_mm_fmsub_ps(x, y, z), _mm_castsi128_ps(vset(0x80000000u))))
#undef SPU_FMA

// Comparisons on the bits: sign and magnitude ordered as integers, zero and denormals
// (exponent 0) all equal to 0.
SLY4_SPU_INLINE __m128i xf_mag(__m128i v) { return _mm_andnot_si128(exp_zero(v), _mm_and_si128(v, vset(0x7FFFFFFFu))); }
SLY4_SPU_INLINE __m128i xf_key(__m128i v) {
    const __m128i s = _mm_srai_epi32(v, 31);
    return _mm_sub_epi32(_mm_xor_si128(xf_mag(v), s), s);
}
SPU_SEM(fceq, set_vq(RT, _mm_cmpeq_epi32(xf_key(vq(RA)), xf_key(vq(RB)))))
SPU_SEM(fcgt, set_vq(RT, _mm_cmpgt_epi32(xf_key(vq(RA)), xf_key(vq(RB)))))
SPU_SEM(fcmeq, set_vq(RT, _mm_cmpeq_epi32(xf_mag(vq(RA)), xf_mag(vq(RB)))))
SPU_SEM(fcmgt, set_vq(RT, _mm_cmpgt_epi32(xf_mag(vq(RA)), xf_mag(vq(RB)))))

// Conversions with a power-of-two scale: cflts/cfltu multiply by 2^(173 - u8) and
// saturate, csflt/cuflt divide by 2^(155 - u8).

SLY4_SPU_INLINE u32 to_s32_sat(double v) {
    if (std::isnan(v)) return v < 0 ? 0x80000000u : 0x7FFFFFFFu;
    if (v >= 2147483647.0) return 0x7FFFFFFFu;
    if (v <= -2147483648.0) return 0x80000000u;
    return u32(s32(v));
}
SLY4_SPU_INLINE u32 to_u32_sat(double v) {
    if (std::isnan(v) || v <= 0) return 0;
    if (v >= 4294967295.0) return 0xFFFFFFFFu;
    return u32(v);
}
SLY4_SPU_INLINE bool scale_fits(int e) { return e >= -126 && e <= 127; }
SLY4_SPU_INLINE __m128 vpow2(int e) { return _mm_castsi128_ps(vset(u32(e + 127) << 23)); }
SLY4_SPU_INLINE __m128i vto_s32_sat(__m128 v) {  // too small already converts to 0x80000000
    return blend(_mm_cvttps_epi32(v), vset(0x7FFFFFFFu), _mm_castps_si128(_mm_cmpnlt_ps(v, _mm_set1_ps(0x1p31f))));
}
SLY4_SPU_INLINE __m128i vto_u32_sat(__m128 v) {
    v = _mm_max_ps(v, _mm_setzero_ps());  // NaN gives the second operand
    const __m128 big = _mm_cmpge_ps(v, _mm_set1_ps(0x1p31f));
    const __m128i t = _mm_cvttps_epi32(_mm_sub_ps(v, _mm_and_ps(big, _mm_set1_ps(0x1p31f))));
    const __m128i r = _mm_xor_si128(t, _mm_and_si128(_mm_castps_si128(big), vset(0x80000000u)));
    return _mm_or_si128(r, _mm_castps_si128(_mm_cmpge_ps(v, _mm_set1_ps(0x1p32f))));
}
SLY4_SPU_INLINE __m128 vfrom_u32(__m128i v) {  // both halves are exact, so the sum rounds once
    const __m128 hi = _mm_mul_ps(_mm_cvtepi32_ps(_mm_srli_epi32(v, 16)), _mm_set1_ps(0x1p16f));
    return _mm_add_ps(hi, _mm_cvtepi32_ps(_mm_and_si128(v, vset(0xFFFFu))));
}
#define SPU_CONVERT(name, exponent, vector, ...) SPU_SEM(name, const int e = (exponent); \
    if (scale_fits(e)) { set_vq(RT, vector); return SpuStep::Ok; } \
    SpuReg r; for (int i = 3; i >= 0; --i) __VA_ARGS__; RT = r)
SPU_CONVERT(cflts, 173 - int(in.u8()), vto_s32_sat(_mm_mul_ps(_mm_castsi128_ps(vftz(vq(RA))), vpow2(e))),
            r.u32(i) = to_s32_sat(double(ftz(RA.f32(i))) * pow2(e)))
SPU_CONVERT(cfltu, 173 - int(in.u8()), vto_u32_sat(_mm_mul_ps(_mm_castsi128_ps(vftz(vq(RA))), vpow2(e))),
            r.u32(i) = to_u32_sat(double(ftz(RA.f32(i))) * pow2(e)))
SPU_CONVERT(csflt, int(in.u8()) - 155, vftz(_mm_castps_si128(_mm_mul_ps(_mm_cvtepi32_ps(vq(RA)), vpow2(e)))),
            r.f32(i) = ftz(float(double(s32(RA.u32(i))) * pow2(e))))
SPU_CONVERT(cuflt, int(in.u8()) - 155, vftz(_mm_castps_si128(_mm_mul_ps(vfrom_u32(vq(RA)), vpow2(e)))),
            r.f32(i) = ftz(float(double(RA.u32(i)) * pow2(e))))
#undef SPU_CONVERT

// FPSCR: kept as written (exception flags are not modelled).
SPU_SEM(fscrrd, for (int i = 0; i < 4; ++i) RT.u32(i) = c.fpscr[i])
SPU_SEM(fscrwr, for (int i = 0; i < 4; ++i) c.fpscr[i] = RA.u32(i))

// ---------------------------------------------------------------- double precision
// IEEE, denormals included (IeeeDoubles).
#define SPU_DOUBLES(name, expr) SPU_SEM(name, IeeeDoubles ieee; SpuReg r; for (int i = 1; i >= 0; --i) { \
    const double x = ieee.in(RA.f64(i)), y = ieee.in(RB.f64(i)), z = ieee.in(RT.f64(i)); (void)z; \
    r.f64(i) = ieee.out(dnan(expr)); } RT = r)
SPU_DOUBLES(dfa, x + y)
SPU_DOUBLES(dfs, x - y)
SPU_DOUBLES(dfm, x * y)
SPU_DOUBLES(dfma, std::fma(x, y, z))
SPU_DOUBLES(dfms, std::fma(x, y, -z))
SPU_DOUBLES(dfnms, -std::fma(x, y, -z))
SPU_DOUBLES(dfnma, -std::fma(x, y, z))
#undef SPU_DOUBLES

// fesd: the single in each even word becomes a double; frds: the reverse (odd words 0).
SPU_SEM(fesd, SpuReg r; for (int i = 0; i < 2; ++i) r.f64(i) = double(ftz(RA.f32(2 * i))); RT = r)
SPU_SEM(frds, IeeeDoubles ieee; SpuReg r{}; for (int i = 0; i < 2; ++i) r.f32(2 * i) = ftz(ieee.out(float(ieee.in(RA.f64(i))))); RT = r)

#define SPU_DCMP(name, cond) SPU_SEM(name, IeeeDoubles ieee; SpuReg r; for (int i = 1; i >= 0; --i) { \
    const double x = ieee.in(RA.f64(i)), y = ieee.in(RB.f64(i)); r.u64(i) = (cond) ? ~0ull : 0ull; } RT = r)
SPU_DCMP(dfceq, x == y)
SPU_DCMP(dfcgt, x > y)
SPU_DCMP(dfcmeq, std::fabs(x) == std::fabs(y))
SPU_DCMP(dfcmgt, std::fabs(x) > std::fabs(y))
#undef SPU_DCMP

// dftsv: test special value; I7 bits: 0x40 NaN, 0x20 +inf, 0x10 -inf, 0x08 +0, 0x04 -0,
// 0x02 +denormal, 0x01 -denormal. On the bits: DAZ would make a denormal compare as 0.
SLY4_SPU_INLINE bool dftsv_match(u64 v, u32 m) {
    const bool neg = v >> 63;
    const u64 e = (v >> 52) & 0x7FF, f = v & 0xFFFFFFFFFFFFFull;
    if (e == 0x7FF) return f ? (m & 0x40) : (m & (neg ? 0x10 : 0x20));
    if (e == 0) return f ? (m & (neg ? 0x01 : 0x02)) : (m & (neg ? 0x04 : 0x08));
    return false;
}
SPU_SEM(dftsv, SpuReg r; for (int i = 0; i < 2; ++i) r.u64(i) = dftsv_match(RA.u64(i), u32(in.i7()) & 0x7F) ? ~0ull : 0ull; RT = r)

}  // namespace sly4::spusem
