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
// "FIRST[:GOAL],LAST[,UPDATES[,SCENES[,STORY[,PARTS]]]]" plays through the goals of these jobs, then ends the run. A goal that is still active
// after so many updates (default 90) is completed with its own function. SCENES 1 plays the film scenes to their end, and
// their time does not count. STORY 1 begins at the job that the menu of the game starts, lets the game end each job by itself
// and starts the next one like its marker does, so that everything goes into one save. PARTS 1 completes the parts of a goal one after another, so that each one
// starts its scripts, and destroys the targets of a part before it counts as done. Scenes with timed buttons then get
// the right buttons and a shake, and end by themselves.
bool goal_walk(const std::string& spec);
void goal_trace_jump(uint32_t goal);  // before --warp jumps to a goal of the running job

// Called once per frame on the main thread of the game.
void goal_trace_tick(PPUContext& c, GuestMemory& m);

}  // namespace sly4
