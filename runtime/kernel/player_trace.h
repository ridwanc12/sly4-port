#pragma once
// Developer tool: --player-trace FILE[,SEED[,FROM[,TO]]] writes the memory of the player before and after each call of its
// state functions and of its physics, from FROM to TO seconds. With a SEED other than 0, sticks and buttons are pressed at
// random. --player-calls ADDRESS[,ADDRESS...] adds functions; they must be called through a table, with the player's
// entity or one of its components in r3.
#include <string>

#include "cpu/ppu_context.h"
#include "memory/guest_memory.h"

namespace sly4 {

bool player_trace(const std::string& spec);
bool player_calls(const std::string& list);
void player_trace_tick(PPUContext& c, GuestMemory& m);

}  // namespace sly4
