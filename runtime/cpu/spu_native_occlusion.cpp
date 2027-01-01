// The loop that looks for an object behind something large, for the host (docs/SPU.md, "Loops written by hand").
#include "cpu/spu_native_ops.h"

namespace sly4 {

using namespace spu_host;

namespace {

// Above zero as the SPU compares: a number without an exponent is zero, and there is no NaN.
SLY4_SPU_INLINE uint32_t positive(F4 v) {
    return uint32_t(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(_mm_castps_si128(v), _mm_set1_epi32(0x007FFFFF)))));
}
SLY4_SPU_INLINE uint32_t positive(F8 v) {
    return uint32_t(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpgt_epi32(_mm256_castps_si256(v), _mm256_set1_epi32(0x007FFFFF)))));
}
// Bits 0 to 19 are the planes of four volumes, five for each. The result has the first bit of each volume with all five.
SLY4_SPU_INLINE uint32_t whole_volumes(uint32_t planes) {
    return planes & planes >> 1 & planes >> 2 & planes >> 3 & planes >> 4 & 0x08421u;
}
SLY4_SPU_INLINE F8 columns(const uint8_t* p) {  // of two groups of four planes
    return floats(_mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))),
                                          _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 64)), 1));
}
SLY4_SPU_INLINE F4 lane(F4 v, int i) { return _mm_set1_ps(v[i]); }

constexpr uint32_t kGroups = 5, kRecord = kGroups * 64;

struct Box {
    F4 center[3], axis[3][3], extent[3], radius;
};
struct Behind {  // volumes
    uint32_t ball = 0, box = 0;
};

// As the program does it, for the few records that pass the first test.
[[gnu::noinline]] Behind exactly(const uint8_t* record, const Box& b) {
    uint32_t ball = 0, box = 0;
    for (uint32_t g = 0; g < kGroups; ++g) {
        const uint8_t* p = record + 64 * g;
        const F4 n[3] = {floats(load16(p)), floats(load16(p + 16)), floats(load16(p + 32))};
        const auto dot = [&](const F4 (&v)[3], F4 from) { return Exact::fma(n[2], v[2], Exact::fma(n[1], v[1], Exact::fma(n[0], v[0], from))); };
        const F4 distance = dot(b.center, floats(load16(p + 48)));
        F4 reach = _mm_setzero_ps();
        for (int a = 0; a < 3; ++a)
            reach = Exact::fma(b.extent[a], _mm_and_ps(dot(b.axis[a], _mm_setzero_ps()), _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))), reach);
        ball |= positive(Exact::sub(distance, b.radius)) << (4 * g);
        box |= positive(Exact::sub(distance, reach)) << (4 * g);
    }
    return {whole_volumes(ball), whole_volumes(box)};
}

}  // namespace

// $61 is the ball around an object, $32 its box and $98 the size of the list of volumes. The object is hidden if the ball or the
// box is on the inner side of all five planes of a volume. Either needs its centre there, so most records are done after that.
SLY4_SPU_CC SpuStep behind_volumes(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at) {
    constexpr uint32_t kOrders = 0xCF37D0 - 0xCF1E10, kBall = 0xCF2408 - 0xCF1E10, kDone = 0xCF285C - 0xCF1E10;
    const auto r = [&](int i) { return x.gpr[i].pref(); };
    const uint32_t list = 0x85F0 + r(126), size = r(98);
    const uint32_t records = size ? (size + kRecord - 1) / kRecord : 1;
    alignas(16) static constexpr uint8_t orders[3][16] = {{12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27},
                                                          {4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19},
                                                          {8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23}};
    const F4 ball = floats(raw(ls, r(61)));
    Box b;
    for (int i = 0; i < 3; ++i) {
        const F4 axis = floats(raw(ls, r(32) + 16 * uint32_t(i)));
        b.center[i] = lane(ball, i);
        b.extent[i] = _mm_castsi128_ps(vset(r(29 - i)));
        for (int k = 0; k < 3; ++k) b.axis[i][k] = lane(axis, k);
    }
    b.radius = lane(ball, 3);
    if (r(109) != list || size > kSpuLsSize || !fits(list, kRecord * records) || !holds(x.gpr[26], 0) || !holds(x.gpr[19], 0x00010203) ||
        !fits((at + kOrders) & kSpuLsMask, sizeof(orders)) || std::memcmp(ls + ((at + kOrders) & kSpuLsMask), orders, sizeof(orders)) != 0 ||
        int32_t(r(29)) < 0 || int32_t(r(28)) < 0 || int32_t(r(27)) < 0)
        SPU_NATIVE_DECLINE;
    Behind found;
    if (positive(b.radius)) {
        const F8 cx = _mm256_set_m128(b.center[0], b.center[0]), cy = _mm256_set_m128(b.center[1], b.center[1]),
                 cz = _mm256_set_m128(b.center[2], b.center[2]);
        const uint8_t* p = ls + list;
        for (uint32_t i = 0; i < records && !(found.ball | found.box); ++i, p += kRecord) {
            const auto two = [&](const uint8_t* q) __attribute__((always_inline)) {
                return _mm256_fmadd_ps(columns(q + 32), cz, _mm256_fmadd_ps(columns(q + 16), cy, _mm256_fmadd_ps(columns(q), cx, columns(q + 48))));
            };
            const auto one = [&](int k) __attribute__((always_inline)) { return floats(load16(p + 256 + 16 * k)); };
            const F8 d01 = two(p), d23 = two(p + 128);
            const F4 d4 = _mm_fmadd_ps(one(2), b.center[2], _mm_fmadd_ps(one(1), b.center[1], _mm_fmadd_ps(one(0), b.center[0], one(3))));
            const uint32_t planes = positive(d01) | positive(d23) << 8 | positive(d4) << 16;
            if (whole_volumes(planes) || nan_in(d01, d23) || any_nan(d4)) [[unlikely]] found = exactly(p, b);
        }
    }
    // The address of the second group of planes, which the program reads again later.
    for (int i = 0; i < 4; ++i) x.gpr[81].w[i] = x.gpr[126].w[i] + 0x8640;
    if (found.ball) {
        set_vq(x.gpr[7], _mm_set_epi32(int(found.ball >> 10 & 1), 0, 0, 0));
        SPU_NATIVE_GO(at + kBall);
    }
    set_vq(x.gpr[7], _mm_set_epi32(found.box ? 0 : 1, 1, 1, 1));
    SPU_NATIVE_GO(at + kDone);
}

}  // namespace sly4
