// The job that finds the outline of a body for its shadow: it moves the vertices with the bones, then
// keeps the edges that have one face towards the light and one away from it.
//
// As in spu_native_edge.cpp, the results are the SPU's to the last bit.
#include <algorithm>

#include "cpu/spu_native_ops.h"

namespace sly4 {

using namespace spu_host;

namespace {

SLY4_SPU_INLINE F4 guest_order(const SpuReg& r) { return _mm_castsi128_ps(_mm_shuffle_epi32(vq(r), 0x1B)); }
SLY4_SPU_INLINE F8 both(F4 v) { return _mm256_set_m128(v, v); }
SLY4_SPU_INLINE __m128i load16(const uint8_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }

// ---------------------------------------------------------------- vertices
struct Bone {
    F8 r01;
    F4 r2, unused;
};
struct Vertex {
    F8 r01;
    F4 r2, position;
};
template <class M>
SLY4_SPU_INLINE Vertex move_vertex(const Bone* const (&bone)[4], F4 weights, F4 p) {
    Vertex v;
    const auto step = [&]<int K>() __attribute__((always_inline)) {
        const F4 w = _mm_permute_ps(weights, K * 0x55);
        v.r01 = M::fma(bone[K]->r01, both(w), K ? v.r01 : _mm256_setzero_ps());
        v.r2 = M::fma(bone[K]->r2, w, K ? v.r2 : _mm_setzero_ps());
    };
    step.template operator()<0>();
    step.template operator()<1>();
    step.template operator()<2>();
    step.template operator()<3>();
    const F4 p1 = _mm_permute_ps(p, _MM_SHUFFLE(0, 3, 2, 1)), p2 = _mm_permute_ps(p, _MM_SHUFFLE(1, 0, 3, 2));
    F8 s01 = M::fma(both(p), v.r01, _mm256_setzero_ps());
    s01 = M::fma(both(p1), swizzle<1, 2, 3, 0>(v.r01), s01);
    s01 = M::fma(both(p2), swizzle<2, 3, 0, 1>(v.r01), s01);
    s01 = M::add(swizzle<3, 0, 1, 2>(v.r01), s01);
    F4 s2 = M::fma(p, v.r2, _mm_setzero_ps());
    s2 = M::fma(p1, _mm_permute_ps(v.r2, _MM_SHUFFLE(0, 3, 2, 1)), s2);
    s2 = M::fma(p2, _mm_permute_ps(v.r2, _MM_SHUFFLE(1, 0, 3, 2)), s2);
    s2 = M::add(_mm_permute_ps(v.r2, _MM_SHUFFLE(2, 1, 0, 3)), s2);
    // The last word is what the first row happens to hold there.
    const F4 s0 = _mm256_castps256_ps128(s01), s1 = _mm256_extractf128_ps(s01, 1);
    v.position = _mm_shuffle_ps(_mm_unpacklo_ps(s0, s1), _mm_shuffle_ps(s2, s0, _MM_SHUFFLE(3, 3, 0, 0)), _MM_SHUFFLE(2, 0, 1, 0));
    return v;
}
SLY4_SPU_INLINE F4 larger(F4 a, F4 b) {
    return _mm_castsi128_ps(blend(_mm_castps_si128(b), _mm_castps_si128(a), vfcgt(a, b)));
}

}  // namespace

// Four vertices at a time and then the rest. Leaves the largest coordinate in $45.
SLY4_SPU_CC SpuStep shadow_vertices(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    constexpr uint32_t kStreams = 0xCEF420 - 0xCD54E8;  // where the program keeps the addresses of its input
    const auto word = [&](uint32_t a) { return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(ls + quad(a))); };
    const uint32_t mesh = x.gpr[3].pref() & kSpuLsMask, program = x.gpr[79].pref(), stack = x.gpr[1].pref(), scale = x.gpr[34].pref();
    const uint32_t positions = word(at + kStreams), bones = word(at + kStreams + 16), weights = word(at + kStreams + 32);
    const uint32_t matrices = program + 0x133A0, out = program + 0xF3A0;
    const uint32_t count = uint32_t(ls[mesh]) << 8 | ls[(mesh + 1) & kSpuLsMask];
    constexpr uint32_t kSlots = 272;
    const auto clear = [&](uint32_t a, uint32_t size) {
        return inside(a, size) && !overlap(a, size, out, 16 * count) && !overlap(a, size, stack, kSlots);
    };
    if ((mesh & 1) || !fits(out, 16 * count) || !fits(stack, kSlots) || overlap(out, 16 * count, stack, kSlots) || !clear(positions, 6 * count + 2) ||
        !clear(bones, 4 * count) || !clear(weights, 4 * count) || scale - 0x00800000u >= 0x7F000000u)
        SPU_NATIVE_DECLINE;
    uint32_t used = 0;
    for (uint32_t i = 0; i < 4 * count; ++i) used = std::max(used, ls[bones + i] + 1u);
    if (!fits(matrices, 48 * used) || !clear(matrices, 48 * used)) SPU_NATIVE_DECLINE;
    Bone bone[256];
    for (uint32_t i = 0; i < used; ++i) {
        const uint8_t* m = ls + matrices + 48 * i;
        bone[i].r01 = floats(_mm256_loadu_si256(reinterpret_cast<const I8*>(m)));
        bone[i].r2 = floats(load16(m + 32));
    }
    const __m128i halves = _mm_setr_epi8(-1, -1, 1, 0, -1, -1, 3, 2, -1, -1, 5, 4, -1, -1, -1, -1);
    const F4 size = _mm_set1_ps(std::bit_cast<float>(scale)), no_sign = _mm_castsi128_ps(vset(0x7FFFFFFFu));
    const F4 to_weight = _mm_set1_ps(std::bit_cast<float>(0x3B808080u)), to_position = _mm_set1_ps(std::bit_cast<float>(0x380000FFu));
    F4 most = guest_order(x.gpr[45]);
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* b = ls + bones + 4 * i;
        const Bone* const four[4] = {bone + b[0], bone + b[1], bone + b[2], bone + b[3]};
        const F4 w = _mm_mul_ps(_mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_loadu_si32(ls + weights + 4 * i))), to_weight);
        const __m128i packed = _mm_shuffle_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(ls + positions + 6 * i)), halves);
        const F4 p = _mm_mul_ps(_mm_mul_ps(size, _mm_cvtepi32_ps(_mm_srai_epi32(packed, 16))), to_position);
        Vertex v = move_vertex<Fast>(four, w, p);
        if (any_nan(v.position)) [[unlikely]] v = move_vertex<Exact>(four, w, p);
        store1(ls + out + 16 * i, v.position);
        most = larger(most, _mm_and_ps(v.position, no_sign));
        // The program also leaves the matrices of the last group and of the last vertex on its stack.
        const uint32_t whole = count & ~3u;
        if (i + 1 == count || (i < whole && i + 4 >= whole)) [[unlikely]] {
            static constexpr uint32_t kSlot[4] = {32, 176, 128, 80};
            const uint32_t slot = stack + (i < whole ? kSlot[i & 3] : 224);
            store2(ls, slot, v.r01);
            store1(ls + slot + 32, v.r2);
        }
    }
    written(x, out, std::max(16 * count, 1u));
    written(x, stack, kSlots);
    most = larger(most, _mm_permute_ps(most, _MM_SHUFFLE(1, 0, 3, 2)));
    most = larger(most, _mm_permute_ps(most, _MM_SHUFFLE(0, 3, 2, 1)));
    set_vq(x.gpr[45], _mm_shuffle_epi32(_mm_castps_si128(most), 0x1B));
    SPU_NATIVE_GO(at - 0x10);
}

