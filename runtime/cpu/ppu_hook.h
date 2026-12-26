#pragma once
#include "cpu/ppu_rt.h"

namespace sly4::rt {

// Replaces a function that guest code reaches through a pointer (a virtual call) and returns the previous one.
// Direct calls between generated functions are not affected. Null when the address is not in a table.
GenFn replace_function(uint32_t addr, GenFn fn);

}  // namespace sly4::rt
