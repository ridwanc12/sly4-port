// The EDGE geometry job (skinned meshes: up to a third of the SPU time of a frame), loop by loop.
//
// The results are the SPU's to the last bit: the same operations in the same order on every
// number. A register here holds the words in guest order (lane 0 is word 0), two vertices to a
// 256-bit register. Whatever gives a NaN is done again with the SPU's rules for it (Exact).
#include <array>

#include "cpu/spu_blocks.h"
#include "cpu/spu_native.h"
#include "cpu/spu_native_ops.h"

namespace sly4 {

namespace {

using namespace spu_host;
using spu_host::nan_in;  // beside the one for Rows

// The orders of components of the swizzles that the code keeps in registers.
bool usual_orders(const SPUContext& x) {
    return holds(x.gpr[81], 0x00010203) && holds(x.gpr[36], 0x04050607, 0x08090A0B, 0x00010203, 0x0C0D0E0F) &&
           holds(x.gpr[82], 0x08090A0B, 0x00010203, 0x04050607, 0x0C0D0E0F);
}

// ---------------------------------------------------------------- skinning
// A vertex has four pairs of bytes (weight, bone). Its matrix is the weighted sum of the bones'
// ones, each three quadwords: the diagonals of the 3x3 part, and the translation in the last words.
// The matrices go to a buffer for the attributes that follow, the position is moved in place.
struct Bone {
    F8 r01;
    F4 r2, unused;
};
struct Rows {
    F8 r01;
    F4 r2, position;
};
template <class M>
SLY4_SPU_INLINE Rows skin_vertex(const Bone* const (&bone)[4], F4 weights, F4 p) {
    F8 r01;
    F4 r2;
    const auto step = [&]<int K>() {
        const F4 w = _mm_permute_ps(weights, K * 0x55);
        const F8 w2 = _mm256_set_m128(w, w);
        r01 = K ? M::fma(w2, bone[K]->r01, r01) : M::mul(w2, bone[K]->r01);
        r2 = K ? M::fma(w, bone[K]->r2, r2) : M::mul(w, bone[K]->r2);
    };
    step.template operator()<0>();
    step.template operator()<1>();
    step.template operator()<2>();
    step.template operator()<3>();
    const F4 zero = _mm_setzero_ps();
    const F4 xy = _mm_unpackhi_ps(_mm256_castps256_ps128(r01), _mm256_extractf128_ps(r01, 1));
    const F4 move = _mm_blend_ps(_mm_shuffle_ps(xy, r2, _MM_SHUFFLE(3, 3, 3, 2)), zero, 8);
    Rows o;
    o.r01 = _mm256_blend_ps(r01, _mm256_setr_ps(0, 0, 0, 1.0f, 0, 0, 0, 0), 0x88);
    o.r2 = _mm_blend_ps(r2, zero, 8);
    const F4 r0 = _mm256_castps256_ps128(o.r01), r1 = _mm256_extractf128_ps(o.r01, 1);
    o.position = M::fma(_mm_permute_ps(p, _MM_SHUFFLE(3, 1, 0, 2)), o.r2, M::fma(_mm_permute_ps(p, _MM_SHUFFLE(3, 0, 2, 1)), r1, M::fma(p, r0, move)));
    return o;
}
SLY4_SPU_INLINE bool nan_in(const Rows& r) {
    const F4 a = _mm_cmpunord_ps(_mm256_castps256_ps128(r.r01), _mm256_extractf128_ps(r.r01, 1));
    return _mm_movemask_ps(_mm_or_ps(a, _mm_cmpunord_ps(r.r2, r.position))) != 0;
}

SLY4_SPU_CC SpuStep skin_positions(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    const uint32_t count = x.gpr[63].pref(), stream = x.gpr[83].pref(), out = x.gpr[67].pref(), position = x.gpr[86].pref();
    if (!usual_orders(x) || !holds(x.gpr[69], 0x1C1D1E1F, 0x04050607, 0x08090A0B, 0x80808080) ||
        !holds(x.gpr[70], 0x80808080, 0x0C0D0E0F, 0x1C1D1E1F, 0x80808080) ||
        !holds(x.gpr[77], 0x80808000, 0x80808002, 0x80808004, 0x80808006) ||
        !holds(x.gpr[102], 0x80808008, 0x8080800A, 0x8080800C, 0x8080800E) || !holds(x.gpr[84], ~0u, ~0u, ~0u, 0) ||
        !holds(x.gpr[91], 0x3B808080) || !holds(x.gpr[93], 0x0C0D0E0F) || !holds(x.gpr[94], 0x08090A0B) ||
        !holds(x.gpr[95], 0x04050607) || !holds(x.gpr[97], 0x3F800000) || !count || count > kMostVertices || (count & 1) ||
        !fits(stream, 8 * count) || !fits(out, 48 * count) || !fits(position, 16 * count) ||
        x.gpr[9].pref() != position + 32 || overlap(out, 48 * count, stream, 8 * count) ||
        overlap(out, 48 * count, position, 16 * count) || overlap(position, 16 * count, stream, 8 * count))
        SPU_NATIVE_DECLINE;
    const uint32_t matrices = x.gpr[89].pref();
    __m128i most = _mm_setzero_si128();
    for (uint32_t a = stream; a < stream + 8 * count; a += 16) most = _mm_max_epu8(most, raw(ls, a));
    alignas(16) uint8_t largest[16];
    _mm_store_si128(reinterpret_cast<__m128i*>(largest), most);
    uint32_t bones = 0;
    for (int i = 1; i < 16; i += 2) bones = std::max(bones, largest[i] + 1u);
    // Filler vertices hold leftover bytes, and such a bone can lie in the data that this loop writes.
    if (!fits(matrices, 48 * bones) || x.gpr[101].pref() != matrices + 16 || x.gpr[100].pref() != matrices + 32 ||
        overlap(matrices, 48 * bones, out, 48 * count) || overlap(matrices, 48 * bones, position, 16 * count))
        SPU_NATIVE_DECLINE;
    Bone bone[256];
    for (uint32_t i = 0; i < bones; ++i) {
        const uint8_t* m = ls + matrices + 48 * i;
        bone[i].r01 = floats(_mm256_loadu_si256(reinterpret_cast<const I8*>(m)));
        bone[i].r2 = floats(_mm_loadu_si128(reinterpret_cast<const __m128i*>(m + 32)));
    }
    const __m128i weight_bytes = _mm_setr_epi8(0, -1, -1, -1, 2, -1, -1, -1, 4, -1, -1, -1, 6, -1, -1, -1);
    const F4 scale = _mm_set1_ps(std::bit_cast<float>(0x3B808080u));
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* s = ls + stream + 8 * i;
        const Bone* const four[4] = {bone + s[1], bone + s[3], bone + s[5], bone + s[7]};
        const F4 weights =
            _mm_mul_ps(_mm_cvtepi32_ps(_mm_shuffle_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(s)), weight_bytes)), scale);
        uint8_t* const to = ls + position + 16 * i;
        const F4 p = floats(_mm_loadu_si128(reinterpret_cast<const __m128i*>(to)));
        Rows r = skin_vertex<Fast>(four, weights, p);
        if (nan_in(r)) [[unlikely]] r = skin_vertex<Exact>(four, weights, p);
        store2(ls, out + 48 * i, r.r01);
        store1(ls + out + 48 * i + 32, r.r2);
        store1(to, r.position);
    }
    written(x, out, 48 * count);
    written(x, position, 16 * count);
    for (int i = 0; i < 4; ++i) x.gpr[72].w[i] = x.gpr[83].w[i] + (x.gpr[63].w[i] << 3);
    add_words(x.gpr[86], 16 * count);
    SPU_NATIVE_GO(at + 0x28C);
}