// ---------------------------------------------------------------- edges
namespace {

// Two edges from a to b. The third corners of their faces are c and d.
struct Edges {
    F8 a, b, c, d;
};
template <class M>
SLY4_SPU_INLINE F8 side(F8 normal, F8 to_light) {
    const F8 p = M::mul(normal, to_light), s = M::add(p, swizzle<1, 2, 3, 0>(p));
    return M::add(s, swizzle<2, 3, 0, 1>(s));
}
// Below zero where the light is in front of one face and behind the other.
template <class M>
SLY4_SPU_INLINE F8 sides(const Edges& e, F8 light) {
    const F8 ab = M::sub(e.a, e.b), cb = M::sub(e.c, e.b), ad = M::sub(e.a, e.d), to_light = M::sub(e.a, light);
    const F8 yzx = swizzle<1, 2, 0, 3>(ab), zxy = swizzle<2, 0, 1, 3>(ab);
    const F8 one = M::fnms(zxy, swizzle<1, 2, 0, 3>(cb), M::mul(yzx, swizzle<2, 0, 1, 3>(cb)));
    const F8 other = M::fnms(zxy, swizzle<1, 2, 0, 3>(ad), M::mul(yzx, swizzle<2, 0, 1, 3>(ad)));
    return M::mul(side<M>(one, to_light), side<M>(other, to_light));
}
SLY4_SPU_INLINE __m128i fixed_point(F4 v) { return vto_s32_sat(_mm_mul_ps(v, vpow2(14))); }
SLY4_SPU_INLINE __m128i low_halves(F4 a, F4 b) {
    const __m128i order = _mm_setr_epi8(1, 0, 5, 4, 9, 8, 13, 12, -1, -1, -1, -1, -1, -1, -1, -1);
    return _mm_unpacklo_epi64(_mm_shuffle_epi8(fixed_point(a), order), _mm_shuffle_epi8(fixed_point(b), order));
}
// Writes both edges, each over the last one if that was not kept.
template <class M>
SLY4_SPU_INLINE uint8_t* put_edges(uint8_t* to, F8 a, F8 b, uint32_t kept) {
    const auto put = [&](F4 from, F4 until, uint32_t mask) __attribute__((always_inline)) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(to), low_halves(from, until));
        to += (mask & 15) == 15 ? 16 : 0;
    };
    put(_mm256_castps256_ps128(a), _mm256_castps256_ps128(b), kept);
    put(_mm256_extractf128_ps(a, 1), _mm256_extractf128_ps(b, 1), kept >> 4);
    return to;
}
[[gnu::cold, gnu::noinline]] uint8_t* edges_exact(uint8_t* to, const Edges& e, F8 light, F8 scale) {
    const F8 s = sides<Exact>(e, light), zero = _mm256_setzero_ps();
    const auto below = [&](int i) { return uint32_t(_mm_movemask_ps(_mm_castsi128_ps(vfcgt(_mm_setzero_ps(), Exact::half(s, i))))); };
    return put_edges<Exact>(to, Exact::fma(Exact::add(e.a, zero), scale, zero), Exact::fma(Exact::sub(e.b, zero), scale, zero), below(0) | below(1) << 4);
}
SLY4_SPU_INLINE uint8_t* edges(uint8_t* to, const Edges& e, F8 light, F8 scale) {
    const F8 s = sides<Fast>(e, light), a = _mm256_mul_ps(e.a, scale), b = _mm256_mul_ps(e.b, scale);
    if (nan_in(s, a, b, b)) [[unlikely]] return edges_exact(to, e, light, scale);
    return put_edges<Fast>(to, a, b, uint32_t(_mm256_movemask_ps(_mm256_cmp_ps(s, _mm256_setzero_ps(), _CMP_LT_OQ))));
}

