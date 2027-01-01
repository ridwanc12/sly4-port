// Which words of the registers of an SPU are still read after each way out of a block, found over the
// whole programs that the block is part of (docs/SPU.md, "Registers that nobody reads again").
//
// The code of the programs is taken as it is, also where it does not follow the calling
// convention. Only where a program does not show the answer there are assumptions:
// - a jump or call to an address from a register can read all registers,
// - a caller that is not known reads the first kResults registers, the ones a function has to keep and
//   what any function of the programs reads itself after a call to an unknown place,
// - a register is no result of a function only because it is still there at a later call to an unknown
//   place.
// What an instruction computes counts as read only if its own result is read.
// A build with SLY4_GEN_POISON destroys the registers that this leaves out.
#pragma once

#include <bitset>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "spu/spu_decoder.h"
#include "spu/spu_demand.h"

namespace sly4::recomp {

// Bit 4 * r + i is word i of register r. Word 0 is the one that addresses and conditions use.
using Words = std::bitset<512>;
inline unsigned words_of(const Words& w, size_t reg) {
    return unsigned(w[4 * reg]) | unsigned(w[4 * reg + 1]) << 1 | unsigned(w[4 * reg + 2]) << 2 | unsigned(w[4 * reg + 3]) << 3;
}
inline void add_words(Words& w, size_t reg, unsigned words) {
    for (size_t i = 0; i < 4; ++i)
        if (words >> i & 1) w.set(4 * reg + i);
}
inline spu::Bytes bytes_of(unsigned words) {
    return spu::Bytes((words & 1 ? 0xF : 0) | (words & 2 ? 0xF0 : 0) | (words & 4 ? 0xF00 : 0) | (words & 8 ? 0xF000 : 0));
}
inline unsigned words_with(spu::Bytes b) {
    return unsigned((b & 0xF) != 0) | unsigned((b & 0xF0) != 0) << 1 | unsigned((b & 0xF00) != 0) << 2 | unsigned((b & 0xF000) != 0) << 3;
}

class SpuFlow {
public:
    // Code as it lies in a file, or a whole local store, with the byte offsets where blocks start.
    void add(const std::vector<uint8_t>& code, const std::vector<uint32_t>& starts);
    void solve();

    struct Exits {
        std::vector<Words> leave;  // read after the block was left by each instruction
        Words next;                // read by the code that follows the last one
        bool known = false;              // false: the code is in no program, and all registers count
    };
    // Of the first `words` words of a block, over all places that have its whole code.
    Exits exits(const std::vector<uint8_t>& block, uint32_t words) const;

private:
    // `direct` is read by the function itself or one that it calls, `returned` by its callers after it
    // ended, `passed` only behind a jump or call to an unknown place. `arguments`: only stored by a
    // function with variable arguments, which stores all registers that could hold one.
    struct Live {
        Words direct, returned, passed, arguments;
        Words all() const { return direct | returned | passed | arguments; }
        Live& operator|=(const Live& o) {
            direct |= o.direct;
            returned |= o.returned;
            passed |= o.passed;
            arguments |= o.arguments;
            return *this;
        }
        bool operator==(const Live&) const = default;
    };
    struct Node {
        uint32_t word = 0;  // place in the code
        spu::Insn insn;
        int32_t next = -1, target = -1;  // nodes, -1: none or not known
        std::vector<uint32_t> functions;  // of a return: the functions it can end
        bool stores_argument = false;  // part of the start of a function with variable arguments
        int inserts = 0;  // of a shufb that only inserts an element: its size
        Live in;
    };
    struct Program {
        std::vector<uint8_t> code;
        std::vector<int32_t> node_at;  // for each word, -1 where no code was found
        std::vector<Node> nodes;
        std::unordered_map<int32_t, uint32_t> function_at;  // first node of each function that is called
        std::vector<Words> after;                      // read by the callers of each function
    };
    std::vector<Program> programs_;
    std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> places_;  // first word -> program, node
    Words outside_;  // read by callers that are not known

    Words after_return(const Program& p, const Node& n) const;
    Live left(const Program& p, const Node& n) const;
};

}  // namespace sly4::recomp