// Turns one to three attributes of each vertex (normal, tangents) with the matrices of the vertices.
template <class M>
SLY4_SPU_INLINE F8 turn(F8 v, F8 r0, F8 r1, F8 r2) {
    return M::fma(swizzle<2, 0, 1, 3>(v), r2, M::fma(swizzle<1, 2, 0, 3>(v), r1, M::mul(v, r0)));
}
SLY4_SPU_CC SpuStep skin_attributes(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    static constexpr uint8_t kPointer[3] = {62, 65, 68};
    const uint32_t count = x.gpr[63].pref(), streams = x.gpr[66].pref(), matrix = x.gpr[39].pref();
    bool ok = usual_orders(x) && count && count <= kMostVertices && !(count & 3) && fits(matrix, 48 * count) && streams <= 3 &&
              x.gpr[73].pref() == matrix + 192;
    for (uint32_t k = 0; ok && k < streams; ++k) {
        ok = fits(x.gpr[kPointer[k]].pref(), 16 * count) && !overlap(matrix, 48 * count, x.gpr[kPointer[k]].pref(), 16 * count);
        for (uint32_t j = 0; ok && j < k; ++j)
            ok = !overlap(x.gpr[kPointer[j]].pref(), 16 * count, x.gpr[kPointer[k]].pref(), 16 * count);
    }
    if (!ok) SPU_NATIVE_DECLINE;
    for (uint32_t i = 0; i < count; i += 2) {
        const uint32_t m = matrix + 48 * i;
        const F8 r0 = floats(raw2(ls, m, m + 48)), r1 = floats(raw2(ls, m + 16, m + 64)), r2 = floats(raw2(ls, m + 32, m + 80));
        for (uint32_t k = 0; k < streams; ++k) {
            const uint32_t a = x.gpr[kPointer[k]].pref() + 16 * i;
            const F8 v = floats(_mm256_loadu_si256(reinterpret_cast<const I8*>(ls + a)));
            F8 r = turn<Fast>(v, r0, r1, r2);
            if (nan_in(r, r)) [[unlikely]] r = turn<Exact>(v, r0, r1, r2);
            store2(ls, a, r);
        }
    }
    for (uint32_t k = 0; k < streams; ++k) {
        written(x, x.gpr[kPointer[k]].pref(), 16 * count);
        add_words(x.gpr[kPointer[k]], 16 * count);
    }
    SPU_NATIVE_GO(at + 0x450);
}

// ---------------------------------------------------------------- normals of length 1
// The SPU's estimates (frest, frsqest, then fi) of numbers that are not NaN: a table with a straight
// line between its entries.
SLY4_SPU_INLINE I8 set(uint32_t c) { return _mm256_set1_epi32(int(c)); }
// The table entry at the low 4 bits of `index`: a gather is slower on Zen 2.
SLY4_SPU_INLINE I8 entry16(const uint32_t* table, I8 index) {
    const F8 lo = _mm256_castsi256_ps(_mm256_permutevar8x32_epi32(_mm256_load_si256(reinterpret_cast<const I8*>(table)), index));
    const F8 hi = _mm256_castsi256_ps(_mm256_permutevar8x32_epi32(_mm256_load_si256(reinterpret_cast<const I8*>(table + 8)), index));
    return _mm256_castps_si256(_mm256_blendv_ps(lo, hi, _mm256_castsi256_ps(_mm256_slli_epi32(index, 28))));
}
SLY4_SPU_INLINE I8 on_line(I8 a, I8 line) {  // fi: the mantissa
    const F8 base = _mm256_castsi256_ps(_mm256_or_si256(_mm256_and_si256(line, set(0x007FFC00)), set(0x3F800000)));
    const F8 step = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_and_si256(line, set(0x3FF))), _mm256_set1_ps(0x1p-13f));
    const F8 y = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_and_si256(a, set(0x7FFFF))), _mm256_set1_ps(0x1p-19f));
    return _mm256_and_si256(_mm256_castps_si256(_mm256_fnmadd_ps(step, y, base)), set(0x007FFFFF));
}
struct alignas(32) Table {
    uint32_t v[16];
};
constexpr Table table_of(const uint32_t (&t)[16]) {
    Table r{};
    for (int i = 0; i < 16; ++i) r.v[i] = t[i];
    return r;
}
constexpr Table kInverse = table_of(kSpuEstimates.rest), kRootEven = table_of(kSpuEstimates.rsqest_even),
                kRootOdd = table_of(kSpuEstimates.rsqest_odd);

