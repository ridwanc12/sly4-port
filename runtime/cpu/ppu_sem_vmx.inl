// VMX (AltiVec) + Cell lvlx/lvrx family semantics (see ppu_semantics.h).
//
// Every operation works on arrays in guest element order (element 0 first), converted
// from/to the byte-reversed Vec128 register layout. Floating point follows the VMX rules:
// round to nearest, no exceptions, NaN results are the first NaN operand made quiet
// (default 0x7FC00000), and with VSCR[NJ] (the PS3 default) denormal inputs and results
// are flushed to zero.
#pragma once

#include <cmath>
#include <limits>

#include <immintrin.h>

namespace sly4::sem {
inline namespace SLY4_SEM_SET {

namespace vmx {

using u8 = uint8_t;
using s8 = int8_t;
using u16 = uint16_t;
using s16 = int16_t;

template <class T>
struct Lanes {
    static constexpr int N = 16 / sizeof(T);
    T v[N];
    T& operator[](int i) { return v[i]; }
    const T& operator[](int i) const { return v[i]; }
};

// Guest element i lives in host lane N-1-i (see Vec128).
template <class T>
inline Lanes<T> get(const Vec128& x) {
    Lanes<T> r;
    for (int i = 0; i < Lanes<T>::N; ++i) std::memcpy(&r[i], x.b + (Lanes<T>::N - 1 - i) * sizeof(T), sizeof(T));
    return r;
}
template <class T>
inline Vec128 put(const Lanes<T>& l) {
    Vec128 x;
    for (int i = 0; i < Lanes<T>::N; ++i) std::memcpy(x.b + (Lanes<T>::N - 1 - i) * sizeof(T), &l[i], sizeof(T));
    return x;
}
template <class T, class F>
inline Vec128 map2(const Vec128& a, const Vec128& b, F f) {
    const Lanes<T> x = get<T>(a), y = get<T>(b);
    Lanes<T> r;
    for (int i = 0; i < Lanes<T>::N; ++i) r[i] = f(x[i], y[i]);
    return put(r);
}
template <class T>
inline T saturate(s64 v, bool& sat) {
    constexpr s64 lo = std::numeric_limits<T>::min(), hi = std::numeric_limits<T>::max();
    if (v < lo) { sat = true; return T(lo); }
    if (v > hi) { sat = true; return T(hi); }
    return T(v);
}

inline u32 fb(float f) { u32 u; std::memcpy(&u, &f, 4); return u; }
inline float bf(u32 u) { float f; std::memcpy(&f, &u, 4); return f; }
constexpr u32 kDefaultNaN = 0x7FC00000;

struct Flt {
    bool nj;
    // On the bits, because the thread may run with DAZ.
    float in(float x) const { return nj && !(fb(x) & 0x7F800000) ? bf(fb(x) & 0x80000000) : x; }
    float out(float x) const { return in(x); }
    static float quiet(float x) { return bf(fb(x) | 0x00400000); }
};

// Lane-wise float op, for the rare estimates and roundings.
template <class F>
inline Vec128 fmap1(const PPUContext& c, const Vec128& B, F f) {
    const Flt fl{(c.vscr & vscr::NJ) != 0};
    Lanes<u32> x = get<u32>(B);
    for (int i = 0; i < 4; ++i) {
        const float p = fl.in(bf(x[i]));
        if (std::isnan(p)) { x[i] = fb(Flt::quiet(p)); continue; }
        const float r = f(p);
        x[i] = std::isnan(r) ? kDefaultNaN : fb(fl.out(r));
    }
    return put(x);
}
template <class T>
inline T float_to_int_sat(float x, u32 scale, bool& sat) {
    if (std::isnan(x)) return 0;
    const double v = std::trunc(double(x) * std::ldexp(1.0, int(scale)));
    constexpr double lo = double(std::numeric_limits<T>::min()), hi = double(std::numeric_limits<T>::max());
    if (v < lo) { sat = true; return std::numeric_limits<T>::min(); }
    if (v > hi) { sat = true; return std::numeric_limits<T>::max(); }
    return T(v);
}
inline GuestAddr ea(const PPUContext& c, const Insn& in) { return ea_x(c, in); }

// The frequent operations work on the host vector, elements in reverse order. As loops over
// lanes they cost 50 to 400 host instructions each when Clang builds the generated code.
// tests/vectorcheck compares them with the lane by lane reference.
inline __m128i vi(const Vec128& x) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(x.b)); }
inline Vec128 iv(__m128i v) {
    Vec128 x;
    _mm_storeu_si128(reinterpret_cast<__m128i*>(x.b), v);
    return x;
}
inline __m128i set1(u32 v) { return _mm_set1_epi32(int(v)); }
inline __m128 fv(__m128i v) { return _mm_castsi128_ps(v); }
inline __m128i vf(__m128 v) { return _mm_castps_si128(v); }
inline __m128i pick(__m128i no, __m128i yes, __m128i mask) { return _mm_blendv_epi8(no, yes, mask); }
// Exponent 0 keeps only the sign.
inline __m128i flush(__m128i v) {
    const __m128i zero = _mm_cmpeq_epi32(_mm_and_si128(v, set1(0x7F800000u)), _mm_setzero_si128());
    return _mm_andnot_si128(_mm_and_si128(zero, set1(0x7FFFFFFFu)), v);
}
inline __m128i flushed(const PPUContext& c, const Vec128& x) { return (c.vscr & vscr::NJ) ? flush(vi(x)) : vi(x); }
// The operand of an operation that DAZ covers.
inline __m128i finput(const PPUContext& c, const Vec128& x) { return kHostFloats ? vi(x) : flushed(c, x); }
// A NaN result becomes the default NaN, or the first NaN of the operands (given last to first), quieted.
template <class... V>
inline Vec128 fresult(const PPUContext& c, __m128 r, V... operands) {
    const __m128 nan = _mm_cmpunord_ps(r, r);
    __m128i v = !kHostFloats && (c.vscr & vscr::NJ) ? flush(vf(r)) : vf(r);
    if (_mm_movemask_ps(nan)) [[unlikely]] {
        v = pick(v, set1(kDefaultNaN), vf(nan));
        ((v = pick(v, _mm_or_si128(operands, set1(0x00400000u)), vf(_mm_cmpunord_ps(fv(operands), fv(operands))))), ...);
    }
    return iv(v);
}
// A quadword of guest memory: the byte order is reversed (see Vec128).
inline __m128i reverse_bytes(__m128i v) {
    return _mm_shuffle_epi8(v, _mm_setr_epi8(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0));
}
inline __m128i load(const GuestMemory& mem, GuestAddr e) {
    return reverse_bytes(_mm_loadu_si128(reinterpret_cast<const __m128i*>(mem.host(e))));
}
inline void store(GuestMemory& mem, GuestAddr e, const Vec128& x) {
    _mm_storeu_si128(reinterpret_cast<__m128i*>(mem.host(e)), reverse_bytes(vi(x)));
}
// pshufb masks for shifts by whole bytes.
alignas(16) inline constexpr u8 kByteShift[48] = {
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0,    1,    2,    3,    4,    5,    6,    7,    8,    9,    10,   11,   12,   13,   14,   15,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
// Toward guest element 0 by `n` bytes (-16 to 16), zero fill.
inline __m128i shift_bytes(__m128i v, int n) {
    return _mm_shuffle_epi8(v, _mm_loadu_si128(reinterpret_cast<const __m128i*>(kByteShift + 16 - n)));
}
// Compare result (each element all ones or zero) to vD; Rc sets CR6 (all true: 8, all false: 2).
inline void compare(PPUContext& c, const Insn& in, const Vec128& res) {
    c.vr[in.rd()] = res;
    if (in.vc_rc()) {
        const int mask = _mm_movemask_epi8(vi(res));
        c.set_crf(6, (mask == 0xFFFF ? 8u : 0u) | (mask == 0 ? 2u : 0u));
    }
}

}  // namespace vmx

// SLY4_VSEM(name, statements...): like SLY4_SEM, with A/B/C = vA/vB/vC values, v = the
// VR file, and `sat` merged into VSCR[SAT] at the end.
#define SLY4_VSEM(name, ...)                                                                     \
    template <>                                                                                  \
    inline PpuStep op<Op::name>(PPUContext & c, GuestMemory & mem, Insn in) {                   \
        using namespace vmx;                                                                     \
        [[maybe_unused]] const u32 d = in.rd(), a = in.ra(), b = in.rb();                       \
        [[maybe_unused]] Vec128* const v = c.vr;                                                \
        [[maybe_unused]] const Vec128 A = v[a], B = v[b], C = v[in.rc()];                       \
        [[maybe_unused]] bool sat = false;                                                      \
        (void)mem;                                                                               \
        __VA_ARGS__;                                                                             \
        if (sat) c.vscr |= vscr::SAT;                                                            \
        return PpuStep::Ok;                                                                      \
    }

// ---------------- loads / stores
// element loads read the whole aligned quadword, as the hardware does (RPCS3)
SLY4_VSEM(lvx, v[d] = iv(load(mem, ea(c, in) & ~15u)))
SLY4_VSEM(lvxl, v[d] = iv(load(mem, ea(c, in) & ~15u)))
SLY4_VSEM(lvebx, v[d] = iv(load(mem, ea(c, in) & ~15u)))
SLY4_VSEM(lvehx, v[d] = iv(load(mem, ea(c, in) & ~15u)))
SLY4_VSEM(lvewx, v[d] = iv(load(mem, ea(c, in) & ~15u)))
SLY4_VSEM(stvx, store(mem, ea(c, in) & ~15u, v[d]))
SLY4_VSEM(stvxl, store(mem, ea(c, in) & ~15u, v[d]))
SLY4_VSEM(stvebx, const GuestAddr e = ea(c, in); mem.write<u8>(e, get<u8>(v[d])[e & 15]))
SLY4_VSEM(stvehx, const GuestAddr e = ea(c, in) & ~1u; mem.write<u16>(e, get<u16>(v[d])[(e & 15) / 2]))
SLY4_VSEM(stvewx, const GuestAddr e = ea(c, in) & ~3u; mem.write<u32>(e, get<u32>(v[d])[(e & 15) / 4]))
SLY4_VSEM(lvsl, const u32 sh = ea(c, in) & 15; Lanes<u8> r; for (int i = 0; i < 16; ++i) r[i] = u8(sh + i);
          v[d] = put(r))
SLY4_VSEM(lvsr, const u32 sh = ea(c, in) & 15; Lanes<u8> r; for (int i = 0; i < 16; ++i) r[i] = u8(16 - sh + i);
          v[d] = put(r))
// Cell: bytes from EA to the end of its block, left-justified / from the block start up
// to EA, right-justified; zero fill.
#define SLY4_LVLX(name)                                                                          \
    SLY4_VSEM(name, const GuestAddr e = ea(c, in);                                               \
              v[d] = iv(shift_bytes(load(mem, e & ~15u), int(e & 15))))
#define SLY4_LVRX(name)                                                                          \
    SLY4_VSEM(name, const GuestAddr e = ea(c, in);                                               \
              v[d] = iv(shift_bytes(load(mem, e & ~15u), int(e & 15) - 16)))
#define SLY4_STVLX(name)                                                                         \
    SLY4_VSEM(name, const GuestAddr e = ea(c, in), off = e & 15; const Lanes<u8> s = get<u8>(v[d]); \
              for (u32 i = 0; i < 16 - off; ++i) mem.write<u8>(e + i, s[i]))
#define SLY4_STVRX(name)                                                                         \
    SLY4_VSEM(name, const GuestAddr e = ea(c, in), off = e & 15, blk = e & ~15u;                \
              const Lanes<u8> s = get<u8>(v[d]);                                                 \
              for (u32 i = 0; i < off; ++i) mem.write<u8>(blk + i, s[16 - off + i]))
SLY4_LVLX(lvlx)
SLY4_LVLX(lvlxl)
SLY4_LVRX(lvrx)
SLY4_LVRX(lvrxl)
SLY4_STVLX(stvlx)
SLY4_STVLX(stvlxl)
SLY4_STVRX(stvrx)
SLY4_STVRX(stvrxl)
#undef SLY4_LVLX
#undef SLY4_LVRX
#undef SLY4_STVLX
#undef SLY4_STVRX

// ---------------- VSCR
SLY4_VSEM(mfvscr, Lanes<u32> r{}; r[3] = c.vscr; v[d] = put(r))
SLY4_VSEM(mtvscr, c.vscr = get<u32>(B)[3] & (vscr::NJ | vscr::SAT))

// ---------------- logical, select, permute
SLY4_VSEM(vand, v[d] = iv(_mm_and_si128(vi(A), vi(B))))
SLY4_VSEM(vandc, v[d] = iv(_mm_andnot_si128(vi(B), vi(A))))
SLY4_VSEM(vor, v[d] = iv(_mm_or_si128(vi(A), vi(B))))
SLY4_VSEM(vxor, v[d] = iv(_mm_xor_si128(vi(A), vi(B))))
SLY4_VSEM(vnor, v[d] = iv(_mm_xor_si128(_mm_or_si128(vi(A), vi(B)), set1(~0u))))
SLY4_VSEM(vsel, v[d] = iv(_mm_or_si128(_mm_and_si128(vi(C), vi(B)), _mm_andnot_si128(vi(C), vi(A)))))
SLY4_VSEM(vperm, const __m128i s = vi(C), k = _mm_xor_si128(_mm_and_si128(s, _mm_set1_epi8(15)), _mm_set1_epi8(15));
          v[d] = iv(pick(_mm_shuffle_epi8(vi(A), k), _mm_shuffle_epi8(vi(B), k), _mm_slli_epi16(s, 3))))
SLY4_VSEM(vsldoi, v[d] = iv(_mm_or_si128(shift_bytes(vi(A), int(in.vshb())), shift_bytes(vi(B), int(in.vshb()) - 16))))

// ---------------- integer add/sub (modulo, carry, saturating)
SLY4_VSEM(vaddubm, v[d] = iv(_mm_add_epi8(vi(A), vi(B))))
SLY4_VSEM(vadduhm, v[d] = iv(_mm_add_epi16(vi(A), vi(B))))
SLY4_VSEM(vadduwm, v[d] = iv(_mm_add_epi32(vi(A), vi(B))))
SLY4_VSEM(vsububm, v[d] = iv(_mm_sub_epi8(vi(A), vi(B))))
SLY4_VSEM(vsubuhm, v[d] = iv(_mm_sub_epi16(vi(A), vi(B))))
SLY4_VSEM(vsubuwm, v[d] = iv(_mm_sub_epi32(vi(A), vi(B))))
SLY4_VSEM(vaddcuw, v[d] = map2<u32>(A, B, [](u32 x, u32 y) { return u32((u64(x) + y) >> 32); }))
SLY4_VSEM(vsubcuw, v[d] = map2<u32>(A, B, [](u32 x, u32 y) { return u32(x >= y); }))
SLY4_VSEM(vaddubs, v[d] = map2<u8>(A, B, [&](u8 x, u8 y) { return saturate<u8>(s64(x) + y, sat); }))
SLY4_VSEM(vadduhs, v[d] = map2<u16>(A, B, [&](u16 x, u16 y) { return saturate<u16>(s64(x) + y, sat); }))
SLY4_VSEM(vadduws, v[d] = map2<u32>(A, B, [&](u32 x, u32 y) { return saturate<u32>(s64(x) + y, sat); }))
SLY4_VSEM(vaddsbs, v[d] = map2<u8>(A, B, [&](u8 x, u8 y) { return u8(saturate<s8>(s64(s8(x)) + s8(y), sat)); }))
SLY4_VSEM(vaddshs, v[d] = map2<u16>(A, B, [&](u16 x, u16 y) { return u16(saturate<s16>(s64(s16(x)) + s16(y), sat)); }))
SLY4_VSEM(vaddsws, v[d] = map2<u32>(A, B, [&](u32 x, u32 y) { return u32(saturate<s32>(s64(s32(x)) + s32(y), sat)); }))
SLY4_VSEM(vsububs, v[d] = map2<u8>(A, B, [&](u8 x, u8 y) { return saturate<u8>(s64(x) - y, sat); }))
SLY4_VSEM(vsubuhs, v[d] = map2<u16>(A, B, [&](u16 x, u16 y) { return saturate<u16>(s64(x) - y, sat); }))
SLY4_VSEM(vsubuws, v[d] = map2<u32>(A, B, [&](u32 x, u32 y) { return saturate<u32>(s64(x) - y, sat); }))
SLY4_VSEM(vsubsbs, v[d] = map2<u8>(A, B, [&](u8 x, u8 y) { return u8(saturate<s8>(s64(s8(x)) - s8(y), sat)); }))
SLY4_VSEM(vsubshs, v[d] = map2<u16>(A, B, [&](u16 x, u16 y) { return u16(saturate<s16>(s64(s16(x)) - s16(y), sat)); }))
SLY4_VSEM(vsubsws, v[d] = map2<u32>(A, B, [&](u32 x, u32 y) { return u32(saturate<s32>(s64(s32(x)) - s32(y), sat)); }))

// ---------------- max / min / average
SLY4_VSEM(vmaxub, v[d] = iv(_mm_max_epu8(vi(A), vi(B))))
SLY4_VSEM(vmaxuh, v[d] = map2<u16>(A, B, [](u16 x, u16 y) { return x > y ? x : y; }))
SLY4_VSEM(vmaxuw, v[d] = iv(_mm_max_epu32(vi(A), vi(B))))
SLY4_VSEM(vmaxsb, v[d] = map2<u8>(A, B, [](u8 x, u8 y) { return s8(x) > s8(y) ? x : y; }))
SLY4_VSEM(vmaxsh, v[d] = iv(_mm_max_epi16(vi(A), vi(B))))
SLY4_VSEM(vmaxsw, v[d] = iv(_mm_max_epi32(vi(A), vi(B))))
SLY4_VSEM(vminub, v[d] = iv(_mm_min_epu8(vi(A), vi(B))))
SLY4_VSEM(vminuh, v[d] = map2<u16>(A, B, [](u16 x, u16 y) { return x < y ? x : y; }))
SLY4_VSEM(vminuw, v[d] = iv(_mm_min_epu32(vi(A), vi(B))))
SLY4_VSEM(vminsb, v[d] = map2<u8>(A, B, [](u8 x, u8 y) { return s8(x) < s8(y) ? x : y; }))
SLY4_VSEM(vminsh, v[d] = iv(_mm_min_epi16(vi(A), vi(B))))
SLY4_VSEM(vminsw, v[d] = iv(_mm_min_epi32(vi(A), vi(B))))
SLY4_VSEM(vavgub, v[d] = map2<u8>(A, B, [](u8 x, u8 y) { return u8((u32(x) + y + 1) >> 1); }))
SLY4_VSEM(vavguh, v[d] = map2<u16>(A, B, [](u16 x, u16 y) { return u16((u32(x) + y + 1) >> 1); }))
SLY4_VSEM(vavguw, v[d] = map2<u32>(A, B, [](u32 x, u32 y) { return u32((u64(x) + y + 1) >> 1); }))
SLY4_VSEM(vavgsb, v[d] = map2<u8>(A, B, [](u8 x, u8 y) { return u8((s32(s8(x)) + s8(y) + 1) >> 1); }))
SLY4_VSEM(vavgsh, v[d] = map2<u16>(A, B, [](u16 x, u16 y) { return u16((s32(s16(x)) + s16(y) + 1) >> 1); }))
SLY4_VSEM(vavgsw, v[d] = map2<u32>(A, B, [](u32 x, u32 y) { return u32((s64(s32(x)) + s32(y) + 1) >> 1); }))

// ---------------- shifts and rotates (element-wise, count modulo element width)
// One count for all elements (a splat) is the usual case.
template <class V, class F>
inline Vec128 shift32(const Vec128& A, const Vec128& B, V all, F each) {
    using namespace vmx;
    const __m128i n = _mm_and_si128(vi(B), set1(31));
    if (_mm_movemask_epi8(_mm_cmpeq_epi32(n, _mm_shuffle_epi32(n, 0))) == 0xFFFF) [[likely]]
        return iv(all(vi(A), _mm_cvtsi32_si128(_mm_cvtsi128_si32(n))));
    return map2<u32>(A, B, each);
}
SLY4_VSEM(vrlb, v[d] = map2<u8>(A, B, [](u8 x, u8 y) { const u32 n = y & 7; return u8((x << n) | (x >> ((8 - n) & 7))); }))
SLY4_VSEM(vrlh, v[d] = map2<u16>(A, B, [](u16 x, u16 y) { const u32 n = y & 15; return u16((x << n) | (x >> ((16 - n) & 15))); }))
SLY4_VSEM(vrlw, v[d] = map2<u32>(A, B, [](u32 x, u32 y) { const u32 n = y & 31; return n ? (x << n) | (x >> (32 - n)) : x; }))
SLY4_VSEM(vslb, v[d] = map2<u8>(A, B, [](u8 x, u8 y) { return u8(x << (y & 7)); }))
SLY4_VSEM(vslh, v[d] = map2<u16>(A, B, [](u16 x, u16 y) { return u16(x << (y & 15)); }))
SLY4_VSEM(vslw, v[d] = shift32(A, B, [](__m128i x, __m128i n) { return _mm_sll_epi32(x, n); },
                                [](u32 x, u32 y) { return x << (y & 31); }))
SLY4_VSEM(vsrb, v[d] = map2<u8>(A, B, [](u8 x, u8 y) { return u8(x >> (y & 7)); }))
SLY4_VSEM(vsrh, v[d] = map2<u16>(A, B, [](u16 x, u16 y) { return u16(x >> (y & 15)); }))
SLY4_VSEM(vsrw, v[d] = shift32(A, B, [](__m128i x, __m128i n) { return _mm_srl_epi32(x, n); },
                                [](u32 x, u32 y) { return x >> (y & 31); }))
SLY4_VSEM(vsrab, v[d] = map2<u8>(A, B, [](u8 x, u8 y) { return u8(s8(x) >> (y & 7)); }))
SLY4_VSEM(vsrah, v[d] = map2<u16>(A, B, [](u16 x, u16 y) { return u16(s16(x) >> (y & 15)); }))
SLY4_VSEM(vsraw, v[d] = shift32(A, B, [](__m128i x, __m128i n) { return _mm_sra_epi32(x, n); },
                                [](u32 x, u32 y) { return u32(s32(x) >> (y & 31)); }))
// whole-register shifts: by 0..7 bits (vsl/vsr) or by octets (vslo/vsro), from vB's last byte
SLY4_VSEM(vsl, const u32 n = get<u8>(B)[15] & 7; const Lanes<u8> x = get<u8>(A); Lanes<u8> r;
          for (int i = 0; i < 16; ++i) r[i] = u8((x[i] << n) | (i < 15 && n ? x[i + 1] >> (8 - n) : 0)); v[d] = put(r))
SLY4_VSEM(vsr, const u32 n = get<u8>(B)[15] & 7; const Lanes<u8> x = get<u8>(A); Lanes<u8> r;
          for (int i = 0; i < 16; ++i) r[i] = u8((x[i] >> n) | (i > 0 && n ? x[i - 1] << (8 - n) : 0)); v[d] = put(r))
SLY4_VSEM(vslo, v[d] = iv(shift_bytes(vi(A), int((B.b[0] >> 3) & 15))))
SLY4_VSEM(vsro, v[d] = iv(shift_bytes(vi(A), -int((B.b[0] >> 3) & 15))))

// ---------------- merge, splat, pack, unpack
SLY4_VSEM(vmrghb, v[d] = iv(_mm_unpackhi_epi8(vi(B), vi(A))))
SLY4_VSEM(vmrglb, v[d] = iv(_mm_unpacklo_epi8(vi(B), vi(A))))
SLY4_VSEM(vmrghh, v[d] = iv(_mm_unpackhi_epi16(vi(B), vi(A))))
SLY4_VSEM(vmrglh, v[d] = iv(_mm_unpacklo_epi16(vi(B), vi(A))))
SLY4_VSEM(vmrghw, v[d] = iv(_mm_unpackhi_epi32(vi(B), vi(A))))
SLY4_VSEM(vmrglw, v[d] = iv(_mm_unpacklo_epi32(vi(B), vi(A))))
SLY4_VSEM(vspltb, v[d] = iv(_mm_set1_epi8(char(B.b[15 - (in.vuimm() & 15)]))))
SLY4_VSEM(vsplth, u16 e; std::memcpy(&e, B.b + 14 - 2 * (in.vuimm() & 7), 2); v[d] = iv(_mm_set1_epi16(short(e))))
SLY4_VSEM(vspltw, u32 e; std::memcpy(&e, B.b + 12 - 4 * (in.vuimm() & 3), 4); v[d] = iv(set1(e)))
SLY4_VSEM(vspltisb, v[d] = iv(_mm_set1_epi8(char(in.vsimm()))))
SLY4_VSEM(vspltish, v[d] = iv(_mm_set1_epi16(short(in.vsimm()))))
SLY4_VSEM(vspltisw, v[d] = iv(_mm_set1_epi32(in.vsimm())))

// pack halfwords -> bytes: kind 0 modulo, 1 unsigned sat, 2 signed->unsigned sat, 3 signed sat
inline Vec128 pack16(const Vec128& A, const Vec128& B, int kind, bool& sat) {
    using namespace vmx;
    const Lanes<u16> x = get<u16>(A), y = get<u16>(B);
    Lanes<u8> r;
    for (int i = 0; i < 16; ++i) {
        const u16 e = i < 8 ? x[i] : y[i - 8];
        r[i] = kind == 0 ? u8(e) : kind == 1 ? saturate<u8>(e, sat) : kind == 2 ? saturate<u8>(s16(e), sat)
                                                                          : u8(saturate<s8>(s16(e), sat));
    }
    return put(r);
}
inline Vec128 pack32(const Vec128& A, const Vec128& B, int kind, bool& sat) {
    using namespace vmx;
    const Lanes<u32> x = get<u32>(A), y = get<u32>(B);
    Lanes<u16> r;
    for (int i = 0; i < 8; ++i) {
        const u32 e = i < 4 ? x[i] : y[i - 4];
        r[i] = kind == 0 ? u16(e) : kind == 1 ? saturate<u16>(e, sat) : kind == 2 ? saturate<u16>(s32(e), sat)
                                                                            : u16(saturate<s16>(s32(e), sat));
    }
    return put(r);
}
SLY4_VSEM(vpkuhum, v[d] = pack16(A, B, 0, sat))
SLY4_VSEM(vpkuhus, v[d] = pack16(A, B, 1, sat))
SLY4_VSEM(vpkshus, v[d] = pack16(A, B, 2, sat))
SLY4_VSEM(vpkshss, v[d] = pack16(A, B, 3, sat))
SLY4_VSEM(vpkuwum, v[d] = pack32(A, B, 0, sat))
SLY4_VSEM(vpkuwus, v[d] = pack32(A, B, 1, sat))
SLY4_VSEM(vpkswus, v[d] = pack32(A, B, 2, sat))
SLY4_VSEM(vpkswss, v[d] = pack32(A, B, 3, sat))
SLY4_VSEM(vpkpx, const Lanes<u32> x = get<u32>(A), y = get<u32>(B); Lanes<u16> r;
          for (int i = 0; i < 8; ++i) {
              const u32 e = i < 4 ? x[i] : y[i - 4];
              r[i] = u16(((e >> 9) & 0x8000) | ((e >> 9) & 0x7C00) | ((e >> 6) & 0x03E0) | ((e >> 3) & 0x001F));
          } v[d] = put(r))
SLY4_VSEM(vupkhsb, const Lanes<u8> x = get<u8>(B); Lanes<u16> r; for (int i = 0; i < 8; ++i) r[i] = u16(s16(s8(x[i])));
          v[d] = put(r))
SLY4_VSEM(vupklsb, const Lanes<u8> x = get<u8>(B); Lanes<u16> r; for (int i = 0; i < 8; ++i) r[i] = u16(s16(s8(x[8 + i])));
          v[d] = put(r))
SLY4_VSEM(vupkhsh, const Lanes<u16> x = get<u16>(B); Lanes<u32> r; for (int i = 0; i < 4; ++i) r[i] = u32(s32(s16(x[i])));
          v[d] = put(r))
SLY4_VSEM(vupklsh, const Lanes<u16> x = get<u16>(B); Lanes<u32> r;
          for (int i = 0; i < 4; ++i) r[i] = u32(s32(s16(x[4 + i]))); v[d] = put(r))
inline Vec128 unpack_pixel(const Vec128& B, int base) {
    using namespace vmx;
    const Lanes<u16> x = get<u16>(B);
    Lanes<u32> r;
    for (int i = 0; i < 4; ++i) {
        const u16 p = x[base + i];
        r[i] = ((p & 0x8000) ? 0xFF000000u : 0) | (u32((p >> 10) & 31) << 16) | (u32((p >> 5) & 31) << 8) | u32(p & 31);
    }
    return put(r);
}
SLY4_VSEM(vupkhpx, v[d] = unpack_pixel(B, 0))
SLY4_VSEM(vupklpx, v[d] = unpack_pixel(B, 4))

// ---------------- multiply / multiply-sum / sum
SLY4_VSEM(vmuleub, const Lanes<u8> x = get<u8>(A), y = get<u8>(B); Lanes<u16> r;
          for (int i = 0; i < 8; ++i) r[i] = u16(u32(x[2 * i]) * y[2 * i]); v[d] = put(r))
SLY4_VSEM(vmuloub, const Lanes<u8> x = get<u8>(A), y = get<u8>(B); Lanes<u16> r;
          for (int i = 0; i < 8; ++i) r[i] = u16(u32(x[2 * i + 1]) * y[2 * i + 1]); v[d] = put(r))
SLY4_VSEM(vmulesb, const Lanes<u8> x = get<u8>(A), y = get<u8>(B); Lanes<u16> r;
          for (int i = 0; i < 8; ++i) r[i] = u16(s32(s8(x[2 * i])) * s8(y[2 * i])); v[d] = put(r))
SLY4_VSEM(vmulosb, const Lanes<u8> x = get<u8>(A), y = get<u8>(B); Lanes<u16> r;
          for (int i = 0; i < 8; ++i) r[i] = u16(s32(s8(x[2 * i + 1])) * s8(y[2 * i + 1])); v[d] = put(r))
SLY4_VSEM(vmuleuh, const Lanes<u16> x = get<u16>(A), y = get<u16>(B); Lanes<u32> r;
          for (int i = 0; i < 4; ++i) r[i] = u32(x[2 * i]) * y[2 * i]; v[d] = put(r))
SLY4_VSEM(vmulouh, const Lanes<u16> x = get<u16>(A), y = get<u16>(B); Lanes<u32> r;
          for (int i = 0; i < 4; ++i) r[i] = u32(x[2 * i + 1]) * y[2 * i + 1]; v[d] = put(r))
SLY4_VSEM(vmulesh, const Lanes<u16> x = get<u16>(A), y = get<u16>(B); Lanes<u32> r;
          for (int i = 0; i < 4; ++i) r[i] = u32(s32(s16(x[2 * i])) * s16(y[2 * i])); v[d] = put(r))
SLY4_VSEM(vmulosh, const Lanes<u16> x = get<u16>(A), y = get<u16>(B); Lanes<u32> r;
          for (int i = 0; i < 4; ++i) r[i] = u32(s32(s16(x[2 * i + 1])) * s16(y[2 * i + 1])); v[d] = put(r))
SLY4_VSEM(vmhaddshs, const Lanes<u16> x = get<u16>(A), y = get<u16>(B), z = get<u16>(C); Lanes<u16> r;
          for (int i = 0; i < 8; ++i) r[i] = u16(saturate<s16>(((s32(s16(x[i])) * s16(y[i])) >> 15) + s16(z[i]), sat));
          v[d] = put(r))
SLY4_VSEM(vmhraddshs, const Lanes<u16> x = get<u16>(A), y = get<u16>(B), z = get<u16>(C); Lanes<u16> r;
          for (int i = 0; i < 8; ++i)
              r[i] = u16(saturate<s16>(((s32(s16(x[i])) * s16(y[i]) + 0x4000) >> 15) + s16(z[i]), sat));
          v[d] = put(r))
SLY4_VSEM(vmladduhm, const Lanes<u16> x = get<u16>(A), y = get<u16>(B), z = get<u16>(C); Lanes<u16> r;
          for (int i = 0; i < 8; ++i) r[i] = u16(u32(x[i]) * y[i] + z[i]); v[d] = put(r))
SLY4_VSEM(vmsumubm, const Lanes<u8> x = get<u8>(A), y = get<u8>(B); const Lanes<u32> z = get<u32>(C); Lanes<u32> r;
          for (int i = 0; i < 4; ++i) { s64 s = z[i]; for (int k = 0; k < 4; ++k) s += s64(x[4 * i + k]) * y[4 * i + k];
                                        r[i] = u32(s); } v[d] = put(r))
SLY4_VSEM(vmsummbm, const Lanes<u8> x = get<u8>(A), y = get<u8>(B); const Lanes<u32> z = get<u32>(C); Lanes<u32> r;
          for (int i = 0; i < 4; ++i) { s64 s = z[i]; for (int k = 0; k < 4; ++k) s += s64(s8(x[4 * i + k])) * y[4 * i + k];
                                        r[i] = u32(s); } v[d] = put(r))
// halfword multiply-sum: kind 0 uhm, 1 uhs, 2 shm, 3 shs
inline Vec128 msum16(const Vec128& A, const Vec128& B, const Vec128& C, int kind, bool& sat) {
    using namespace vmx;
    const Lanes<u16> x = get<u16>(A), y = get<u16>(B);
    const Lanes<u32> z = get<u32>(C);
    const bool sgn = kind >= 2;
    Lanes<u32> r;
    for (int i = 0; i < 4; ++i) {
        s64 s = sgn ? s64(s32(z[i])) : s64(z[i]);
        for (int k = 0; k < 2; ++k)
            s += sgn ? s64(s16(x[2 * i + k])) * s16(y[2 * i + k]) : s64(x[2 * i + k]) * y[2 * i + k];
        r[i] = kind == 1 ? saturate<u32>(s, sat) : kind == 3 ? u32(saturate<s32>(s, sat)) : u32(s);
    }
    return put(r);
}
SLY4_VSEM(vmsumuhm, v[d] = msum16(A, B, C, 0, sat))
SLY4_VSEM(vmsumuhs, v[d] = msum16(A, B, C, 1, sat))
SLY4_VSEM(vmsumshm, v[d] = msum16(A, B, C, 2, sat))
SLY4_VSEM(vmsumshs, v[d] = msum16(A, B, C, 3, sat))
SLY4_VSEM(vsum4ubs, const Lanes<u32> y = get<u32>(B); const Lanes<u8> x = get<u8>(A); Lanes<u32> r;
          for (int i = 0; i < 4; ++i) { s64 s = s64(y[i]); for (int k = 0; k < 4; ++k) s += x[4 * i + k];
                                        r[i] = saturate<u32>(s, sat); } v[d] = put(r))
SLY4_VSEM(vsum4sbs, const Lanes<u32> y = get<u32>(B); const Lanes<u8> x = get<u8>(A); Lanes<u32> r;
          for (int i = 0; i < 4; ++i) { s64 s = s32(y[i]); for (int k = 0; k < 4; ++k) s += s8(x[4 * i + k]);
                                        r[i] = u32(saturate<s32>(s, sat)); } v[d] = put(r))
SLY4_VSEM(vsum4shs, const Lanes<u32> y = get<u32>(B); const Lanes<u16> x = get<u16>(A); Lanes<u32> r;
          for (int i = 0; i < 4; ++i) r[i] = u32(saturate<s32>(s32(y[i]) + s64(s16(x[2 * i])) + s16(x[2 * i + 1]), sat));
          v[d] = put(r))
SLY4_VSEM(vsum2sws, const Lanes<u32> x = get<u32>(A), y = get<u32>(B); Lanes<u32> r{};
          for (int i = 0; i < 2; ++i)
              r[2 * i + 1] = u32(saturate<s32>(s64(s32(x[2 * i])) + s32(x[2 * i + 1]) + s32(y[2 * i + 1]), sat));
          v[d] = put(r))
SLY4_VSEM(vsumsws, const Lanes<u32> x = get<u32>(A), y = get<u32>(B); Lanes<u32> r{}; s64 s = s32(y[3]);
          for (int i = 0; i < 4; ++i) s += s32(x[i]); r[3] = u32(saturate<s32>(s, sat)); v[d] = put(r))

// ---------------- integer compares
SLY4_VSEM(vcmpequb, compare(c, in, iv(_mm_cmpeq_epi8(vi(A), vi(B)))))
SLY4_VSEM(vcmpequh, compare(c, in, iv(_mm_cmpeq_epi16(vi(A), vi(B)))))
SLY4_VSEM(vcmpequw, compare(c, in, iv(_mm_cmpeq_epi32(vi(A), vi(B)))))
SLY4_VSEM(vcmpgtub, const __m128i top = _mm_set1_epi8(char(0x80));
          compare(c, in, iv(_mm_cmpgt_epi8(_mm_xor_si128(vi(A), top), _mm_xor_si128(vi(B), top)))))
SLY4_VSEM(vcmpgtuh, const __m128i top = _mm_set1_epi16(short(0x8000));
          compare(c, in, iv(_mm_cmpgt_epi16(_mm_xor_si128(vi(A), top), _mm_xor_si128(vi(B), top)))))
SLY4_VSEM(vcmpgtuw, const __m128i top = set1(0x80000000u);
          compare(c, in, iv(_mm_cmpgt_epi32(_mm_xor_si128(vi(A), top), _mm_xor_si128(vi(B), top)))))
SLY4_VSEM(vcmpgtsb, compare(c, in, iv(_mm_cmpgt_epi8(vi(A), vi(B)))))
SLY4_VSEM(vcmpgtsh, compare(c, in, iv(_mm_cmpgt_epi16(vi(A), vi(B)))))
SLY4_VSEM(vcmpgtsw, compare(c, in, iv(_mm_cmpgt_epi32(vi(A), vi(B)))))

// ---------------- floating point
SLY4_VSEM(vaddfp, const __m128i x = finput(c, A), y = finput(c, B); v[d] = fresult(c, _mm_add_ps(fv(x), fv(y)), y, x))
SLY4_VSEM(vsubfp, const __m128i x = finput(c, A), y = finput(c, B); v[d] = fresult(c, _mm_sub_ps(fv(x), fv(y)), y, x))
// Equal operands differ at most in the sign of zero: max keeps +0, min keeps -0.
inline Vec128 fminmax(const PPUContext& c, const Vec128& A, const Vec128& B, bool max) {
    using namespace vmx;
    const __m128i x = flushed(c, A), y = flushed(c, B);
    const __m128i first = vf(max ? _mm_cmpgt_ps(fv(x), fv(y)) : _mm_cmplt_ps(fv(x), fv(y)));
    const __m128i same = max ? _mm_and_si128(x, y) : _mm_or_si128(x, y);
    const __m128i r = pick(pick(y, x, first), same, vf(_mm_cmpeq_ps(fv(x), fv(y))));
    const __m128i nan = vf(_mm_cmpunord_ps(fv(x), fv(y)));
    return fresult(c, fv(_mm_or_si128(r, _mm_and_si128(nan, set1(kDefaultNaN)))), y, x);
}
SLY4_VSEM(vmaxfp, v[d] = fminmax(c, A, B, true))
SLY4_VSEM(vminfp, v[d] = fminmax(c, A, B, false))
SLY4_VSEM(vmaddfp, const __m128i x = finput(c, A), y = finput(c, B), z = finput(c, C);
          v[d] = fresult(c, _mm_fmadd_ps(fv(x), fv(z), fv(y)), z, y, x))
SLY4_VSEM(vnmsubfp, const __m128i x = finput(c, A), y = finput(c, B), z = finput(c, C);
          v[d] = fresult(c, _mm_xor_ps(_mm_fmsub_ps(fv(x), fv(z), fv(y)), fv(set1(0x80000000u))), z, y, x))
SLY4_VSEM(vrefp, const __m128i y = finput(c, B); v[d] = fresult(c, _mm_div_ps(_mm_set1_ps(1.0f), fv(y)), y))
SLY4_VSEM(vrsqrtefp, const __m128i y = finput(c, B);
          v[d] = fresult(c, _mm_div_ps(_mm_set1_ps(1.0f), _mm_sqrt_ps(fv(y))), y))
SLY4_VSEM(vexptefp, v[d] = fmap1(c, B, [](float x) { return std::exp2(x); }))
SLY4_VSEM(vlogefp, v[d] = fmap1(c, B, [](float x) { return std::log2(x); }))
SLY4_VSEM(vrfin, v[d] = fmap1(c, B, [](float x) { return std::nearbyint(x); }))
SLY4_VSEM(vrfiz, v[d] = fmap1(c, B, [](float x) { return std::trunc(x); }))
SLY4_VSEM(vrfip, v[d] = fmap1(c, B, [](float x) { return std::ceil(x); }))
SLY4_VSEM(vrfim, v[d] = fmap1(c, B, [](float x) { return std::floor(x); }))
SLY4_VSEM(vcfux, const __m128i hi = _mm_srli_epi32(vi(B), 16), lo = _mm_and_si128(vi(B), set1(0xFFFF));  // both exact: one rounding
          const __m128 sum = _mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(hi), _mm_set1_ps(65536.0f)), _mm_cvtepi32_ps(lo));
          v[d] = iv(vf(_mm_mul_ps(sum, fv(set1((127 - in.vuimm()) << 23))))))