// The corners of two edges: five bytes for each, the upper eight bits of the four numbers and then the
// lower two of all.
struct Corners {
    __m256i mask, base;
    SLY4_SPU_INLINE I8 numbers(const uint8_t* p) const {
        const I8 v = _mm256_broadcastsi128_si256(load16(p));
        const I8 upper = _mm256_shuffle_epi8(v, _mm256_setr_epi8(0, -1, -1, -1, 1, -1, -1, -1, 2, -1, -1, -1, 3, -1, -1, -1,
                                                                 5, -1, -1, -1, 6, -1, -1, -1, 7, -1, -1, -1, 8, -1, -1, -1));
        const I8 lower = _mm256_shuffle_epi8(v, _mm256_setr_epi8(4, -1, -1, -1, 4, -1, -1, -1, 4, -1, -1, -1, 4, -1, -1, -1,
                                                                 9, -1, -1, -1, 9, -1, -1, -1, 9, -1, -1, -1, 9, -1, -1, -1));
        const I8 two = _mm256_and_si256(_mm256_srlv_epi32(lower, _mm256_setr_epi32(0, 2, 4, 6, 0, 2, 4, 6)), _mm256_set1_epi32(3));
        return _mm256_and_si256(_mm256_or_si256(_mm256_slli_epi32(upper, 2), two), mask);
    }
    SLY4_SPU_INLINE void addresses(const uint8_t* p, uint32_t (&a)[8]) const {
        const I8 v = _mm256_add_epi32(_mm256_slli_epi32(numbers(p), 4), base);
        _mm256_storeu_si256(reinterpret_cast<I8*>(a), _mm256_and_si256(v, _mm256_set1_epi32(kSpuLsMask & ~15u)));
    }
};

}  // namespace

