#include "ppu/ppu_usage.h"

#include <string_view>

namespace sly4::ppu {

namespace {

using S = std::string_view;

bool updates_ra(Op op) {
    switch (op) {
        case Op::lwzu: case Op::lbzu: case Op::lhzu: case Op::lhau: case Op::ldu: case Op::stwu: case Op::stbu:
        case Op::sthu: case Op::stdu: case Op::lfsu: case Op::lfdu: case Op::stfsu: case Op::stfdu: case Op::lwzux:
        case Op::lbzux: case Op::lhzux: case Op::lhaux: case Op::lwaux: case Op::ldux: case Op::stwux: case Op::stbux:
        case Op::sthux: case Op::stdux: case Op::lfsux: case Op::lfdux: case Op::stfsux: case Op::stfdux:
            return true;
        default: return false;
    }
}

// With twice the same register the result does not depend on it: how compilers clear one.
bool same_gives_constant(Op op) {
    switch (op) {
        case Op::xor_: case Op::vxor: case Op::vandc: case Op::vsububm: case Op::vsubuhm: case Op::vsubuwm: case Op::vcmpequb:
        case Op::vcmpequh: case Op::vcmpequw: case Op::crxor: case Op::creqv: case Op::crandc: case Op::crorc:
            return true;
        default: return false;
    }
}

// Vector operations that can set VSCR[SAT].
bool saturates(Op op) {
    switch (op) {
        case Op::vmhaddshs: case Op::vmhraddshs: case Op::vmsumuhs: case Op::vmsumshs: case Op::vaddubs: case Op::vadduhs:
        case Op::vadduws: case Op::vaddsbs: case Op::vaddshs: case Op::vaddsws: case Op::vsububs: case Op::vsubuhs:
        case Op::vsubuws: case Op::vsubsbs: case Op::vsubshs: case Op::vsubsws: case Op::vpkuhus: case Op::vpkuwus:
        case Op::vpkshus: case Op::vpkswus: case Op::vpkshss: case Op::vpkswss: case Op::vsum4ubs: case Op::vsum4sbs:
        case Op::vsum4shs: case Op::vsum2sws: case Op::vsumsws: case Op::vctuxs: case Op::vctsxs:
            return true;
        default: return false;
    }
}

struct Builder {
    const Insn& in;
    Usage u;

    void rg(uint32_t n) { u.reads.gpr |= 1u << n; }
    void wg(uint32_t n) { u.writes.gpr |= 1u << n; }
    void rf(uint32_t n) { u.reads.fpr |= 1u << n; }
    void wf(uint32_t n) { u.writes.fpr |= 1u << n; }
    void rv(uint32_t n) { u.reads.vr |= 1u << n; }
    void wv(uint32_t n) { u.writes.vr |= 1u << n; }
    void r(uint32_t m) { u.reads.misc |= m; }
    void rw(uint32_t m) { u.reads.misc |= m; u.writes.misc |= m; }
    void w(uint32_t m) { u.writes.misc |= m; }
    void ra0() { if (in.ra()) rg(in.ra()); }
    void compare(uint32_t field) { u.writes.cr |= RegSet::cr_field(field); r(RegSet::SO_OV); }
    void record(bool rc) { if (rc) compare(0); }
    void record_fp() { if (in.rc_bit()) { u.writes.cr |= RegSet::cr_field(1); r(RegSet::FPSCR); } }

