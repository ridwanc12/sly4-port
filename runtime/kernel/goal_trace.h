#pragma once
// Records the goal system of the running job: every event a goal gets, every change of its state, count and script lists.
#include <string>

#include "cpu/ppu_context.h"
#include "memory/guest_memory.h"

namespace sly4 {

void goal_trace(const std::string& file);
// Every so many frames the game gets an event that an active score goal waits for, or a similar wrong one. 0: never.
// step: seconds of game time per frame while a job runs, so that cutscenes pass faster. 0: real time.
void goal_events(int frames, float step);
void goal_trace_jump(uint32_t goal);  // before --warp jumps to a goal of the running job

// Called once per frame on the main thread of the game.
void goal_trace_tick(PPUContext& c, GuestMemory& m);

}  // namespace sly4
