// What the loops of spu_native_*.cpp share: local store as host vectors, and the SPU's arithmetic on
// them. A register here holds the words in guest order (lane 0 is word 0).
#pragma once

#include "cpu/spu_blocks.h"
#include "cpu/spu_native.h"

namespace sly4::spu_host {

using namespace spusem;
using F4 = __m128;
using F8 = __m256;
using I8 = __m256i;

SLY4_SPU_INLINE uint32_t quad(uint32_t a) { return a & kSpuLsMask & ~15u; }
SLY4_SPU_INLINE __m128i raw(const uint8_t* ls, uint32_t a) {
    return _mm_loadu_si128(reinterpret_cast<const __m128i*>(ls + quad(a)));
}
SLY4_SPU_INLINE __m128i load16(const uint8_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
SLY4_SPU_INLINE I8 raw2(const uint8_t* ls, uint32_t a, uint32_t b) {
    return _mm256_inserti128_si256(_mm256_castsi128_si256(raw(ls, a)), raw(ls, b), 1);
}
SLY4_SPU_INLINE I8 swap32(I8 v) {
    return _mm256_shuffle_epi8(v, _mm256_broadcastsi128_si256(_mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)));
}
SLY4_SPU_INLINE __m128i swap32(__m128i v) {
    return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12));
}
SLY4_SPU_INLINE F8 floats(I8 v) { return _mm256_castsi256_ps(swap32(v)); }
SLY4_SPU_INLINE F4 floats(__m128i v) { return _mm_castsi128_ps(swap32(v)); }
SLY4_SPU_INLINE void store1(uint8_t* p, F4 v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), swap32(_mm_castps_si128(v))); }
SLY4_SPU_INLINE void store2(uint8_t* ls, uint32_t a, F8 v) {  // a contiguous pair, inside local store
    _mm256_storeu_si256(reinterpret_cast<I8*>(ls + a), swap32(_mm256_castps_si256(v)));
}
template <int X, int Y, int Z, int W>
SLY4_SPU_INLINE F8 swizzle(F8 v) { return _mm256_permute_ps(v, _MM_SHUFFLE(W, Z, Y, X)); }