SLY4_SPU_INLINE F8 inverse_root(F8 v) {
    const I8 a = _mm256_castps_si256(v), exponent = _mm256_and_si256(_mm256_srli_epi32(a, 23), set(0xFF));
    const I8 e = _mm256_sub_epi32(exponent, set(127)), index = _mm256_srli_epi32(a, 19);
    const I8 line = _mm256_castps_si256(_mm256_blendv_ps(_mm256_castsi256_ps(entry16(kRootEven.v, index)),
                                                         _mm256_castsi256_ps(entry16(kRootOdd.v, index)),
                                                         _mm256_castsi256_ps(_mm256_slli_epi32(e, 31))));
    const I8 power = _mm256_slli_epi32(_mm256_sub_epi32(set(126), _mm256_srai_epi32(e, 1)), 23);
    const I8 zero = _mm256_cmpeq_epi32(exponent, _mm256_setzero_si256());
    return _mm256_castsi256_ps(_mm256_blendv_epi8(_mm256_or_si256(power, on_line(a, line)), set(0x7F800000), zero));
}
SLY4_SPU_INLINE F8 inverse(F8 v) {
    const I8 a = _mm256_castps_si256(v), exponent = _mm256_and_si256(_mm256_srli_epi32(a, 23), set(0xFF));
    const I8 power = _mm256_slli_epi32(_mm256_sub_epi32(set(253), exponent), 23);
    I8 r = _mm256_or_si256(power, on_line(a, entry16(kInverse.v, _mm256_srli_epi32(a, 19))));
    r = _mm256_andnot_si256(_mm256_cmpgt_epi32(exponent, set(252)), r);  // too small: zero
    r = _mm256_blendv_epi8(r, set(0x7F800000), _mm256_cmpeq_epi32(exponent, _mm256_setzero_si256()));
    return _mm256_castsi256_ps(_mm256_or_si256(r, _mm256_and_si256(a, set(0x80000000))));
}
template <uint32_t (*Estimate)(uint32_t)>
F8 estimate_exact(F8 v) {
    alignas(32) uint32_t a[8];
    _mm256_store_ps(reinterpret_cast<float*>(a), v);
    __m128i half[2];
    for (int h = 0; h < 2; ++h) {
        const __m128i in = vftz(_mm_load_si128(reinterpret_cast<const __m128i*>(a + 4 * h)));
        alignas(16) uint32_t w[4];
        _mm_store_si128(reinterpret_cast<__m128i*>(w), in);
        for (uint32_t& u : w) u = Estimate(u);
        half[h] = spu_fi(in, _mm_load_si128(reinterpret_cast<const __m128i*>(w)));
    }
    return _mm256_castsi256_ps(_mm256_inserti128_si256(_mm256_castsi128_si256(half[0]), half[1], 1));
}
template <class M>
SLY4_SPU_INLINE bool normalize8(uint8_t* p) {
    F8 v[4];  // vertices i and i + 4
    for (int i = 0; i < 4; ++i)
        v[i] = floats(_mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 16 * i))),
                                              _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 16 * i + 64)), 1));
    const F8 xy0 = _mm256_unpacklo_ps(v[0], v[1]), xy1 = _mm256_unpacklo_ps(v[2], v[3]);
    const F8 zw0 = _mm256_unpackhi_ps(v[0], v[1]), zw1 = _mm256_unpackhi_ps(v[2], v[3]);
    const F8 vx = _mm256_shuffle_ps(xy0, xy1, _MM_SHUFFLE(1, 0, 1, 0)), vy = _mm256_shuffle_ps(xy0, xy1, _MM_SHUFFLE(3, 2, 3, 2)),
             vz = _mm256_shuffle_ps(zw0, zw1, _MM_SHUFFLE(1, 0, 1, 0));
    const F8 square = M::fma(vz, vz, M::fma(vy, vy, M::mul(vx, vx)));
    F8 s, r[4];
    if constexpr (std::is_same_v<M, Fast>) {
        if (nan_in(square, square)) return false;
        s = inverse_root(square);
    } else {
        s = estimate_exact<spu_frsqest>(square);
    }
    const F8 one = _mm256_set1_ps(1.0f);
    r[0] = M::mul(v[0], _mm256_blend_ps((swizzle<0, 0, 0, 0>(s)), one, 0x88));
    r[1] = M::mul(v[1], _mm256_blend_ps((swizzle<1, 1, 1, 1>(s)), one, 0x88));
    r[2] = M::mul(v[2], _mm256_blend_ps((swizzle<2, 2, 2, 2>(s)), one, 0x88));
    r[3] = M::mul(v[3], _mm256_blend_ps((swizzle<3, 3, 3, 3>(s)), one, 0x88));
    if (std::is_same_v<M, Fast> && nan_in(r[0], r[1], r[2], r[3])) return false;
    for (int i = 0; i < 4; ++i) {
        const I8 o = swap32(_mm256_castps_si256(r[i]));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(p + 16 * i), _mm256_castsi256_si128(o));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(p + 16 * i + 64), _mm256_extracti128_si256(o, 1));
    }
    return true;
}
SLY4_SPU_CC SpuStep normalize(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    const uint32_t first = x.gpr[3].pref(), size = ((x.gpr[4].pref() + 7) & ~7u) * 16;
    if (!size || size > kSpuLsSize || !fits(first, size)) SPU_NATIVE_DECLINE;
    for (uint32_t a = first; a < first + size; a += 128)
        if (!normalize8<Fast>(ls + a)) [[unlikely]] normalize8<Exact>(ls + a);
    written(x, first, size);
    SPU_NATIVE_GO(x.gpr[0].pref());
}

