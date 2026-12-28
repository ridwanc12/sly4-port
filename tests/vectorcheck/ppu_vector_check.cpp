// Compares the PPU vector instructions with the lane by lane reference
// (ppu_sem_vmx_reference.inl) on random and special values: ppu_vector_check [ROUNDS] [SEED]
// Built for both sets of forms; the one of the translated code needs VSCR[NJ].
#include "cpu/ppu_semantics.h"

namespace sly4::ref {
using namespace sly4::sem;
template <ppu::Op O>
inline PpuStep op(PPUContext& c, GuestMemory& mem, ppu::Insn in);
}  // namespace sly4::ref

#define sem ref
#include "ppu_sem_vmx_reference.inl"
#undef sem

#include <cstdio>
#include <cstdlib>
#include <random>

using namespace sly4;
using ppu::Insn;
using ppu::Op;

namespace {

GuestMemory g_mem;  // no guest memory: the loads and stores are not compared here

uint32_t value(std::mt19937& g) {
    static const uint32_t kSpecial[] = {0,           0x80000000u, 1,           0x807FFFFFu, 0x00800000u, 0x80800000u, 0x3F800000u, 0xBF800000u,
                                        0x7F7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F800001u, 0xFFA00000u, 0x4F000000u, 0xCF000000u,
                                        0x00010203u, 0x10111213u, 0x1F0F1E0Eu, 0x0000001Fu, 0x7FFFFFFFu, 0xFFFFFFFFu, 0x4F800000u};
    const uint32_t k = g(), v = g();
    if ((k & 7) == 0) return kSpecial[(k >> 3) % (sizeof(kSpecial) / 4)];
    return (k & 7) < 4 ? (v & 0x807FFFFFu) | (0x70 + ((k >> 3) & 31)) << 23 : v;  // ordinary sizes
}

// A result a hair below the smallest normal number: the host makes it zero, the reference
// rounds it up to that number. The reference takes the host's answer there.
void accept_flushed(const Vec128& host, Vec128& reference) {
    for (int i = 0; i < 4; ++i) {
        uint32_t h, r;
        std::memcpy(&h, host.b + 4 * i, 4);
        std::memcpy(&r, reference.b + 4 * i, 4);
        if ((r & 0x7FFFFFFFu) == 0x00800000u && h == (r & 0x80000000u)) std::memcpy(reference.b + 4 * i, &h, 4);
    }
}

template <Op O>
bool check(const char* name, long rounds, std::mt19937& g) {
    PPUContext a{}, b{};
    for (long n = 0; n < rounds; ++n) {
        const uint32_t mode = g();
        for (int r = 1; r < 5; ++r)
            for (int i = 0; i < 4; ++i) {
                uint32_t v = value(g);
                if (i && (mode & 3) == 0) std::memcpy(&v, a.vr[r].b, 4);          // a splat
                if (r == 2 && (mode & 12) == 0) std::memcpy(&v, a.vr[1].b + 4 * i, 4);  // equal operands
                std::memcpy(a.vr[r].b + 4 * i, &v, 4);
            }
        std::memcpy(b.vr, a.vr, sizeof(a.vr));
        const bool nj = sem::kHostFloats || (mode & 16);
        a.vscr = b.vscr = nj ? vscr::NJ : 0;
        Vec128 before[5];
        std::memcpy(before, a.vr, sizeof(before));
        // vD 5, vA 1 (random for the immediates), vB 2, vC 3 / shift count, Rc.
        uint32_t w = 5u << 21 | 1u << 16 | 2u << 11 | 3u << 6;
        if (std::strncmp(name, "vsplt", 5) == 0 || std::strncmp(name, "vcf", 3) == 0 || std::strncmp(name, "vct", 3) == 0) w = (w & ~(31u << 16)) | (g() & 31) << 16;
        if (std::strcmp(name, "vsldoi") == 0) w = (w & ~(31u << 6)) | (g() & 15) << 6;
        if (std::strncmp(name, "vcmp", 4) == 0) w |= 1u << 10;
        const Insn in{O, w};
        if constexpr (sem::kHostFloats) {
            const fp::HostFloatMode floats;
            sem::op<O>(a, g_mem, in);
        } else {
            sem::op<O>(a, g_mem, in);
        }
        ref::op<O>(b, g_mem, in);
        if constexpr (O == Op::vmaddfp || O == Op::vnmsubfp)
            if (sem::kHostFloats) accept_flushed(a.vr[5], b.vr[5]);
        bool same = std::memcmp(a.vr, b.vr, sizeof(a.vr)) == 0 && a.vscr == b.vscr;
        for (int f = 0; f < 8; ++f) same = same && a.crf(f) == b.crf(f);
        if (!same) {
            std::printf("%s w=%08X nj=%d differs\n", name, w, int(nj));
            const Vec128* rows[] = {&before[1], &before[2], &before[3], &a.vr[5], &b.vr[5]};
            const char* names[] = {"A", "B", "C", "vector", "reference"};
            for (int r = 0; r < 5; ++r) {
                std::printf("  %-9s", names[r]);
                for (int i = 15; i >= 0; --i) std::printf("%02X%s", rows[r]->b[i], i % 4 ? "" : " ");
                std::printf("\n");
            }
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const long rounds = argc > 1 ? std::atol(argv[1]) : 200000;
    std::mt19937 g(argc > 2 ? unsigned(std::atoi(argv[2])) : 1);
    int count = 0, failed = 0;
#define CHECK(n) ++count, failed += !check<Op::n>(#n, rounds, g);
    CHECK(vand) CHECK(vandc) CHECK(vor) CHECK(vxor) CHECK(vnor) CHECK(vsel) CHECK(vperm) CHECK(vsldoi)
    CHECK(vaddubm) CHECK(vadduhm) CHECK(vadduwm) CHECK(vsububm) CHECK(vsubuhm) CHECK(vsubuwm)
    CHECK(vmaxsw) CHECK(vminsw) CHECK(vmaxuw) CHECK(vminuw) CHECK(vmaxsh) CHECK(vminsh) CHECK(vmaxub) CHECK(vminub)
    CHECK(vslw) CHECK(vsrw) CHECK(vsraw) CHECK(vslo) CHECK(vsro)
    CHECK(vmrghb) CHECK(vmrglb) CHECK(vmrghh) CHECK(vmrglh) CHECK(vmrghw) CHECK(vmrglw)
    CHECK(vspltb) CHECK(vsplth) CHECK(vspltw) CHECK(vspltisb) CHECK(vspltish) CHECK(vspltisw)
    CHECK(vcmpequb) CHECK(vcmpequh) CHECK(vcmpequw) CHECK(vcmpgtub) CHECK(vcmpgtuh) CHECK(vcmpgtuw)
    CHECK(vcmpgtsb) CHECK(vcmpgtsh) CHECK(vcmpgtsw)
    CHECK(vaddfp) CHECK(vsubfp) CHECK(vmaxfp) CHECK(vminfp) CHECK(vmaddfp) CHECK(vnmsubfp) CHECK(vrefp) CHECK(vrsqrtefp)
    CHECK(vrfin) CHECK(vrfiz) CHECK(vrfip) CHECK(vrfim) CHECK(vctuxs) CHECK(vctsxs)
    CHECK(vexptefp) CHECK(vlogefp) CHECK(vcmpbfp) CHECK(vcfux) CHECK(vcfsx) CHECK(vcmpeqfp) CHECK(vcmpgefp) CHECK(vcmpgtfp)
    std::printf("%d instructions, %ld rounds each, %d different\n", count, rounds, failed);
    return failed ? 1 : 0;
}