// Four edges at a time. The registers hold the corners of the first four already, and in the end those
// of the four after the last, as the program reads ahead.
SLY4_SPU_CC SpuStep shadow_edges(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    static constexpr uint8_t kCorner[4][4] = {{37, 38, 34, 31}, {52, 56, 12, 14}, {53, 57, 30, 39}, {51, 55, 25, 10}};
    const uint32_t groups = x.gpr[65].pref(), list = x.gpr[35].pref(), vertices = x.gpr[48].pref(), out = x.gpr[69].pref(), mask = x.gpr[50].pref();
    if (!groups || groups > kSpuLsSize / 20 || !inside(list, 20 * groups + 16) || !fits(out, 64 * groups) || (vertices & 15) ||
        overlap(list, 20 * groups + 16, out, 64 * groups) || !holds(x.gpr[36], 0) ||
        !holds(x.gpr[61], 0x04050607, 0x08090A0B, 0x00010203, 0x0C0D0E0F) || !holds(x.gpr[60], 0x08090A0B, 0x00010203, 0x04050607, 0x0C0D0E0F) ||
        !holds(x.gpr[59], 0x04050607, 0x08090A0B, 0x0C0D0E0F, 0x10111213) || !holds(x.gpr[58], 0x08090A0B, 0x0C0D0E0F, 0x10111213, 0x14151617) ||
        !holds(x.gpr[68], 0x02030607, 0x0A0B0E0F, 0x12131617, 0x1A1B1E1F))
        SPU_NATIVE_DECLINE;
    const Corners corners{_mm256_set1_epi32(int(mask)), _mm256_set1_epi32(int(vertices))};
    I8 highest = _mm256_setzero_si256(), lowest = _mm256_set1_epi32(-1);
    for (uint32_t i = 0; i + 1 < groups; ++i)
        for (uint32_t k = 0; k < 20; k += 10) {
            const I8 v = corners.numbers(ls + list + 20 * i + k);
            highest = _mm256_max_epu32(highest, v);
            lowest = _mm256_min_epu32(lowest, v);
        }
    if (groups > 1) {
        const auto of = [](I8 v, auto pick) {
            alignas(32) uint32_t w[8];
            _mm256_store_si256(reinterpret_cast<I8*>(w), v);
            return *pick(w, w + 8);
        };
        const uint32_t low = of(lowest, [](auto a, auto b) { return std::min_element(a, b); }), high = of(highest, [](auto a, auto b) { return std::max_element(a, b); });
        if (high >= kSpuLsSize / 16 || !fits(vertices + 16 * low, 16 * (high - low + 1)) || overlap(vertices + 16 * low, 16 * (high - low + 1), out, 64 * groups))
            SPU_NATIVE_DECLINE;
    }
    const F8 light = both(guest_order(x.gpr[64])), scale = both(guest_order(x.gpr[62]));
    uint8_t* to = ls + out;
    for (int k = 0; k < 4; k += 2) {
        const auto corner = [&](int i) { return _mm256_set_m128(guest_order(x.gpr[kCorner[k + 1][i]]), guest_order(x.gpr[kCorner[k][i]])); };
        to = edges(to, {corner(0), corner(1), corner(2), corner(3)}, light, scale);
    }
    const uint8_t* p = ls + list;
    for (uint32_t i = 1; i < groups; ++i, p += 20)
        for (uint32_t k = 0; k < 20; k += 10) {
            uint32_t a[8];
            corners.addresses(p + k, a);
            const auto corner = [&](int c) __attribute__((always_inline)) { return floats(_mm256_inserti128_si256(_mm256_castsi128_si256(load16(ls + a[c])), load16(ls + a[c + 4]), 1)); };
            to = edges(to, {corner(0), corner(1), corner(2), corner(3)}, light, scale);
        }
    for (int k = 0; k < 4; k += 2) {
        uint32_t a[8];
        corners.addresses(p + 5 * k, a);
        for (int i = 0; i < 8; ++i) ls_read_quad(ls, a[i], x.gpr[kCorner[k + i / 4][i & 3]]);
    }
    const uint32_t size = uint32_t(to - (ls + out));
    written(x, out, std::min(size + 16, 64 * groups));
    x.gpr[69].w[3] += size;
    SPU_NATIVE_GO(at + 0x6C8);
}

}  // namespace sly4