// ---------------------------------------------------------------- positions on the screen
// For the culling that follows: each position times the matrix, divided by w, and seven flags
// (right of, left of, below, above, behind, before the view, w above zero).
struct Projection {
    F8 matrix[4][4];
    F8 scale[3], move[3];
    F8 most[3], least[3];
};
template <class M>
SLY4_SPU_INLINE F8 above(F8 a, F8 b) {
    if constexpr (std::is_same_v<M, Fast>) return _mm256_cmp_ps(a, b, _CMP_GT_OQ);
    const auto half = [&](int i) {
        return _mm_cmpgt_epi32(xf_key(_mm_castps_si128(Exact::half(a, i))), xf_key(_mm_castps_si128(Exact::half(b, i))));
    };
    return _mm256_castsi256_ps(_mm256_inserti128_si256(_mm256_castsi128_si256(half(0)), half(1), 1));
}
// Two groups of four vertices, which may be the same one.
template <class M>
SLY4_SPU_INLINE bool project8(const Projection& p, const uint8_t* in0, const uint8_t* in1, uint8_t* out0, uint8_t* out1) {
    F8 v[4];
    for (int i = 0; i < 4; ++i)
        v[i] = floats(_mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in0 + 16 * i))),
                                              _mm_loadu_si128(reinterpret_cast<const __m128i*>(in1 + 16 * i)), 1));
    const F8 xy0 = _mm256_unpacklo_ps(v[0], v[1]), xy1 = _mm256_unpacklo_ps(v[2], v[3]);
    const F8 zw0 = _mm256_unpackhi_ps(v[0], v[1]), zw1 = _mm256_unpackhi_ps(v[2], v[3]);
    const F8 vx = _mm256_shuffle_ps(xy0, xy1, _MM_SHUFFLE(1, 0, 1, 0)), vy = _mm256_shuffle_ps(xy0, xy1, _MM_SHUFFLE(3, 2, 3, 2)),
             vz = _mm256_shuffle_ps(zw0, zw1, _MM_SHUFFLE(1, 0, 1, 0));
    const auto row = [&](int r) {
        return M::fma(vz, p.matrix[r][2], M::fma(vy, p.matrix[r][1], M::fma(vx, p.matrix[r][0], p.matrix[r][3])));
    };
    const F8 w = row(3), one = _mm256_set1_ps(1.0f);
    F8 inv, rest;
    if constexpr (std::is_same_v<M, Fast>) {
        inv = inverse(w);
        rest = _mm256_fnmadd_ps(inv, w, one);
    } else {
        inv = estimate_exact<spu_frest>(w);
        const auto half = [&](int i) { return fnms_rare(_mm_castps_si128(M::half(inv, i)), _mm_castps_si128(M::half(w, i)), _mm_set1_ps(1.0f)); };
        rest = _mm256_castsi256_ps(_mm256_inserti128_si256(_mm256_castsi128_si256(half(0)), half(1), 1));
    }
    inv = M::fma(rest, inv, inv);
    const F8 sign = _mm256_and_ps(w, _mm256_set1_ps(-0.0f));
    F8 o[3];
    for (int i = 0; i < 3; ++i) o[i] = M::fma(_mm256_xor_ps(sign, M::mul(row(i), inv)), p.scale[i], p.move[i]);
    if (std::is_same_v<M, Fast> && nan_in(o[0], o[1], o[2], w)) return false;
    const auto flag = [](F8 mask, uint32_t bit) { return _mm256_and_si256(_mm256_castps_si256(mask), set(bit)); };
    I8 flags = flag(above<M>(w, _mm256_setzero_ps()), 2);
    for (int i = 0; i < 3; ++i) {
        flags = _mm256_or_si256(flags, flag(above<M>(o[i], p.most[i]), 0x80u >> (2 * i)));
        flags = _mm256_or_si256(flags, flag(above<M>(p.least[i], o[i]), 0x40u >> (2 * i)));
    }
    const F8 lo = _mm256_unpacklo_ps(o[0], o[1]), hi = _mm256_unpackhi_ps(o[0], o[1]);
    const F8 fl = _mm256_unpacklo_ps(_mm256_castsi256_ps(flags), _mm256_setzero_ps()),
             fh = _mm256_unpackhi_ps(_mm256_castsi256_ps(flags), _mm256_setzero_ps());
    const F8 r[4] = {_mm256_shuffle_ps(lo, fl, _MM_SHUFFLE(1, 0, 1, 0)), _mm256_shuffle_ps(lo, fl, _MM_SHUFFLE(3, 2, 3, 2)),
                     _mm256_shuffle_ps(hi, fh, _MM_SHUFFLE(1, 0, 1, 0)), _mm256_shuffle_ps(hi, fh, _MM_SHUFFLE(3, 2, 3, 2))};
    for (int i = 0; i < 4; ++i) {
        const I8 b = swap32(_mm256_castps_si256(r[i]));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out0 + 16 * i), _mm256_castsi256_si128(b));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out1 + 16 * i), _mm256_extracti128_si256(b, 1));
    }
    return true;
}
SLY4_SPU_CC SpuStep project(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    const uint32_t job = x.gpr[3].pref(), sp = x.gpr[1].pref();
    if (!fits(job, 0x140) || sp < 64 || !fits(sp - 64, 64) || int32_t(x.gpr[1].u32(1)) < 64) SPU_NATIVE_DECLINE;
    const uint32_t count = load_be<uint16_t>(ls + job + 8), groups = (count + 3) / 4, size = 64 * groups;
    const uint32_t in = load_be<uint32_t>(ls + job + 0x5C), out = load_be<uint32_t>(ls + job + 0x10 + 4 * (ls[job] & 15));
    if (!count || !fits(in, size) || !fits(out, size) || overlap(in, size, out, size) || overlap(out, size, sp - 64, 64) ||
        overlap(out, size, job, 0x140))
        SPU_NATIVE_DECLINE;
    const auto quadword = [&](uint32_t offset) { return floats(_mm_loadu_si128(reinterpret_cast<const __m128i*>(ls + job + offset))); };
    Projection p;
    const F4 world[3] = {quadword(0xA0), quadword(0xB0), quadword(0xC0)};
    __m128i any = _mm_setzero_si128();
    for (int r = 0; r < 4; ++r) {
        const F4 v = quadword(0xE0 + 16 * r);
        const F4 row = Exact::fma(_mm_permute_ps(v, 0xFF), _mm_setr_ps(0, 0, 0, 1.0f),
                                  Exact::fma(_mm_permute_ps(v, 0xAA), world[2],
                                             Exact::fma(_mm_permute_ps(v, 0x55), world[1], Exact::mul(_mm_permute_ps(v, 0), world[0]))));
        any = _mm_or_si128(any, _mm_castps_si128(row));
        const F8 both = _mm256_set_m128(row, row);
        p.matrix[r][0] = _mm256_permute_ps(both, 0);
        p.matrix[r][1] = _mm256_permute_ps(both, 0x55);
        p.matrix[r][2] = _mm256_permute_ps(both, 0xAA);
        p.matrix[r][3] = _mm256_permute_ps(both, 0xFF);
    }
    alignas(16) float scale[4], move[4], view[4];
    _mm_store_ps(scale, quadword(0x120));
    _mm_store_ps(move, quadword(0x130));
    _mm_store_ps(view, quadword(0xD0));
    const uint8_t* corner = ls + job + 0xD0;  // left, top, width, height
    const auto side = [&](int i) { return uint32_t(load_be<uint16_t>(corner + 2 * i)); };
    const bool ordered = _mm_cvtsi128_si32(_mm_cmpgt_epi32(xf_key(_mm_castps_si128(_mm_load_ss(view + 2))), xf_key(_mm_castps_si128(_mm_load_ss(view + 3)))));
    const float most[3] = {float(uint16_t(side(0) + side(2))), float(uint16_t(side(1) + side(3))), view[ordered ? 2 : 3]};
    const float least[3] = {float(side(0)), float(side(1)), view[ordered ? 3 : 2]};
    for (int i = 0; i < 3; ++i) {
        p.scale[i] = _mm256_broadcast_ss(scale + i);
        p.move[i] = _mm256_broadcast_ss(move + i);
        p.most[i] = _mm256_broadcast_ss(most + i);
        p.least[i] = _mm256_broadcast_ss(least + i);
    }
    const auto run = [&](uint32_t a, uint32_t b) {
        if (!project8<Fast>(p, ls + in + a, ls + in + b, ls + out + a, ls + out + b)) [[unlikely]]
            project8<Exact>(p, ls + in + a, ls + in + b, ls + out + a, ls + out + b);
    };
    if (_mm_testz_si128(any, any)) {  // the game often gives no matrix: every vertex comes to the same place
        run(0, 0);
        const I8 same = _mm256_broadcastsi128_si256(raw(ls, out));
        for (uint32_t a = 0; a < size; a += 32) _mm256_storeu_si256(reinterpret_cast<I8*>(ls + out + a), same);
    } else {
        uint32_t a = 0;
        for (; a + 128 <= size; a += 128) run(a, a + 64);
        if (a < size) run(a, a);
    }
    ls_write_quad(ls, sp - 16, x.gpr[80]);
    ls_write_quad(ls, sp - 32, x.gpr[126]);
    ls_write_quad(ls, sp - 64, x.gpr[1]);
    written(x, sp - 64, 64);
    written(x, out, size);
    SPU_NATIVE_GO(x.gpr[0].pref());
}

