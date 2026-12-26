#pragma once
// Developer tools that drive the game through its own functions: jump to a job and log the
// job and goal states. Addresses are those of the USA disc (BCUS98247 1.02).
#include <string>

#include "cpu/ppu_context.h"
#include "memory/guest_memory.h"

namespace sly4 {

// "JOB@SECONDS" starts a job by name or index, "JOB:h_HASH@SECONDS" at the goal with that name hash, ":GOAL@SECONDS" goes to a goal (number or h_hash of its name) of the job that runs.
// Several items are separated by commas, in order of time.
bool dev_warp(const std::string& spec);
// Measures frame times, or records a timeline (core/timeline.h), from AFTER seconds after the player
// gets control in the last job of --warp, then ends the run.
bool dev_bench(const std::string& spec);     // "AFTER,SECONDS"
bool dev_timeline(const std::string& spec);  // "AFTER,SECONDS,FILE"
bool dev_profile_now();  // --ppu-profile samples only the time --bench measures, or the whole run without it
void dev_goal_log(bool on);  // logs every job, goal and level change

// Called by the game's main thread once per frame (cellSysutilCheckCallback).
void dev_tick(PPUContext& c, GuestMemory& m);

}  // namespace sly4
