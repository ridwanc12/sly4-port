// Compares the PPU float forms of the translated code (ppu_fpu_fast.h) with the interpreter
// on random and special values: ppu_float_check [ROUNDS] [SEED]
#include <cstdio>
#include <cstdlib>
#include <random>

#include "cpu/ppu_interpreter.h"

using namespace sly4;
using ppu::Insn;
using ppu::Op;

namespace {

GuestMemory g_mem;  // no guest memory: the loads and stores are checked on their own

uint64_t value(std::mt19937_64& g) {
    static const uint64_t kSpecial[] = {0,
                                        0x8000000000000000ull,
                                        0x3FF0000000000000ull,
                                        0xBFF0000000000000ull,
                                        0x7FF0000000000000ull,
                                        0xFFF0000000000000ull,
                                        0x7FF8000000000000ull,
                                        0xFFF4000000000001ull,
                                        0x7FEFFFFFFFFFFFFFull,
                                        0x0000000000000001ull,
                                        0x3810000000000000ull,    // 2^-126
                                        0x380FFFFFE0000000ull,    // below it
                                        0x36A0000000000000ull,    // 2^-149
                                        0x47EFFFFFE0000000ull,    // the largest single
                                        0x47EFFFFFF0000000ull,    // midpoint to infinity
                                        0x3FF0000010000000ull,    // midpoint of two singles
                                        0x3FF0000030000000ull,
                                        0x3FF0000010000001ull,
                                        0x41DFFFFFFFC00000ull,    // 2^31 - 1
                                        0x41DFFFFFFFE00000ull,    // 2^31 - 0.5
                                        0xC1E0000000000000ull,    // -2^31
                                        0xC1E0000000200000ull,
                                        0x43E0000000000000ull,    // 2^63
                                        0xC3E0000000000000ull,
                                        0x3FE0000000000000ull,
                                        0x4004000000000000ull};   // 2.5
    const uint64_t k = g(), v = g();
    switch (k & 7) {
        case 0: return kSpecial[(k >> 3) % (sizeof(kSpecial) / 8)];
        case 1: return v;                                                                         // any bits
        case 2: return (v & 0x800FFFFFFFFFFFFFull) | (0x3FF - 16 + ((k >> 3) & 31)) << 52;        // ordinary doubles
        case 3: return (v & 0x800FFFFFF0000000ull) | 0x10000000 | (0x3FF - 4 + ((k >> 3) & 7)) << 52;  // midpoints
        case 4: return (v & 0x800FFFFFE0000000ull) | (0x381 - 30 + ((k >> 3) & 63)) << 52;        // small singles
        case 5: return std::bit_cast<uint64_t>(double(int32_t(v) >> ((k >> 3) & 31)) * 0.5);      // near integers
        default: return (v & 0x800FFFFFE0000000ull) | (0x3FF - 16 + ((k >> 3) & 31)) << 52;       // ordinary singles
    }
}

// Doubles below 2^-1022 are zero for the translated code.
uint64_t flushed(uint64_t x) { return (x << 1 >> 53) ? x : x & 0x8000000000000000ull; }

template <Op O>
bool check(const char* name, long rounds, std::mt19937_64& g) {
    PPUContext a{}, b{};
    // The ISA asks for singles as the operands of a single operation.
    const size_t length = std::strlen(name);
    const bool single = name[length - 1] == 's' && O != Op::fabs && O != Op::fnabs;
    const bool integer = O == Op::fcfid || (O == Op::fctiw || O == Op::fctiwz || O == Op::fctid || O == Op::fctidz);
    // frD 4, frA 1, frB 2, frC 3; the compares write CR field 1.
    const uint32_t w = 4u << 21 | 1u << 16 | 2u << 11 | 3u << 6;
    for (long n = 0; n < rounds; ++n) {
        for (int r = 1; r < 5; ++r) {
            uint64_t v = value(g);
            if (single) v = std::bit_cast<uint64_t>(double(float(std::bit_cast<double>(v))));
            if (O != Op::fcfid) v = flushed(v);
            a.fpr[r] = b.fpr[r] = v;
        }
        if ((g() & 15) == 0) a.fpr[2] = b.fpr[2] = a.fpr[1];
        // frsqrte is an estimate, and only its forms for the nearest mode agree in the last bit.
        a.fpscr = b.fpscr = (g() & 7) || O == Op::frsqrte ? 0 : uint32_t(g() & 3);
        a.cr = b.cr = 0;
        {
            const fp::HostFloatMode floats;
            fp::set_host_rounding(a.fpscr);
            sem::op<O>(a, g_mem, Insn{O, w});
        }
        ppu_execute(b, g_mem, Insn{O, w});
        const uint64_t want = integer ? uint64_t(b.fpr[4]) : flushed(b.fpr[4]);
        if (a.fpr[4] != want || a.cr != b.cr) {
            std::printf("%s differs, RN %u: A %016llX B %016llX C %016llX: fast %016llX cr %08X, exact %016llX cr %08X\n", name,
                        unsigned(a.fpscr & 3), (unsigned long long)a.fpr[1], (unsigned long long)a.fpr[2],
                        (unsigned long long)a.fpr[3], (unsigned long long)a.fpr[4], a.cr, (unsigned long long)b.fpr[4], b.cr);
            return false;
        }
    }
    return true;
}

bool check_single(std::mt19937_64& g, long rounds) {
    for (long n = 0; n < rounds; ++n) {
        const uint64_t v = value(g);
        const uint32_t w = (n & 1) ? uint32_t(g()) : uint32_t(g()) & 0x807FFFFFu;
        const fp::HostFloatMode floats;
        if (sem::load_single(w) != fp::single_to_double(w) ||
            fp::fast::store_single(std::bit_cast<double>(v)) != fp::double_to_single_store(v)) {
            std::printf("lfs/stfs differ: %08X %016llX\n", w, (unsigned long long)v);
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const long rounds = argc > 1 ? std::atol(argv[1]) : 200000;
    std::mt19937_64 g(argc > 2 ? unsigned(std::atoi(argv[2])) : 1);
    int count = 1, failed = !check_single(g, rounds * 10);
#define CHECK(n) ++count, failed += !check<Op::n>(#n, rounds, g);
    CHECK(fadd) CHECK(fadds) CHECK(fsub) CHECK(fsubs) CHECK(fmul) CHECK(fmuls) CHECK(fdiv) CHECK(fdivs)
    CHECK(fsqrt) CHECK(fsqrts) CHECK(fmadd) CHECK(fmadds) CHECK(fmsub) CHECK(fmsubs) CHECK(fnmadd) CHECK(fnmadds)
    CHECK(fnmsub) CHECK(fnmsubs) CHECK(fres) CHECK(frsqrte) CHECK(frsp) CHECK(fcfid)
    CHECK(fctiw) CHECK(fctiwz) CHECK(fctid) CHECK(fctidz) CHECK(fcmpu) CHECK(fcmpo)
    CHECK(fsel) CHECK(fmr) CHECK(fneg) CHECK(fabs) CHECK(fnabs)
    std::printf("%d checks, %ld rounds each, %d different\n", count, rounds, failed);
    return failed ? 1 : 0;
}