// ---------------------------------------------------------------- culling
// Drops the triangles whose corners are all beyond one side of the view, or that show their back
// (and, in the variant with small triangles, those that fall on one row or column of samples), and
// closes the gaps in the index list.
struct Corners {
    F8 x, y;
    I8 flags;
};
struct Culling {
    F8 vertices_scale;  // samples per pixel, for the small triangles
    I8 back;            // the sign that turns the other side to the front
    I8 one_sided;       // all ones, or zero to keep the backs
};
// Corners of eight triangles, four from each group of twelve indices.
SLY4_SPU_INLINE Corners corners(const uint8_t* ls, uint32_t vertices, const uint16_t* g0, const uint16_t* g1) {
    const auto pair = [&](int i) { return _mm256_castsi256_ps(raw2(ls, vertices + 16u * g0[3 * i], vertices + 16u * g1[3 * i])); };
    const F8 a = pair(0), b = pair(1), c = pair(2), d = pair(3);
    const F8 xy0 = _mm256_unpacklo_ps(a, b), xy1 = _mm256_unpacklo_ps(c, d);
    const F8 fl = _mm256_shuffle_ps(_mm256_unpackhi_ps(a, b), _mm256_unpackhi_ps(c, d), _MM_SHUFFLE(1, 0, 1, 0));
    return {floats(_mm256_castps_si256(_mm256_shuffle_ps(xy0, xy1, _MM_SHUFFLE(1, 0, 1, 0)))),
            floats(_mm256_castps_si256(_mm256_shuffle_ps(xy0, xy1, _MM_SHUFFLE(3, 2, 3, 2)))), swap32(_mm256_castps_si256(fl))};
}
template <class M>
SLY4_SPU_INLINE F8 minus(F8 a, F8 b) {
    if constexpr (std::is_same_v<M, Fast>) return _mm256_sub_ps(a, b);
    const auto half = [&](int i) { return fs_rare(Exact::half(a, i), Exact::half(b, i)); };
    return _mm256_castsi256_ps(_mm256_inserti128_si256(_mm256_castsi128_si256(half(0)), half(1), 1));
}
SLY4_SPU_INLINE I8 sample(F8 v, F8 scale) {  // cflts of v * scale + 0.5
    const F8 t = _mm256_fmadd_ps(v, scale, _mm256_set1_ps(0.5f));
    return _mm256_blendv_epi8(_mm256_cvttps_epi32(t), set(0x7FFFFFFF), _mm256_castps_si256(_mm256_cmp_ps(t, _mm256_set1_ps(0x1p31f), _CMP_NLT_UQ)));
}
// One bit for each triangle that goes; the first is the highest bit of its group's four.
template <bool Small>
SLY4_SPU_INLINE void rejected(const Culling& q, const Corners& a, const Corners& b, const Corners& c, uint32_t& m0, uint32_t& m1) {
    const auto area = [&]<class M>(M) {
        const F8 l = minus<M>(b.x, a.x), r = minus<M>(c.y, a.y), s = minus<M>(b.y, a.y), t = minus<M>(c.x, a.x), st = M::mul(s, t);
        if constexpr (std::is_same_v<M, Fast>) {
            return _mm256_fmsub_ps(l, r, st);
        } else {
            const auto half = [&](int i) { return fms_rare(_mm_castps_si128(M::half(l, i)), _mm_castps_si128(M::half(r, i)), M::half(st, i)); };
            return _mm256_castsi256_ps(_mm256_inserti128_si256(_mm256_castsi128_si256(half(0)), half(1), 1));
        }
    };
    F8 size = area(Fast{});
    if (nan_in(size, size)) [[unlikely]] size = area(Exact{});
    const I8 all = _mm256_and_si256(_mm256_and_si256(a.flags, b.flags), c.flags), any = _mm256_or_si256(_mm256_or_si256(a.flags, b.flags), c.flags);
    const I8 zero = _mm256_setzero_si256();
    // In front of the eye with all corners, and none before the view.
    const I8 whole = _mm256_and_si256(_mm256_cmpeq_epi32(_mm256_and_si256(any, set(4)), zero), _mm256_cmpgt_epi32(_mm256_and_si256(all, set(2)), zero));
    I8 drop = _mm256_and_si256(_mm256_cmpgt_epi32(_mm256_xor_si256(_mm256_castps_si256(size), q.back), zero), q.one_sided);
    if constexpr (Small) {
        const auto one_line = [&](F8 i, F8 j, F8 k) {
            const I8 u = sample(i, q.vertices_scale), v = sample(j, q.vertices_scale), w = sample(k, q.vertices_scale);
            return _mm256_and_si256(_mm256_cmpeq_epi32(u, v), _mm256_cmpeq_epi32(v, w));
        };
        drop = _mm256_or_si256(drop, _mm256_or_si256(one_line(a.x, b.x, c.x), one_line(a.y, b.y, c.y)));
    }
    const I8 outside = _mm256_cmpgt_epi32(_mm256_and_si256(all, set(0xFC)), zero);
    drop = _mm256_or_si256(outside, _mm256_and_si256(whole, drop));
    const uint32_t bits = uint32_t(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_shuffle_epi32(drop, _MM_SHUFFLE(0, 1, 2, 3)))));
    m0 = bits & 15;
    m1 = bits >> 4;
}
struct IndexList {
    uint32_t in, vertices, out;
    uint32_t groups;            // of four triangles
    uint32_t padding;           // the triangles of the last group that only fill it up
    uint32_t last[2], spare;    // beyond these the second and the third quadword go to spare
    uint32_t keep, keep_more, turn;  // the program's shuffles for each set of dropped triangles, and for each start in a quadword
};
// The number of triangles left.
template <bool Small>
uint32_t cull(uint8_t* ls, const IndexList& l, const Culling& q) {
    alignas(32) uint8_t list[0x10000 + 64];
    std::memcpy(list, ls + l.in, 24 * l.groups);
    std::memset(list + 24 * l.groups, 0, 32);
    alignas(32) uint16_t index[24];
    uint32_t out = l.out, left = 0;
    const auto close = [&](const uint8_t* group, uint32_t dropped) {
        const __m128i first = _mm_loadu_si128(reinterpret_cast<const __m128i*>(group)), second = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(group + 16));
        const auto pick = [&](uint32_t table) {  // shufb: 0 to 31 of both, 0x80 for zero
            const __m128i c = raw(ls, table + 16 * dropped), high = _mm_slli_epi16(c, 3);
            const __m128i zeros = _mm_cmpgt_epi8(_mm_setzero_si128(), c);
            return _mm_andnot_si128(zeros, _mm_blendv_epi8(_mm_shuffle_epi8(first, c), _mm_shuffle_epi8(second, _mm_and_si128(c, _mm_set1_epi8(15))), high));
        };
        const __m128i a = pick(l.keep), b = pick(l.keep_more);
        const uint32_t start = out & 15, quadword = out & ~15u;
        const __m128i turn = _mm_sub_epi8(_mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15), _mm_set1_epi8(char(start)));
        const __m128i before = _mm_cmpgt_epi8(_mm_setzero_si128(), turn), around = _mm_and_si128(turn, _mm_set1_epi8(15));
        const __m128i ta = _mm_shuffle_epi8(a, around), tb = _mm_shuffle_epi8(b, around);
        _mm_store_si128(reinterpret_cast<__m128i*>(ls + quadword), _mm_blendv_epi8(ta, raw(ls, quadword), before));
        _mm_store_si128(reinterpret_cast<__m128i*>(ls + quad((int32_t(out) > int32_t(l.last[0]) ? l.spare : quadword) + 16)), _mm_blendv_epi8(tb, ta, before));
        _mm_store_si128(reinterpret_cast<__m128i*>(ls + quad((int32_t(out) > int32_t(l.last[1]) ? l.spare : quadword) + 32)), tb);
        const uint32_t kept = 4 - uint32_t(__builtin_popcount(dropped));
        left += kept;
        out += 6 * kept;
    };
    const __m128i swap16 = _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
    for (uint32_t i = 0; i < l.groups; i += 2) {
        const uint8_t* g = list + 24 * i;
        const uint32_t second = i + 1 < l.groups ? 24 : 0;
        for (int k = 0; k < 2; ++k) {
            const uint8_t* from = g + (k ? second : 0);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(index + 12 * k), _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(from)), swap16));
            _mm_storel_epi64(reinterpret_cast<__m128i*>(index + 12 * k + 8), _mm_shuffle_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(from + 16)), swap16));
        }
        uint32_t m0, m1;
        rejected<Small>(q, corners(ls, l.vertices, index, index + 12), corners(ls, l.vertices, index + 1, index + 13),
                        corners(ls, l.vertices, index + 2, index + 14), m0, m1);
        if (i + 2 >= l.groups) (second ? m1 : m0) |= l.padding;
        close(g, m0);
        if (second) close(g + 24, m1);
    }
    return left;
}
SLY4_SPU_INLINE bool good(const IndexList& l) {
    return l.groups && l.groups < 0x10000 / 24 && l.padding < 16 && l.in == l.out && fits(l.in, 24 * l.groups + 48) && !(l.vertices & 15) && !(l.spare & 15) &&
           fits(l.keep, 256) && fits(l.keep_more, 256) && fits(l.turn, 256);
}
SLY4_SPU_INLINE bool either(const SpuReg& r) { return holds(r, 0) || holds(r, ~0u); }
SLY4_SPU_INLINE I8 twice(const SpuReg& r) { return _mm256_broadcastsi128_si256(_mm_shuffle_epi32(vq(r), 0x1B)); }
SLY4_SPU_CC SpuStep cull_indices(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    const auto r = [&](int i) { return x.gpr[i].pref(); };
    const IndexList l{r(50), r(24), r(27), r(26) - 2, r(57), {r(56), x.gpr[56].u32(1)}, r(58), r(53), r(55), r(54)};
    if (!good(l) || r(49) != l.in + 16 || r(39) || r(31) || r(19) || r(42) || !holds(x.gpr[29], 15, 15, 0, 0) || !holds(x.gpr[36], 15) ||
        !holds(x.gpr[5], 0) || !either(x.gpr[52]))
        SPU_NATIVE_DECLINE;
    const uint32_t left = cull<false>(ls, l, {_mm256_setzero_ps(), twice(x.gpr[47]), twice(x.gpr[52])});
    written(x, l.in, 24 * l.groups + 48);
    written(x, l.spare + 16, 32);
    set_vq(x.gpr[42], vset(left));
    ls_read_quad(ls, r(81) + 80, x.gpr[14]);
    SPU_NATIVE_GO(at + 0x4FB8 - 0x50C8);
}
SLY4_SPU_CC SpuStep cull_small(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    const auto r = [&](int i) { return x.gpr[i].pref(); };
    const IndexList l{r(11), r(13), r(33), r(34) - 2, r(66), {r(65), x.gpr[65].u32(1)}, r(67), r(12), r(10), r(8)};
    if (!good(l) || r(6) != l.in + 16 || r(47) || r(46) || !holds(x.gpr[71], ~0u) || !holds(x.gpr[38], 0x3F000000) || !either(x.gpr[55]) ||
        !holds(x.gpr[70], 0))
        SPU_NATIVE_DECLINE;
    const uint32_t left = cull<true>(ls, l, {_mm256_castsi256_ps(twice(x.gpr[39])), twice(x.gpr[63]), twice(x.gpr[55])});
    written(x, l.in, 24 * l.groups + 48);
    written(x, l.spare + 16, 32);
    set_vq(x.gpr[46], vset(left));
    SPU_NATIVE_GO(at + 0x95E8 - 0x933C);
}

