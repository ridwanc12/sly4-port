// Which registers an instruction reads and writes. The emitter keeps registers in C++ locals
// between calls and needs this to load and store them (emit/register_flow.h).
#pragma once

#include <cstdint>

#include "ppu/ppu_decoder.h"

namespace sly4::ppu {

struct RegSet {
    enum Misc : uint32_t { LR = 1, CTR = 2, CA = 4, SO_OV = 8, FPSCR = 16, VSCR = 32, VRSAVE = 64 };
    uint32_t gpr = 0, fpr = 0, vr = 0, misc = 0;
    uint32_t cr = 0;  // bits as in the register

    static constexpr uint32_t cr_field(uint32_t n) { return 0xF0000000u >> (4 * n); }
    static constexpr uint32_t cr_bit(uint32_t n) { return 0x80000000u >> n; }

    constexpr RegSet operator|(const RegSet& o) const { return {gpr | o.gpr, fpr | o.fpr, vr | o.vr, misc | o.misc, cr | o.cr}; }
    constexpr RegSet operator&(const RegSet& o) const { return {gpr & o.gpr, fpr & o.fpr, vr & o.vr, misc & o.misc, cr & o.cr}; }
    constexpr RegSet operator-(const RegSet& o) const { return {gpr & ~o.gpr, fpr & ~o.fpr, vr & ~o.vr, misc & ~o.misc, cr & ~o.cr}; }
    RegSet& operator|=(const RegSet& o) { return *this = *this | o; }
    bool operator==(const RegSet&) const = default;
};

struct Usage {
    RegSet reads, writes;  // a register that is only changed in part is in both, one that is only cleared not in reads
    // The instruction works on the context itself (reservations, status registers, multiple
    // words). Its registers are all of them where they are not worth a description.
    bool opaque = false;
};

// For everything but branches, sc and traps.
Usage usage(const Insn& in);

}  // namespace sly4::ppu
