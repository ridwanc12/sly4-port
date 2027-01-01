// SPU instructions of which the rest of the code needs only a part of the result. The translator
// (recomp/emit/spu_emitter.cpp) picks these forms; the other bytes of the result are then undefined.
#pragma once

#include "core/endian.h"
#include "cpu/spu_semantics.h"
#include "spu/spu_demand.h"

namespace sly4::spusem {

// A register of which only word `W` is defined.
template <int W>
SLY4_SPU_INLINE void set_word(SpuReg& r, u32 v) {
    SpuReg only;
#ifdef SLY4_GEN_POISON
    only.d[0] = only.d[1] = 0x7FDEAD017FDEAD01ull;
#endif
    only.u32(W) = v;
    r = only;
}

// The address that a load or an insertion control (cbd, cwx...) works with.
template <Op O, class C>
SLY4_SPU_INLINE u32 place_of(const C& c, Insn in) {
    const u32 a = c.gpr[in.ra()].pref(), b = c.gpr[in.rb()].pref();
    if constexpr (O == Op::lqa) return u32(in.i16() * 4);
    else if constexpr (O == Op::lqr) return c.pc + u32(in.i16() * 4);
    else if constexpr (O == Op::lqd) return a + u32(in.i10() * 16);
    else if constexpr (O == Op::cbd || O == Op::chd || O == Op::cwd || O == Op::cdd) return a + u32(in.i7());
    else return a + b;
}
SLY4_SPU_INLINE const u8* quad_at(const u8* ls, u32 place) { return ls + (place & kSpuLsMask & ~0xFu); }

// One word of a quadword.
template <Op O, int W, class C>
SLY4_SPU_INLINE SpuStep load_word(C& c, Insn in) {
    set_word<W>(c.gpr[in.rt()], load_be<u32>(quad_at(c.ls, place_of<O>(c, in)) + 4 * W));
    return SpuStep::Ok;
}

// rotqby of a quadword that was just loaded from `place`: the element of `Size` bytes that ends up at
// the end of the first word. It can only cross the end of the quadword if it is not aligned.
template <int Size, bool Vector, class C>
SLY4_SPU_INLINE SpuStep load_rotated(C& c, Insn in, u32 place) {
    const u8* quad = quad_at(c.ls, place);
    const u32 at = (c.gpr[in.rb()].pref() + 4 - Size) & 15;
    SpuReg& dest = c.gpr[in.rt()];
    if constexpr (Size == 1) {
        set_word<0>(dest, quad[at]);
    } else if (at > 16 - Size) [[unlikely]] {
        u32 v = 0;
        for (u32 i = 0; i < u32(Size); ++i) v = v << 8 | quad[(at + i) & 15];
        set_word<0>(dest, v);
    } else if constexpr (Size == 2) {
        set_word<0>(dest, load_be<u16>(quad + at));
    } else if constexpr (Vector) {
        const __m128i front = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 3, 2, 1, 0);
        set_vq(dest, _mm_shuffle_epi8(_mm_loadu_si32(quad + at), front));
#ifdef SLY4_GEN_POISON
        set_word<0>(dest, dest.pref());
#endif
    } else {
        set_word<0>(dest, load_be<u32>(quad + at));
    }
    return SpuStep::Ok;
}

// shufb with the control of cbd, cwx...: the element of `Size` bytes from the preferred slot of ra at
// `place` in rb.
template <int Size>
struct alignas(16) InsertionMasks {
    u8 b[16 / Size][16];  // as in a register: reversed
};
template <int Size>
consteval InsertionMasks<Size> insertion_masks() {
    InsertionMasks<Size> t{};
    for (int e = 0; e < 16 / Size; ++e)
        for (int k = 0; k < Size; ++k) t.b[e][15 - (e * Size + k)] = 0xFF;
    return t;
}
template <int Size>
inline constexpr InsertionMasks<Size> kInsertionMasks = insertion_masks<Size>();
template <int Size, class C>
SLY4_SPU_INLINE SpuStep insert(C& c, Insn in, u32 place) {
    const SpuReg from = c.gpr[in.ra()], into = c.gpr[in.rb()];
    const __m128i all = Size == 1   ? _mm_set1_epi8(char(from.pref()))
                        : Size == 2 ? _mm_set1_epi16(s16(from.pref()))
                        : Size == 4 ? _mm_set1_epi32(s32(from.pref()))
                                    : _mm_set1_epi64x(s64(from.u64(0)));
    const u8* masks = kInsertionMasks<Size>.b[0];
    const __m128i mask = _mm_load_si128(reinterpret_cast<const __m128i*>(masks + (place & (16 - Size)) * (16 / Size)));
    set_vq(c.gpr[in.rc()], _mm_blendv_epi8(vq(into), all, mask));
    return SpuStep::Ok;
}