// ---------------------------------------------------------------- packed directions
// A vertex has three directions, each in a word of 11, 11 and 10 bits. Every one goes to a stream of
// its own as four floats, two vertices at a time. The program is two steps ahead: the registers hold
// the results of the first pair and the input of the second.
SLY4_SPU_INLINE __m128i direction_bytes(char w) {
    // Bytes 2 and 3, 1 and 2, 0 and 1 of the word at w become the upper halves of the first three lanes.
    return _mm_setr_epi8(-1, -1, char(w + 3), char(w + 2), -1, -1, char(w + 2), char(w + 1), -1, -1, char(w + 1), w, -1, -1, -1, -1);
}
SLY4_SPU_CC SpuStep unpack_directions(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    const auto r = [&](int i) { return x.gpr[i].pref(); };
    const uint32_t pairs = (0u - r(16)) / 32, in = r(15);
    const uint32_t to[3] = {r(12) + r(16), r(30) + r(16), r(29) + r(16)};
    if (!pairs || pairs > kMostVertices || (r(16) & 31) || r(20) != r(16) || r(28) != r(12) + 16 || r(25) != r(30) + 16 || r(23) != r(29) + 16 ||
        !inside(in, 24 * pairs + 16) || !holds(x.gpr[19], 5, 2, 0, 0) || !holds(x.gpr[18], 0xFFE00000, 0xFFE00000, 0xFFC00000, 0) ||
        !holds(x.gpr[27], 0x02038080, 0x01028080, 0x00018080, 0x80808080) || !holds(x.gpr[26], 0x06078080, 0x05068080, 0x04058080, 0x80808080) ||
        !holds(x.gpr[32], 0x0A0B8080, 0x090A8080, 0x08098080, 0x80808080) || !holds(x.gpr[33], 0x0E0F8080, 0x0D0E8080, 0x0C0D8080, 0x80808080) ||
        !holds(x.gpr[31], 0x00010203, 0x04050607, 0x08090A0B, 0x0C0D0E0F))
        SPU_NATIVE_DECLINE;
    for (int i = 0; i < 3; ++i)
        if (!fits(to[i], 32 * pairs) || overlap(to[i], 32 * pairs, in, 24 * pairs + 16) || overlap(to[i], 32 * pairs, to[(i + 1) % 3], 32 * pairs))
            SPU_NATIVE_DECLINE;
    const F8 scale = _mm256_mul_ps(_mm256_castsi256_ps(twice(x.gpr[24])), _mm256_set1_ps(0x1p-31f)), bias = _mm256_castsi256_ps(twice(x.gpr[22]));
    const I8 shift = _mm256_setr_epi32(5, 2, 0, 0, 5, 2, 0, 0), mask = twice(x.gpr[18]);
    const I8 pick[3] = {_mm256_broadcastsi128_si256(direction_bytes(0)), _mm256_broadcastsi128_si256(direction_bytes(4)),
                        _mm256_broadcastsi128_si256(direction_bytes(8))};
    const auto unpack = [&](I8 two, uint32_t i) __attribute__((always_inline)) {
        const auto one = [&](uint32_t stream, I8 order) __attribute__((always_inline)) {
            const F8 v = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_sllv_epi32(_mm256_shuffle_epi8(two, order), shift), mask));
            store2(ls, stream + 32 * i, _mm256_fmadd_ps(v, scale, bias));
        };
        one(to[0], pick[0]);
        one(to[1], pick[1]);
        one(to[2], pick[2]);
    };
    static constexpr uint8_t kReady[3][2] = {{14, 13}, {3, 10}, {8, 7}};
    for (int k = 0; k < 3; ++k)
        for (int j = 0; j < 2; ++j) ls_write_quad(ls, to[k] + 16 * j, x.gpr[kReady[k][j]]);
    if (pairs > 1) {
        uint8_t ahead[32];
        ls_write_quad(ahead, 0, x.gpr[21]);
        ls_write_quad(ahead, 16, x.gpr[17]);
        const auto at16 = [&](int i) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(ahead + i)); };
        unpack(_mm256_inserti128_si256(_mm256_castsi128_si256(at16(0)), at16(12), 1), 1);
    }
    for (uint32_t i = 2; i < pairs; ++i) {
        const auto* p = reinterpret_cast<const __m128i*>(ls + in + 24 * (i - 2));
        const auto* q = reinterpret_cast<const __m128i*>(ls + in + 24 * (i - 2) + 12);
        unpack(_mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128(p)), _mm_loadu_si128(q), 1), i);
    }
    for (const uint32_t a : to) written(x, a, 32 * pairs);
    SPU_NATIVE_GO(at + 0xCC);
}

