#pragma once
// Records the goal system of the running job: every event a goal gets, every change of its state, count and script lists.
#include <string>

#include "cpu/ppu_context.h"
#include "memory/guest_memory.h"

namespace sly4 {

void goal_trace(const std::string& file);
void goal_trace_jump(uint32_t goal);  // before --warp jumps to a goal of the running job

// Called once per frame on the main thread of the game.
void goal_trace_tick(PPUContext& c, GuestMemory& m);

}  // namespace sly4