SLY4_VSEM(vcfsx, v[d] = iv(vf(_mm_mul_ps(_mm_cvtepi32_ps(vi(B)), fv(set1((127 - in.vuimm()) << 23))))))
SLY4_VSEM(vctuxs, const Flt fl{(c.vscr & vscr::NJ) != 0}; Lanes<u32> x = get<u32>(B);
          for (int i = 0; i < 4; ++i) x[i] = float_to_int_sat<u32>(fl.in(bf(x[i])), in.vuimm(), sat); v[d] = put(x))
SLY4_VSEM(vctsxs, const Flt fl{(c.vscr & vscr::NJ) != 0}; Lanes<u32> x = get<u32>(B);
          for (int i = 0; i < 4; ++i) x[i] = u32(float_to_int_sat<s32>(fl.in(bf(x[i])), in.vuimm(), sat)); v[d] = put(x))
SLY4_VSEM(vcmpeqfp, compare(c, in, iv(vf(_mm_cmpeq_ps(fv(finput(c, A)), fv(finput(c, B)))))))
SLY4_VSEM(vcmpgefp, compare(c, in, iv(vf(_mm_cmpge_ps(fv(finput(c, A)), fv(finput(c, B)))))))
SLY4_VSEM(vcmpgtfp, compare(c, in, iv(vf(_mm_cmpgt_ps(fv(finput(c, A)), fv(finput(c, B)))))))
SLY4_VSEM(vcmpbfp, const Flt fl{(c.vscr & vscr::NJ) != 0};
          const Vec128 res = map2<u32>(A, B, [&](u32 x, u32 y) {
              const float p = fl.in(bf(x)), q = fl.in(bf(y));
              return (p <= q ? 0u : 0x80000000u) | (p >= -q ? 0u : 0x40000000u);
          });
          v[d] = res;
          if (in.vc_rc()) { bool all_in = true; for (u32 w : get<u32>(res).v) all_in = all_in && w == 0;
                            c.set_crf(6, all_in ? 2u : 0u); })

#undef SLY4_VSEM

}  // namespace SLY4_SEM_SET
}  // namespace sly4::sem