// The same for one stream of such words. `ready` is the result for the first pair, `last` the fourth number
// where the program sets it, and $9 holds the next words.
struct OneStream {
    uint8_t ready[2], shift, mask;
    bool last;
};
SLY4_SPU_INLINE bool unpack_one(uint8_t* ls, SPUContext& x, OneStream k) {
    const auto r = [&](int i) { return x.gpr[i].pref(); };
    const uint32_t pairs = (0u - r(47)) / 32, in = r(17), to = r(8) + r(47);
    if (!pairs || pairs > kMostVertices || (r(47) & 31) || r(10) != r(8) + 16 || !inside(in, 8 * pairs + 16) || !fits(to, 32 * pairs) ||
        overlap(to, 32 * pairs, in, 8 * pairs + 16) || !holds(x.gpr[k.shift], 5, 2, 0, 0) || !holds(x.gpr[k.mask], 0xFFE00000, 0xFFE00000, 0xFFC00000, 0) ||
        !holds(x.gpr[18], 0x02038080, 0x01028080, 0x00018080, 0x80808080) || !holds(x.gpr[16], 0x06078080, 0x05068080, 0x04058080, 0x80808080) ||
        !holds(x.gpr[15], 0x00010203, 0x04050607, 0x08090A0B, 0x0C0D0E0F) || !holds(x.gpr[46], 0x03030303) || (k.last && !holds(x.gpr[22], 0, 0, 0, ~0u)))
        return false;
    const F8 scale = _mm256_mul_ps(_mm256_castsi256_ps(twice(x.gpr[26])), _mm256_set1_ps(0x1p-31f)), bias = _mm256_castsi256_ps(twice(x.gpr[25]));
    const F8 last = _mm256_castsi256_ps(twice(x.gpr[11]));
    const I8 shift = _mm256_setr_epi32(5, 2, 0, 0, 5, 2, 0, 0), mask = twice(x.gpr[k.mask]);
    const I8 pick = _mm256_inserti128_si256(_mm256_castsi128_si256(direction_bytes(0)), direction_bytes(4), 1);
    const auto put = [&](uint32_t i, F8 v) __attribute__((always_inline)) { store2(ls, to + 32 * i, k.last ? _mm256_blend_ps(v, last, 0x88) : v); };
    const auto unpack = [&](uint32_t i, __m128i two) __attribute__((always_inline)) {
        const I8 v = _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(two), pick);
        put(i, _mm256_fmadd_ps(_mm256_cvtepi32_ps(_mm256_and_si256(_mm256_sllv_epi32(v, shift), mask)), scale, bias));
    };
    const I8 first = _mm256_set_m128i(_mm_shuffle_epi32(vq(x.gpr[k.ready[1]]), 0x1B), _mm_shuffle_epi32(vq(x.gpr[k.ready[0]]), 0x1B));
    put(0, _mm256_castsi256_ps(first));
    if (pairs > 1) {
        uint8_t ahead[16];
        ls_write_quad(ahead, 0, x.gpr[9]);
        unpack(1, _mm_loadl_epi64(reinterpret_cast<const __m128i*>(ahead)));
    }
    for (uint32_t i = 2; i < pairs; ++i) unpack(i, _mm_loadl_epi64(reinterpret_cast<const __m128i*>(ls + in + 8 * (i - 2))));
    written(x, to, 32 * pairs);
    return true;
}
SLY4_SPU_CC SpuStep unpack_normal(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    if (!unpack_one(ls, x, {{19, 12}, 21, 20, true})) SPU_NATIVE_DECLINE;
    SPU_NATIVE_GO(at + 0xD50);
}
SLY4_SPU_CC SpuStep unpack_tangent(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    if (!unpack_one(ls, x, {{12, 4}, 20, 19, false})) SPU_NATIVE_DECLINE;
    SPU_NATIVE_GO(at + 0xC04);
}

