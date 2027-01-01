// Which bytes of its registers an SPU instruction needs for some bytes of its result. Bit i of a
// mask is byte i of the register as the SPU counts them: bytes 0 to 3 are the preferred word.
#pragma once

#include <cstdint>

#include "spu/spu_decoder.h"

namespace sly4::spu {

using Bytes = uint16_t;
constexpr Bytes kAllBytes = 0xFFFF, kPreferred = 0x000F;

struct Demand {
    Bytes a = 0, b = 0, t = 0;  // of the registers ra, rb and rt, where the instruction reads them
};
// `result`: the bytes of its result that are needed. A load has no effect of its own, so it needs
// its address only for a result that is needed. Stores, branches and channels always count.
Demand demand(const Insn& in, Bytes result);

// rb is only a count, for the whole register.
bool counts_by_rb(Op op);

// cbd, cwx and the like make the control of a shufb that puts one element from the preferred slot of
// ra into rb. The size of the element, 0 for other instructions.
int inserted_size(Op op);
// Of a shufb whose control is known to come from such an instruction.
Demand insertion_demand(int size, Bytes result);


// Ways to compute a result of which only the first word is needed.
enum class Narrow {
    no,
    word,     // first<Op>: ordinary integer operations
    element,  // the same, but only for a result inside one element of the instruction
    moved,    // a rotation by a fixed count: one word of the operand, if the result comes from there
};
constexpr Narrow narrow(Op op) {
    switch (op) {
        case Op::il: case Op::ilh: case Op::ilhu: case Op::ila: case Op::iohl: case Op::a: case Op::ai: case Op::sf: case Op::sfi:
        case Op::and_: case Op::andc: case Op::nand: case Op::or_: case Op::orc: case Op::nor: case Op::xor_: case Op::eqv:
        case Op::selb: case Op::andi: case Op::ori: case Op::xori: case Op::andbi: case Op::orbi: case Op::xorbi: case Op::andhi:
        case Op::orhi: case Op::xorhi: case Op::shl: case Op::shli: case Op::rot: case Op::roti: case Op::rotm: case Op::rotmi:
        case Op::rotma: case Op::rotmai: case Op::mpy: case Op::mpyu: case Op::mpyi: case Op::mpyui: case Op::mpyh: case Op::mpys:
        case Op::mpyhh: case Op::mpyhhu: case Op::mpya: case Op::xshw: case Op::clz: case Op::ceq: case Op::ceqi: case Op::cgt:
        case Op::cgti: case Op::clgt: case Op::clgti:
            return Narrow::word;
        case Op::ceqb: case Op::ceqbi: case Op::cgtb: case Op::cgtbi: case Op::clgtb: case Op::clgtbi: case Op::ceqh: case Op::ceqhi:
        case Op::cgth: case Op::cgthi: case Op::clgth: case Op::clgthi: case Op::ah: case Op::ahi: case Op::sfh: case Op::sfhi: case Op::xsbh:
            return Narrow::element;
        case Op::rotqbyi: case Op::shlqbyi: case Op::rotqmbyi: return Narrow::moved;
        default: return Narrow::no;
    }
}
// Each byte of the result stands for itself. The other Narrow::element instructions work on halves.
constexpr bool by_bytes(Op op) {
    return op == Op::ceqb || op == Op::ceqbi || op == Op::cgtb || op == Op::cgtbi || op == Op::clgtb || op == Op::clgtbi;
}

}  // namespace sly4::spu
