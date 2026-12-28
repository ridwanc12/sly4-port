// Floating-point semantics: thin per-instruction wrappers over the FP core (ppu_fpu.h, with
// inline forms in ppu_fpu_fast.h).
#pragma once

#include "cpu/ppu_fpu_fast.h"

namespace sly4::sem {
inline namespace SLY4_SEM_SET {

// ---------------- the inline forms in translated code, the exact core elsewhere
inline Fpr load_single(u32 w) {
    if constexpr (kHostFloats) return {fp::fast::load_single(w)};
    else return {std::bit_cast<double>(fp::single_to_double(w))};
}
inline u32 store_single(Fpr x) { return kHostFloats ? fp::fast::store_single(x.value) : fp::double_to_single_store(x); }
template <fp::Arith K, bool Single>
inline void arith(PPUContext& c, u32 d, Fpr A, Fpr B, Fpr C) {
    if constexpr (kHostFloats) c.fpr[d].value = fp::fast::arith<K, Single>(A.value, B.value, C.value);
    else fp::arith(c, d, A, B, C, K, Single);
}
template <bool Word, bool TowardZero>
inline void convert_to_int(PPUContext& c, u32 d, Fpr B) {
    if constexpr (kHostFloats) c.fpr[d] = fp::fast::convert_to_int<Word, TowardZero>(B.value);
    else fp::convert_to_int(c, d, B, Word, TowardZero);
}
inline void frsqrte(PPUContext& c, u32 d, Fpr B) {
    if constexpr (kHostFloats) c.fpr[d].value = fp::fast::frsqrte(B.value);
    else fp::frsqrte(c, d, B);
}
inline void frsp(PPUContext& c, u32 d, Fpr B) {
    if constexpr (kHostFloats) c.fpr[d].value = fp::fast::frsp(B.value);
    else fp::frsp(c, d, B);
}
inline void fcfid(PPUContext& c, u32 d, Fpr B) {
    if constexpr (kHostFloats) c.fpr[d].value = double(s64(u64(B)));
    else fp::fcfid(c, d, B);
}
inline void fcmp(PPUContext& c, u32 bf, Fpr A, Fpr B, bool ordered) {
    if constexpr (kHostFloats) c.set_crf(bf, fp::fast::fcmp(A.value, B.value));
    else fp::fcmp(c, bf, A, B, ordered);
}

// ---------------- loads / stores
SLY4_SEM(lfs, c.fpr[d] = load_single(mem.read<uint32_t>(ea_d(c, in))))
SLY4_SEM(lfsx, c.fpr[d] = load_single(mem.read<uint32_t>(ea_x(c, in))))
SLY4_SEM(lfsu, const u64 ea = r[a] + static_cast<s64>(in.simm());
         c.fpr[d] = load_single(mem.read<uint32_t>(GuestAddr(ea))); r[a] = ea)
SLY4_SEM(lfsux, const u64 ea = r[a] + r[b]; c.fpr[d] = load_single(mem.read<uint32_t>(GuestAddr(ea)));
         r[a] = ea)
SLY4_SEM(lfd, c.fpr[d] = mem.read<uint64_t>(ea_d(c, in)))
SLY4_SEM(lfdx, c.fpr[d] = mem.read<uint64_t>(ea_x(c, in)))
SLY4_SEM(lfdu, const u64 ea = r[a] + static_cast<s64>(in.simm()); c.fpr[d] = mem.read<uint64_t>(GuestAddr(ea));
         r[a] = ea)
SLY4_SEM(lfdux, const u64 ea = r[a] + r[b]; c.fpr[d] = mem.read<uint64_t>(GuestAddr(ea)); r[a] = ea)
SLY4_SEM(stfs, mem.write<uint32_t>(ea_d(c, in), store_single(c.fpr[d])))
SLY4_SEM(stfsx, mem.write<uint32_t>(ea_x(c, in), store_single(c.fpr[d])))
SLY4_SEM(stfsu, const u64 ea = r[a] + static_cast<s64>(in.simm());
         mem.write<uint32_t>(GuestAddr(ea), store_single(c.fpr[d])); r[a] = ea)
SLY4_SEM(stfsux, const u64 ea = r[a] + r[b]; mem.write<uint32_t>(GuestAddr(ea), store_single(c.fpr[d]));
         r[a] = ea)
SLY4_SEM(stfd, mem.write<uint64_t>(ea_d(c, in), c.fpr[d]))
SLY4_SEM(stfdx, mem.write<uint64_t>(ea_x(c, in), c.fpr[d]))
SLY4_SEM(stfdu, const u64 ea = r[a] + static_cast<s64>(in.simm()); mem.write<uint64_t>(GuestAddr(ea), c.fpr[d]);
         r[a] = ea)
SLY4_SEM(stfdux, const u64 ea = r[a] + r[b]; mem.write<uint64_t>(GuestAddr(ea), c.fpr[d]); r[a] = ea)
SLY4_SEM(stfiwx, mem.write<uint32_t>(ea_x(c, in), uint32_t(c.fpr[d])))

// ---------------- arithmetic (Rc=1 copies FPSCR[0:3] to CR1)
#define SLY4_SEM_ARITH(name, kind, single)                                                       \
    SLY4_SEM(name, arith<fp::Arith::kind, single>(c, d, c.fpr[a], c.fpr[b], c.fpr[in.rc()]); \
             if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM_ARITH(fadd, Add, false)
SLY4_SEM_ARITH(fadds, Add, true)
SLY4_SEM_ARITH(fsub, Sub, false)
SLY4_SEM_ARITH(fsubs, Sub, true)
SLY4_SEM_ARITH(fmul, Mul, false)
SLY4_SEM_ARITH(fmuls, Mul, true)
SLY4_SEM_ARITH(fdiv, Div, false)
SLY4_SEM_ARITH(fdivs, Div, true)
SLY4_SEM_ARITH(fsqrt, Sqrt, false)
SLY4_SEM_ARITH(fsqrts, Sqrt, true)
SLY4_SEM_ARITH(fmadd, MAdd, false)
SLY4_SEM_ARITH(fmadds, MAdd, true)
SLY4_SEM_ARITH(fmsub, MSub, false)
SLY4_SEM_ARITH(fmsubs, MSub, true)
SLY4_SEM_ARITH(fnmadd, NMAdd, false)
SLY4_SEM_ARITH(fnmadds, NMAdd, true)
SLY4_SEM_ARITH(fnmsub, NMSub, false)
SLY4_SEM_ARITH(fnmsubs, NMSub, true)
#undef SLY4_SEM_ARITH
// An estimate on hardware; computed as 1/x correctly rounded to single.
SLY4_SEM(fres, arith<fp::Arith::Div, true>(c, d, Fpr{1.0}, c.fpr[b], Fpr{});
         if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(frsqrte, frsqrte(c, d, c.fpr[b]); if (in.rc_bit()) fp::set_cr1(c))

// ---------------- moves, select, conversions
SLY4_SEM(fsel, const double av = c.fpr[a].value; const Fpr yes = c.fpr[in.rc()], no = c.fpr[b];
         c.fpr[d] = av >= 0.0 ? yes : no; if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(fmr, c.fpr[d] = c.fpr[b]; if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(fneg, c.fpr[d].value = -c.fpr[b].value; if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(fabs, c.fpr[d].value = __builtin_fabs(c.fpr[b].value); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(fnabs, c.fpr[d].value = -__builtin_fabs(c.fpr[b].value); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(frsp, frsp(c, d, c.fpr[b]); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(fctiw, convert_to_int<true, false>(c, d, c.fpr[b]); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(fctiwz, convert_to_int<true, true>(c, d, c.fpr[b]); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(fctid, convert_to_int<false, false>(c, d, c.fpr[b]); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(fctidz, convert_to_int<false, true>(c, d, c.fpr[b]); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(fcfid, fcfid(c, d, c.fpr[b]); if (in.rc_bit()) fp::set_cr1(c))

// ---------------- compares and FPSCR
SLY4_SEM(fcmpu, fcmp(c, in.bf(), c.fpr[a], c.fpr[b], false))
SLY4_SEM(fcmpo, fcmp(c, in.bf(), c.fpr[a], c.fpr[b], true))
SLY4_SEM(mffs, c.fpr[d] = c.fpscr; if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(mtfsf, fp::mtfsf(c, in.flm(), c.fpr[b]); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(mtfsfi, fp::mtfsfi(c, in.bf(), (in.w >> 12) & 0xF); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(mtfsb0, fp::mtfsb0(c, d); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(mtfsb1, fp::mtfsb1(c, d); if (in.rc_bit()) fp::set_cr1(c))
SLY4_SEM(mcrfs, fp::mcrfs(c, in.bf(), in.bfa()))

}  // namespace SLY4_SEM_SET
}  // namespace sly4::sem