    void address(bool indexed) {
        if (updates_ra(in.op)) { rg(in.ra()); wg(in.ra()); }
        else ra0();
        if (indexed) rg(in.rb());
    }
    void build();
};

void Builder::build() {
    const S name = mnemonic(in.op);
    const bool store = name.starts_with("st");
    const uint32_t d = in.rd(), a = in.ra(), b = in.rb(), c = in.rc();
    if (in.op == Op::mffs || in.op == Op::mtfsf) {
        in.op == Op::mffs ? wf(d) : rf(b);
        in.op == Op::mffs ? r(RegSet::FPSCR) : rw(RegSet::FPSCR);
        record_fp();
        u.opaque = true;
        return;
    }
    switch (form(in.op)) {
        case Form::D_RT_RA0_SI: wg(d); ra0(); return;
        case Form::D_RT_RA_SI:
            wg(d); rg(a);
            if (in.op != Op::mulli) w(RegSet::CA);
            record(in.op == Op::addic_);
            return;
        case Form::D_RA_RS_UI:
            if (in.op == Op::ori && a == d && !in.uimm()) return;  // nop
            wg(a); rg(d); record(in.op == Op::andi_ || in.op == Op::andis_); return;
        case Form::D_CMPI: case Form::D_CMPLI: rg(a); compare(in.bf()); return;
        case Form::X_CMP: rg(a); rg(b); compare(in.bf()); return;
        case Form::D_MEM_R: case Form::DS_MEM_R: case Form::X_MEM_R:
            if (in.op == Op::lmw || in.op == Op::stmw) break;
            if (in.op == Op::stwcx_ || in.op == Op::stdcx_) compare(0), u.opaque = true;
            address(form(in.op) == Form::X_MEM_R);
            store ? rg(d) : wg(d);
            return;
        case Form::D_MEM_F: case Form::X_MEM_F:
            address(form(in.op) == Form::X_MEM_F);
            store ? rf(d) : wf(d);
            return;
        case Form::X_MEM_V: ra0(); rg(b); store ? rv(d) : wv(d); return;
        case Form::X_MEM_RES: wg(d); ra0(); rg(b); u.opaque = true; return;
        case Form::X_CACHE: case Form::X_DCBT: ra0(); rg(b); return;
        case Form::X_SYNC: return;
        case Form::NONE:
            if (in.op == Op::eieio || in.op == Op::isync) return;
            break;
        case Form::XL_MCRF: if (in.op != Op::mcrf) break; u.reads.cr = RegSet::cr_field(in.bfa()); u.writes.cr = RegSet::cr_field(in.bf()); return;
        case Form::XL_CR3:
            u.writes.cr = RegSet::cr_bit(d);
            if (!same_gives_constant(in.op) || a != b) u.reads.cr = RegSet::cr_bit(a) | RegSet::cr_bit(b);
            return;
        case Form::M_IMM: case Form::MD_IMM:
            wg(a); rg(d);
            if (in.op == Op::rlwimi || in.op == Op::rldimi) rg(a);
            record(in.rc_bit());
            return;
        case Form::M_REG: case Form::MDS_REG: wg(a); rg(d); rg(b); record(in.rc_bit()); return;
        case Form::XO_3: case Form::XO_2:
            wg(d); rg(a);
            if (form(in.op) == Form::XO_3) rg(b);
            if (in.op == Op::addc || in.op == Op::subfc) w(RegSet::CA);
            if (in.op == Op::adde || in.op == Op::subfe || in.op == Op::addze || in.op == Op::addme || in.op == Op::subfze ||
                in.op == Op::subfme)
                rw(RegSet::CA);
            if (in.oe()) rw(RegSet::SO_OV);
            record(in.rc_bit());
            return;
        case Form::X_LOG3: case Form::X_LOG2: case Form::X_SHIFTI: case Form::XS_SHIFTI:
            wg(a);
            if (in.op != Op::xor_ || d != b) rg(d);
            if (form(in.op) == Form::X_LOG3 && (in.op != Op::xor_ || d != b)) rg(b);
            if (in.op == Op::sraw || in.op == Op::srad || in.op == Op::srawi || in.op == Op::sradi) w(RegSet::CA);
            record(in.rc_bit());
            return;
        case Form::X_MFSPR: case Form::X_MTSPR: {
            if (in.op == Op::mftb) { wg(d); return; }
            const uint32_t s = in.spr();
            const uint32_t m = s == 8 ? RegSet::LR : s == 9 ? RegSet::CTR : s == 256 ? RegSet::VRSAVE : 0;
            if (!m) break;
            if (in.op == Op::mfspr) { wg(d); r(m); }
            else { rg(d); w(m); }
            return;
        }
        case Form::X_MFCR: case Form::X_MFOCRF: wg(d); u.reads.cr = ~0u; return;
        case Form::X_MTCRF: rg(d); for (uint32_t f = 0; f < 8; ++f) if (in.w >> (19 - f) & 1) u.writes.cr |= RegSet::cr_field(f); return;
        case Form::A_FRT_FRA_FRB: wf(d); rf(a); rf(b); record_fp(); return;
        case Form::A_FRT_FRA_FRC: wf(d); rf(a); rf(c); record_fp(); return;
        case Form::A_FRT_FRA_FRC_FRB:
            wf(d); rf(a); rf(b); rf(c);
            record_fp();
            return;
        case Form::A_FRT_FRB: case Form::A_FRSQRTE: wf(d); rf(b); record_fp(); return;
        case Form::X_FRT_FRB:
            wf(d); rf(b);
            record_fp();
            return;
        case Form::X_FCMP: rf(a); rf(b); u.writes.cr = RegSet::cr_field(in.bf()); return;
        case Form::VA_ABC: case Form::VA_ACB: wv(d); rv(a); rv(b); rv(c); break;
        case Form::VA_SLDOI: case Form::VX_ABD: wv(d); rv(a); rv(b); break;
        case Form::VC: wv(d); rv(a); rv(b); if (in.vc_rc()) u.writes.cr = RegSet::cr_field(6); break;
        case Form::VX_BD: case Form::VX_UIMM: wv(d); rv(b); break;
        case Form::VX_SIMM: wv(d); return;
        default: break;
    }
    if (u.writes.vr) {
        if (same_gives_constant(in.op) && a == b) u.reads.vr = 0;
        r(RegSet::VSCR);
        if (saturates(in.op)) w(RegSet::VSCR);
        return;
    }
    const RegSet all{~0u, ~0u, ~0u, ~0u, ~0u};
    u = {.reads = all, .writes = all, .opaque = true};
}

}  // namespace

Usage usage(const Insn& in) {
    Builder b{in, {}};
    b.build();
    return b.u;
}

}  // namespace sly4::ppu