// The operations of spu_sem_float.inl, also on two registers at once.
struct Fast {
    static F4 mul(F4 a, F4 b) { return _mm_mul_ps(a, b); }
    static F4 fma(F4 a, F4 b, F4 c) { return _mm_fmadd_ps(a, b, c); }
    static F8 mul(F8 a, F8 b) { return _mm256_mul_ps(a, b); }
    static F8 fma(F8 a, F8 b, F8 c) { return _mm256_fmadd_ps(a, b, c); }
    static F8 fnms(F8 a, F8 b, F8 c) { return _mm256_xor_ps(_mm256_fmsub_ps(a, b, c), _mm256_set1_ps(-0.0f)); }
    static F4 add(F4 a, F4 b) { return _mm_add_ps(a, b); }
    static F8 add(F8 a, F8 b) { return _mm256_add_ps(a, b); }
    static F8 sub(F8 a, F8 b) { return _mm256_sub_ps(a, b); }
};
struct Exact {
    static F4 mul(F4 a, F4 b) {
        const F4 r = _mm_mul_ps(a, b);
        return any_nan(r) ? _mm_castsi128_ps(fm_rare(_mm_castps_si128(a), _mm_castps_si128(b))) : r;
    }
    static F4 fma(F4 a, F4 b, F4 c) {
        const F4 r = _mm_fmadd_ps(a, b, c);
        return any_nan(r) ? _mm_castsi128_ps(fma_rare(_mm_castps_si128(a), _mm_castps_si128(b), c)) : r;
    }
    static F4 half(F8 v, int i) { return i ? _mm256_extractf128_ps(v, 1) : _mm256_castps256_ps128(v); }
    static F8 mul(F8 a, F8 b) { return _mm256_set_m128(mul(half(a, 1), half(b, 1)), mul(half(a, 0), half(b, 0))); }
    static F8 fma(F8 a, F8 b, F8 c) {
        return _mm256_set_m128(fma(half(a, 1), half(b, 1), half(c, 1)), fma(half(a, 0), half(b, 0), half(c, 0)));
    }
    static F4 fnms(F4 a, F4 b, F4 c) {
        const F4 r = _mm_xor_ps(_mm_fmsub_ps(a, b, c), _mm_set1_ps(-0.0f));
        return any_nan(r) ? _mm_castsi128_ps(fnms_rare(_mm_castps_si128(a), _mm_castps_si128(b), c)) : r;
    }
    static F8 fnms(F8 a, F8 b, F8 c) {
        return _mm256_set_m128(fnms(half(a, 1), half(b, 1), half(c, 1)), fnms(half(a, 0), half(b, 0), half(c, 0)));
    }
    static F4 add(F4 a, F4 b) {
        const F4 r = _mm_add_ps(a, b);
        return any_nan(r) ? _mm_castsi128_ps(fa_rare(a, b)) : r;
    }
    static F8 add(F8 a, F8 b) { return _mm256_set_m128(add(half(a, 1), half(b, 1)), add(half(a, 0), half(b, 0))); }
    static F4 sub(F4 a, F4 b) {
        const F4 r = _mm_sub_ps(a, b);
        return any_nan(r) ? _mm_castsi128_ps(fs_rare(a, b)) : r;
    }
    static F8 sub(F8 a, F8 b) { return _mm256_set_m128(sub(half(a, 1), half(b, 1)), sub(half(a, 0), half(b, 0))); }
};
SLY4_SPU_INLINE bool nan_in(F8 a, F8 b) { return _mm256_movemask_ps(_mm256_cmp_ps(a, b, _CMP_UNORD_Q)) != 0; }
SLY4_SPU_INLINE bool nan_in(F8 a, F8 b, F8 c, F8 d) {
    return _mm256_movemask_ps(_mm256_or_ps(_mm256_cmp_ps(a, b, _CMP_UNORD_Q), _mm256_cmp_ps(c, d, _CMP_UNORD_Q))) != 0;
}

SLY4_SPU_INLINE bool holds(const SpuReg& r, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return _mm_movemask_epi8(_mm_cmpeq_epi32(vq(r), _mm_set_epi32(int(a), int(b), int(c), int(d)))) == 0xFFFF;
}
SLY4_SPU_INLINE bool holds(const SpuReg& r, uint32_t all) { return holds(r, all, all, all, all); }
// Code that stands where a loop wrote is not trusted any more.
SLY4_SPU_INLINE void written(SPUContext& x, uint32_t a, uint32_t size) {
    for (uint32_t line = a >> 7; line <= (a + size - 1) >> 7; ++line)
        if (x.ls_code[line]) [[unlikely]] spu_store_over_code(x, line << 7);
}
SLY4_SPU_INLINE bool inside(uint32_t a, uint32_t size) { return a + uint64_t(size) <= kSpuLsSize; }
SLY4_SPU_INLINE bool fits(uint32_t a, uint32_t size) { return a + uint64_t(size) <= kSpuLsSize && !(a & 15); }
SLY4_SPU_INLINE bool overlap(uint32_t a, uint32_t size_a, uint32_t b, uint32_t size_b) {
    return a < b + size_b && b < a + size_a;
}
constexpr uint32_t kMostVertices = kSpuLsSize / 16;
SLY4_SPU_INLINE void add_words(SpuReg& r, uint32_t n) {
    for (uint32_t& w : r.w) w += n;
}

#define SPU_NATIVE_DECLINE [[clang::musttail]] return spu_native_decline(ls, x, n, at)
#define SPU_NATIVE_GO(to)                                          \
    do {                                                           \
        x.pc = (to) & kSpuLsMask & ~3u;                            \
        n += 100;                                                  \
        [[clang::musttail]] return spu_next(x, n)(ls, x, n, x.pc); \
    } while (0)

}  // namespace sly4::spu_host

namespace sly4 {
SLY4_SPU_CC SpuStep shadow_vertices(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at);
SLY4_SPU_CC SpuStep shadow_edges(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at);
SLY4_SPU_CC SpuStep behind_volumes(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at);
}  // namespace sly4