// The way back: the position and three directions of a vertex in 24 bytes. The program is three pairs of
// vertices ahead with its input, which is still in place, so this reads it again.
SLY4_SPU_CC SpuStep pack_vertices(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    const auto r = [&](int i) { return x.gpr[i].pref(); };
    const uint32_t pairs = (0u - r(16)) / 48, out = r(49) + r(16), position = r(23) - 96;
    const uint32_t from[3] = {r(22) - 96, r(21) - 96, r(14) - 96};
    if (!pairs || pairs > kMostVertices || (0u - r(16)) % 48 || r(43) != r(49) + 16 || r(45) != r(49) + 32 || !fits(out, 48 * pairs) ||
        !fits(position, 32 * pairs) || overlap(position, 32 * pairs, out, 48 * pairs) || !holds(x.gpr[20], ~0u - 4, ~0u - 1, 0, 0) ||
        !holds(x.gpr[34], 0x003FF800) || !holds(x.gpr[35], 0x08090001, 0x18191011, 0x08090001, 0x18191011))
        SPU_NATIVE_DECLINE;
    for (const uint32_t a : from)
        if (!fits(a, 32 * pairs) || overlap(a, 32 * pairs, out, 48 * pairs)) SPU_NATIVE_DECLINE;
    const F8 whole = _mm256_set1_ps(0x1p31f);
    const F8 scale = _mm256_mul_ps(_mm256_castsi256_ps(twice(x.gpr[30])), whole), bias = _mm256_mul_ps(_mm256_castsi256_ps(twice(x.gpr[29])), whole);
    const I8 shift = _mm256_setr_epi32(21, 10, 0, 32, 21, 10, 0, 32), mask = _mm256_setr_epi32(~0, 0x003FF800, int(0xFFC00000), 0, ~0, 0x003FF800, int(0xFFC00000), 0);
    const auto bits = [&](uint32_t a) __attribute__((always_inline)) {  // each component at its place in the word
        const F8 in = floats(_mm256_loadu_si256(reinterpret_cast<const I8*>(ls + a)));
        F8 v = _mm256_fmadd_ps(scale, in, bias);
        if (nan_in(v, v)) [[unlikely]] v = Exact::fma(scale, in, bias);
        const I8 most = _mm256_castps_si256(_mm256_cmp_ps(v, whole, _CMP_NLT_UQ));
        return _mm256_and_si256(_mm256_srlv_epi32(_mm256_blendv_epi8(_mm256_cvttps_epi32(v), _mm256_set1_epi32(0x7FFFFFFF), most), shift), mask);
    };
    for (uint32_t i = 0; i < pairs; ++i) {
        uint8_t* to = ls + out + 48 * i;
        const I8 words = swap32(_mm256_hadd_epi32(_mm256_hadd_epi32(bits(from[0] + 32 * i), bits(from[1] + 32 * i)), _mm256_hadd_epi32(bits(from[2] + 32 * i), _mm256_setzero_si256())));
        const __m128i first = _mm256_castsi256_si128(words), second = _mm256_extracti128_si256(words, 1);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(to), raw(ls, position + 32 * i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(to + 12), first);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(to + 24), raw(ls, position + 32 * i + 16));
        _mm_storel_epi64(reinterpret_cast<__m128i*>(to + 36), second);
        _mm_storeu_si32(to + 44, _mm_shuffle_epi32(second, 2));
    }
    written(x, out, 48 * pairs);
    SPU_NATIVE_GO(at + 0x2F0);
}

}  // namespace

const std::vector<SpuNative>& spu_natives() {
    static const std::vector<SpuNative> list = {
#include "cpu/spu_native_list.inl"
    };
    return list;
}

}  // namespace sly4
