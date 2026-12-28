// Loops of the game's SPU programs written for the host (docs/SPU.md, 4g).
//
// Each one stands in for a region of a program: it is entered at the region's first instruction,
// leaves local store and the registers that are still needed as the region does, and goes on where
// the region ends. The rest of the program stays translated code. A region is known by a hash; its
// bytes come from the user's own game at run time.
//
// What a loop does not handle (other constants, odd sizes) it hands to the translated code with
// spu_native_decline. tests/spunative compares every loop with the interpreter on states that
// --spu-native capture saved, --spu-native check does the same while the game runs.
#pragma once

#include <cstdint>

#include <string>
#include <vector>

#include "cpu/spu_context.h"
#include "cpu/spu_semantics.h"

namespace sly4 {

struct SpuNative {
    const char* name;
    uint32_t ea;                             // in the program's image in main memory
    uint32_t size;                           // bytes, at most a page
    uint64_t hash;                           // spu_code_hash of them
    SpuBlockFn fn;
    std::vector<uint8_t> results;  // registers that are read after the region
};
const std::vector<SpuNative>& spu_natives();

uint64_t spu_code_hash(const uint8_t* code, uint32_t size);

// on, off, check[,EVERY] (compares one call of EVERY with the interpreter) or capture,DIR.
bool spu_native_mode(const std::string& mode);
// Finds the regions in the loaded game. Before any SPU runs, after the translated blocks.
void spu_native_start(const GuestMemory& mem);
void spu_native_summary();

// The code at `code` is the region's.
bool spu_native_add(const SpuNative& n, const uint8_t* code);
// Runs the translated code of the region instead.
SLY4_SPU_CC SpuStep spu_native_decline(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at);
// Leaves a function of the SPU program at once, as if it had nothing to do.
SLY4_SPU_CC SpuStep spu_native_return(uint8_t* ls, SPUContext& x, uint64_t n, uint32_t at);
bool spu_native_declined();  // by this thread, since the last call

// The state a region starts with, as a capture holds it.
struct SpuNativeState {
    uint32_t at = 0;
    SpuReg gpr[128];
    std::vector<uint8_t> ls;
};
bool spu_native_read(const std::string& path, SpuNativeState& s);
// Runs the loop and then the interpreter, up to the same place, from the state in x. Leaves the
// result of the loop in x; what differs, or an empty text.
std::string spu_native_compare(const SpuNative& n, SPUContext& x);

}  // namespace sly4
