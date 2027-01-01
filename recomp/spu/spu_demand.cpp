#include "spu/spu_demand.h"

namespace sly4::spu {

namespace {

constexpr Bytes kAddress = 0x000E;  // local store has 18 bits of address
constexpr Bytes kLowByte = 0x0008, kLowHalf = 0x000C;
constexpr Bytes kLowByteOfWords = 0x8888, kLowHalfOfWords = 0xCCCC, kHighHalfOfWords = 0x3333;

Bytes halves(Bytes d) {
    const unsigned any = (d | d >> 1) & 0x5555;
    return Bytes(any | any << 1);
}
Bytes words(Bytes d) {
    const unsigned any = (d | d >> 1 | d >> 2 | d >> 3) & 0x1111;
    return Bytes(any * 15);
}
// Carries only go from a byte to the more significant ones, which are in front of it: a byte needs
// itself and the ones behind it in its word.
Bytes carried(Bytes d) {
    const unsigned one = (d & 0x7777) << 1, two = (d & 0x3333) << 2, three = (d & 0x1111) << 3;
    return Bytes(d | one | two | three);
}
Bytes doubles(Bytes d) { return Bytes((d & 0x00FF ? 0x00FF : 0) | (d & 0xFF00 ? 0xFF00 : 0)); }
// Byte i of the result comes from byte i + n; outside 0 to 15 nothing, or round again.
Bytes moved(Bytes d, int n, bool round) {
    unsigned r = 0;
    for (int i = 0; i < 16; ++i) {
        if (!(d >> i & 1)) continue;
        const int k = round ? (i + n) & 15 : i + n;
        if (k >= 0 && k < 16) r |= 1u << k;
    }
    return Bytes(r);
}

}  // namespace

Demand demand(const Insn& in, Bytes d) {
    const Bytes w = words(d), h = halves(d), all = d ? kAllBytes : Bytes(0);
    const auto if_needed = [&](Bytes m) { return d ? m : Bytes(0); };
    switch (in.op) {
        // Nothing but their own fields, or something outside the registers.
        case Op::invalid: case Op::nop: case Op::lnop: case Op::sync: case Op::dsync: case Op::hbr: case Op::hbra: case Op::hbrr:
        case Op::il: case Op::ilh: case Op::ilhu: case Op::ila: case Op::fsmbi: case Op::lqa: case Op::lqr: case Op::br: case Op::bra:
        case Op::brsl: case Op::brasl: case Op::stop: case Op::iret: case Op::rdch: case Op::rchcnt: case Op::mfspr: case Op::fscrrd:
            return {};
        case Op::stopd: return {kAllBytes, kAllBytes, kAllBytes};
        case Op::iohl: return {0, 0, d};

        case Op::lqd: return {if_needed(kAddress), 0, 0};
        case Op::lqx: return {if_needed(kAddress), if_needed(kAddress), 0};
        case Op::stqd: return {kAddress, 0, kAllBytes};
        case Op::stqx: return {kAddress, kAddress, kAllBytes};
        case Op::stqa: case Op::stqr: return {0, 0, kAllBytes};
        case Op::cbd: case Op::chd: case Op::cwd: case Op::cdd: return {if_needed(kLowByte), 0, 0};
        case Op::cbx: case Op::chx: case Op::cwx: case Op::cdx: return {if_needed(kLowByte), if_needed(kLowByte), 0};

        case Op::bi: case Op::bisl: case Op::bisled: return {kAddress, 0, 0};
        case Op::brz: case Op::brnz: return {0, 0, kPreferred};
        case Op::brhz: case Op::brhnz: return {0, 0, kLowHalf};
        case Op::biz: case Op::binz: return {kAddress, 0, kPreferred};
        case Op::bihz: case Op::bihnz: return {kAddress, 0, kLowHalf};
        case Op::heq: case Op::hgt: case Op::hlgt: return {kPreferred, kPreferred, 0};
        case Op::heqi: case Op::hgti: case Op::hlgti: return {kPreferred, 0, 0};
        case Op::wrch: return {0, 0, kPreferred};
        case Op::mtspr: return {0, 0, kAllBytes};
        case Op::fscrwr: return {kAllBytes, 0, 0};

        // Byte by byte.
        case Op::and_: case Op::nand: case Op::or_: case Op::nor: case Op::xor_: case Op::eqv: case Op::andc: case Op::orc:
        case Op::ceqb: case Op::cgtb: case Op::clgtb: case Op::absdb: case Op::avgb:
            return {d, d, 0};
        case Op::andbi: case Op::orbi: case Op::xorbi: case Op::ceqbi: case Op::cgtbi: case Op::clgtbi: case Op::cntb:
        case Op::orhi: case Op::xorhi: case Op::ori: case Op::xori:
            return {d, 0, 0};
        case Op::andi: {  // bytes that the mask clears are not needed
            const uint32_t mask = uint32_t(in.i10());
            unsigned keep = 0;
            for (int i = 0; i < 4; ++i)
                if (mask >> (24 - 8 * i) & 0xFF) keep |= 0x1111u << i;
            return {Bytes(d & keep), 0, 0};
        }
        case Op::andhi: {
            const uint32_t mask = uint32_t(in.i10());
            return {Bytes(d & ((mask & 0xFF00 ? 0x5555 : 0) | (mask & 0xFF ? 0xAAAA : 0))), 0, 0};
        }
        case Op::selb: return {d, d, d};
        case Op::shufb: return {all, all, d};

        // By halves.
        case Op::ah: case Op::sfh: case Op::ceqh: case Op::cgth: case Op::clgth: return {h, h, 0};
        case Op::ahi: case Op::sfhi: case Op::ceqhi: case Op::cgthi: case Op::clgthi: case Op::shlhi: case Op::rothi:
        case Op::rothmi: case Op::rotmahi:
            return {h, 0, 0};
        case Op::shlh: case Op::roth: case Op::rothm: case Op::rotmah: return {h, Bytes(h & 0xAAAA), 0};
        case Op::xsbh: return {Bytes(h & 0xAAAA), 0, 0};

        // By words.
        case Op::a: case Op::sf: return {carried(d), carried(d), 0};
        case Op::ai: case Op::sfi: return {carried(d), 0, 0};
        case Op::addx: case Op::sfx: return {carried(d), carried(d), Bytes(w & kLowByteOfWords)};
        case Op::cg: case Op::bg: return {w, w, 0};
        case Op::cgx: case Op::bgx: return {w, w, Bytes(w & kLowByteOfWords)};
        case Op::ceq: case Op::cgt: case Op::clgt: case Op::sumb: return {w, w, 0};
        case Op::ceqi: case Op::cgti: case Op::clgti: case Op::clz: case Op::shli: case Op::roti: case Op::rotmi: case Op::rotmai:
            return {w, 0, 0};
        case Op::shl: case Op::rot: case Op::rotm: case Op::rotma: return {w, Bytes(w & kLowByteOfWords), 0};
        case Op::mpy: case Op::mpyu: case Op::mpys: return {Bytes(w & kLowHalfOfWords), Bytes(w & kLowHalfOfWords), 0};
        case Op::mpyi: case Op::mpyui: case Op::xshw: return {Bytes(w & kLowHalfOfWords), 0, 0};
        case Op::mpyh: return {Bytes(w & kHighHalfOfWords), Bytes(w & kLowHalfOfWords), 0};
        case Op::mpyhh: case Op::mpyhhu: return {Bytes(w & kHighHalfOfWords), Bytes(w & kHighHalfOfWords), 0};
        case Op::mpyhha: case Op::mpyhhau: return {Bytes(w & kHighHalfOfWords), Bytes(w & kHighHalfOfWords), carried(d)};
        case Op::mpya: return {Bytes(w & kLowHalfOfWords), Bytes(w & kLowHalfOfWords), carried(d)};
        case Op::fa: case Op::fs: case Op::fm: case Op::fi: case Op::fceq: case Op::fcmeq: case Op::fcgt: case Op::fcmgt:
            return {w, w, 0};
        case Op::fma: case Op::fms: case Op::fnms: return {w, w, w};
        case Op::frest: case Op::frsqest: case Op::cflts: case Op::cfltu: case Op::csflt: case Op::cuflt: return {w, 0, 0};

        // Across the register.
        case Op::xswd: return {Bytes(doubles(d) & 0xF0F0), 0, 0};
        case Op::fsmb: return {if_needed(kLowHalf), 0, 0};
        case Op::fsmh: case Op::fsm: return {if_needed(kLowByte), 0, 0};
        case Op::gbb: return {Bytes(d & kLowHalf ? kAllBytes : 0), 0, 0};
        case Op::gbh: return {Bytes(d & kLowByte ? 0xAAAA : 0), 0, 0};
        case Op::gb: return {Bytes(d & kLowByte ? kLowByteOfWords : 0), 0, 0};
        case Op::orx: return {Bytes((d & kPreferred) * 0x1111u), 0, 0};
        case Op::rotqbyi: return {moved(d, in.i7() & 15, true), 0, 0};
        case Op::shlqbyi: return {moved(d, in.i7() & 31, false), 0, 0};
        case Op::rotqmbyi: return {moved(d, -(-in.i7() & 31), false), 0, 0};
        case Op::rotqbii: return {Bytes(d | moved(d, 1, true)), 0, 0};
        case Op::shlqbii: return {Bytes(d | moved(d, 1, false)), 0, 0};
        case Op::rotqmbii: return {Bytes(d | moved(d, -1, false)), 0, 0};
        case Op::rotqbi: return {Bytes(d | moved(d, 1, true)), if_needed(kLowByte), 0};
        case Op::shlqbi: return {Bytes(d | moved(d, 1, false)), if_needed(kLowByte), 0};
        case Op::rotqmbi: return {Bytes(d | moved(d, -1, false)), if_needed(kLowByte), 0};
        case Op::rotqby: case Op::shlqby: case Op::rotqmby: case Op::rotqbybi: case Op::shlqbybi: case Op::rotqmbybi:
            return {all, if_needed(kLowByte), 0};

        // Double precision, and the rest: everything they name.
        default: {
            const RegSet r = reads(in);
            return {r[in.ra()] ? all : Bytes(0), r[in.rb()] ? all : Bytes(0), r[in.rt()] ? all : Bytes(0)};
        }
    }
}

bool counts_by_rb(Op op) {
    switch (op) {
        case Op::rotqbi: case Op::shlqbi: case Op::rotqmbi: case Op::rotqby: case Op::shlqby: case Op::rotqmby: case Op::rotqbybi:
        case Op::shlqbybi: case Op::rotqmbybi:
            return true;
        default: return false;
    }
}

int inserted_size(Op op) {
    switch (op) {
        case Op::cbd: case Op::cbx: return 1;
        case Op::chd: case Op::chx: return 2;
        case Op::cwd: case Op::cwx: return 4;
        case Op::cdd: case Op::cdx: return 8;
        default: return 0;
    }
}

Demand insertion_demand(int size, Bytes d) {
    if (!d) return {};
    return {size == 8 ? Bytes(0x00FF) : size == 4 ? kPreferred : size == 2 ? kLowHalf : kLowByte, d, kLowByte};
}

}  // namespace sly4::spu
