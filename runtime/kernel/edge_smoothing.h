// The game smooths the edges of a finished picture on the SPUs (EDGE MLAA): the RSX copies the
// picture into main memory, four passes work on it there, and the RSX copies it back one frame
// later. With kCard the renderer smooths the picture where it is, and the passes and both copies
// are left out. The game's jobs, barriers and labels stay.
#pragma once

#include <string>

#include "memory/guest_memory.h"

namespace sly4 {

enum class EdgeSmoothing { kCard, kSpu, kOff };

// gpu, spu or off.
bool edge_smoothing_mode(const std::string& mode);
EdgeSmoothing edge_smoothing();
// Before any SPU runs.
void edge_smoothing_start(const GuestMemory& mem);
// This address is in one of the two pictures in main memory that the SPUs work on.
bool edge_smoothing_picture(const GuestMemory& mem, GuestAddr ea);

}  // namespace sly4
