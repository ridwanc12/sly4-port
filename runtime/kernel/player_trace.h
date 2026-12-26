#pragma once
// Developer tool: --player-trace FILE[,SEED[,AFTER]] writes the player's entity and all its components as raw memory in
// each frame, with the controller's state. With a SEED other than 0, sticks and buttons are pressed at random from AFTER
// seconds on.
#include <string>

#include "cpu/ppu_context.h"
#include "memory/guest_memory.h"

namespace sly4 {

bool player_trace(const std::string& spec);
void player_trace_tick(PPUContext& c, GuestMemory& m);

}  // namespace sly4
