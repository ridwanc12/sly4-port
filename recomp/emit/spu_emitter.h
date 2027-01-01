// SPU -> C++ (docs/SPU.md): each block of the SPU cache becomes a function that runs
// its instructions straight through the shared semantics (spusem::op<Op::X>), with the
// fields of each instruction known at compile time.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "cpu/spu_blocks.h"
#include "emit/spu_flow.h"

namespace sly4::recomp {

struct SpuEmitStats {
    size_t blocks = 0, instructions = 0, files = 0;
    size_t stored = 0, first_words = 0, left_out = 0;  // registers at the ways out of all blocks
    size_t narrow = 0;                // instructions in a shorter form, because not all of their result is needed
    size_t unknown = 0;               // blocks that are in no program
};

// Each code once, in the order given. `flow` has the programs, solved. Writes spu_NNNN.cpp, table.cpp (register_spu_blocks()) and sources.cmake to out_dir.
bool emit_spu_blocks(const std::vector<SpuCachedBlock>& blocks, const std::string& out_dir, const SpuFlow& flow,
                     SpuEmitStats& stats, std::string& error);

// Blocks of an SPU program found statically: its entry, direct branch targets, return
// points of calls and the words after each unconditional branch.
void spu_static_blocks(const uint8_t* ls, const std::vector<std::pair<uint32_t, uint32_t>>& code_ranges,
                       uint32_t entry, std::vector<SpuCachedBlock>& out, SpuFlow& flow);

// The jobs of the game are programs without a header inside its EBOOT, and those of SPURS inside
// its module. Finds them by the `known` (recorded) blocks and searches them, in the order of the file.
void spu_blocks_in_file(const std::vector<uint8_t>& file, const std::vector<SpuCachedBlock>& known,
                        std::vector<SpuCachedBlock>& out, SpuFlow& flow);

}  // namespace sly4::recomp