// A rotation by a fixed count where the needed bytes all come from word `W`.
template <int W, class C>
SLY4_SPU_INLINE SpuStep first_moved(C& c, Insn in) {
    set_word<0>(c.gpr[in.rt()], rotl32(c.gpr[in.ra()].u32(W), 8 * (u32(in.i7()) & 3)));
    return SpuStep::Ok;
}

SLY4_SPU_INLINE u32 mask(bool b) { return b ? ~0u : 0u; }

// The first word of a result with ordinary integer operations.
template <Op O, class C>
SLY4_SPU_INLINE SpuStep first(C& c, Insn in) {
    constexpr bool kThree = O == Op::selb || O == Op::mpya;
    const u32 x = c.gpr[in.ra()].pref(), y = c.gpr[in.rb()].pref(), z = c.gpr[in.rt()].pref();
    SpuReg& dest = c.gpr[kThree ? in.rc() : in.rt()];
    const u32 in_bytes = u32(in.i10() & 0xFF) * 0x01010101u, in_halves = u32(in.i10() & 0xFFFF) * 0x00010001u;
    u32 v;
    if constexpr (O == Op::and_) v = x & y;
    else if constexpr (O == Op::andc) v = x & ~y;
    else if constexpr (O == Op::nand) v = ~(x & y);
    else if constexpr (O == Op::or_) v = x | y;
    else if constexpr (O == Op::orc) v = x | ~y;
    else if constexpr (O == Op::nor) v = ~(x | y);
    else if constexpr (O == Op::xor_) v = x ^ y;
    else if constexpr (O == Op::eqv) v = ~(x ^ y);
    else if constexpr (O == Op::selb) v = (x & ~z) | (y & z);
    else if constexpr (O == Op::andbi) v = x & in_bytes;
    else if constexpr (O == Op::orbi) v = x | in_bytes;
    else if constexpr (O == Op::xorbi) v = x ^ in_bytes;
    else if constexpr (O == Op::andhi) v = x & in_halves;
    else if constexpr (O == Op::orhi) v = x | in_halves;
    else if constexpr (O == Op::xorhi) v = x ^ in_halves;
    else if constexpr (O == Op::ilh) v = u32(in.u16()) * 0x00010001u;
    else if constexpr (O == Op::iohl) v = z | in.u16();
    else if constexpr (O == Op::shl) v = shl_w(x, y & 0x3F);
    else if constexpr (O == Op::rot) v = std::rotl(x, int(y & 0x1F));
    else if constexpr (O == Op::roti) v = std::rotl(x, in.i7() & 0x1F);
    else if constexpr (O == Op::rotm) v = shr_w(x, (0u - y) & 0x3F);
    else if constexpr (O == Op::rotma) v = sar_w(x, (0u - y) & 0x3F);
    // Of these only the last byte or half is needed.
    else if constexpr (O == Op::ceqb) v = mask(u8(x) == u8(y));
    else if constexpr (O == Op::ceqbi) v = mask(u8(x) == u8(in.i10()));
    else if constexpr (O == Op::cgtb) v = mask(s8(x) > s8(y));
    else if constexpr (O == Op::cgtbi) v = mask(s8(x) > s8(in.i10()));
    else if constexpr (O == Op::clgtb) v = mask(u8(x) > u8(y));
    else if constexpr (O == Op::clgtbi) v = mask(u8(x) > u8(in.i10()));
    else if constexpr (O == Op::ceqh) v = mask(u16(x) == u16(y));
    else if constexpr (O == Op::ceqhi) v = mask(u16(x) == u16(in.i10()));
    else if constexpr (O == Op::cgth) v = mask(s16(x) > s16(y));
    else if constexpr (O == Op::cgthi) v = mask(s16(x) > s16(in.i10()));
    else if constexpr (O == Op::clgth) v = mask(u16(x) > u16(y));
    else if constexpr (O == Op::clgthi) v = mask(u16(x) > u16(in.i10()));
    else if constexpr (O == Op::ah) v = x + y;
    else if constexpr (O == Op::ahi) v = x + u32(in.i10());
    else if constexpr (O == Op::sfh) v = y - x;
    else if constexpr (O == Op::sfhi) v = u32(in.i10()) - x;
    else if constexpr (O == Op::xsbh) v = u32(s32(s8(x)));
    else {  // written word by word already: the compiler leaves the other three out
        op<O>(c, in);
        v = dest.pref();
    }
    set_word<0>(dest, v);
    return SpuStep::Ok;
}

}  // namespace sly4::spusem
