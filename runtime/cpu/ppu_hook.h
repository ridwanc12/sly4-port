#pragma once
#include "cpu/ppu_rt.h"

namespace sly4::rt {

// Replaces a function that guest code reaches through a pointer (a virtual call) and returns the previous one.
// Direct calls between generated functions change only for the functions of EmitOptions::replaceable.
// Null when the address is not in a table.
GenFn replace_function(uint32_t addr, GenFn fn);

// The pointer that the direct calls of a function go through. Generated code tells it.
void set_direct_call(uint32_t addr, GenFn* pointer);
bool has_direct_call(uint32_t addr);

}  // namespace sly4::rt
