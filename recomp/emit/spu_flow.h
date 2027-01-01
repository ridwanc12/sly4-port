// Which registers of an SPU are still read after each way out of a block, found over the whole
// programs that the block is part of (docs/SPU.md, "Registers that nobody reads again").
//
// The code of the programs is taken as it is, also where it does not follow the calling
// convention. Only where a program does not show the answer there are assumptions:
// - a jump or call to an address from a register can read all registers,
// - a caller that is not known reads the first kResults registers, the ones a function has to keep and
//   what any function of the programs reads itself after a call to an unknown place,
// - a register is no result of a function only because it is still there at a later call to an unknown
//   place.
// A build with SLY4_GEN_POISON destroys the registers that this leaves out.
#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "spu/spu_decoder.h"

namespace sly4::recomp {

class SpuFlow {
public:
    // Code as it lies in a file, or a whole local store, with the byte offsets where blocks start.
    void add(const std::vector<uint8_t>& code, const std::vector<uint32_t>& starts);
    void solve();

    struct Exits {
        std::vector<spu::RegSet> leave;  // read after the block was left by each instruction
        spu::RegSet next;                // read by the code that follows the last one
        bool known = false;              // false: the code is in no program, and all registers count
    };
    // Of the first `words` words of a block, over all places that have its whole code.
    Exits exits(const std::vector<uint8_t>& block, uint32_t words) const;

private:
    // `direct` is read by the function itself or one that it calls, `returned` by its callers after it
    // ended, `passed` only behind a jump or call to an unknown place.
    struct Live {
        spu::RegSet direct, returned, passed;
        spu::RegSet all() const { return direct | returned | passed; }
        Live& operator|=(const Live& o) {
            direct |= o.direct;
            returned |= o.returned;
            passed |= o.passed;
            return *this;
        }
        bool operator==(const Live&) const = default;
    };
    struct Node {
        uint32_t word = 0;  // place in the code
        spu::Insn insn;
        int32_t next = -1, target = -1;  // nodes, -1: none or not known
        std::vector<uint32_t> functions;  // of a return: the functions it can end
        Live in;
    };
    struct Program {
        std::vector<uint8_t> code;
        std::vector<int32_t> node_at;  // for each word, -1 where no code was found
        std::vector<Node> nodes;
        std::unordered_map<int32_t, uint32_t> function_at;  // first node of each function that is called
        std::vector<spu::RegSet> after;                      // read by the callers of each function
    };
    std::vector<Program> programs_;
    std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> places_;  // first word -> program, node
    spu::RegSet outside_;  // read by callers that are not known

    spu::RegSet after_return(const Program& p, const Node& n) const;
    Live left(const Program& p, const Node& n) const;
};

}  // namespace sly4::recomp
