#pragma once
// Developer tools that drive the game through its own functions: jump to a job and log the
// job and goal states. Addresses are those of the USA disc (BCUS98247 1.02).
#include <initializer_list>
#include <memory>
#include <string>

#include "cpu/ppu_context.h"
#include "memory/guest_memory.h"

namespace sly4 {

struct PpuThread;

// "JOB@SECONDS" starts a job by name or index, "JOB@title" as soon as the title screen shows (before it the game does not smooth edges), "JOB:h_HASH@SECONDS" at the goal with that name hash, ":GOAL@SECONDS" goes to a goal (number or h_hash of its name) of the job that runs.
// Several items are separated by commas, in order of time. "+SECONDS" counts from the start of the measurement at the
// place before, GOAL can be a percentage ("45%"), ":restart" does what the game does
// after the player is caught, "JOB:hub" and "JOB:hideout" open the free world and the hideout of the episode of a job, ":at_HASH" puts the player in front of the object with that name in the level that runs (at_8624af0b = the safe of a free world, which is usable then, at_HASH/0.5 = half a metre from it and not 1.9), ":pos_X/Y/Z/ANGLE" puts the player at a position, ":coins_N" gives the player N coins, and "end" ends the run.
bool dev_warp(const std::string& spec);
// Measures frame times, or records a timeline (core/timeline.h), from AFTER seconds after the player
// gets control in the last job of --warp, then ends the run.
bool dev_bench(const std::string& spec);     // "AFTER,SECONDS"
bool dev_timeline(const std::string& spec);  // "AFTER,SECONDS,FILE"
bool dev_probe(const std::string& spec);  // FILE,0xA>0x10*3,...: words of the memory in every frame, here three from the address in 0xA plus 0x10
bool dev_motion_log(const std::string& file);  // the movement of the player in every frame, for tools/play/motion.py
void dev_pictures(double seconds);  // a picture each time so much game time has passed at a place of --warp
bool dev_object_log(const std::string& spec);  // FILE[,TIMES]: the movement of all objects of the level, TIMES in a second, for tools/play/objects.py
double dev_place_time();  // seconds since the measurement at a place began, or -1
bool dev_profile_now();  // --ppu-profile samples only the time --bench measures, or the whole run without it
// Calls a function of the game that has no descriptor. The arguments go to r3, r4 ...
uint32_t dev_call(PPUContext& c, GuestMemory& m, uint32_t fn, std::initializer_list<uint64_t> args);
// Starts a job by its number, at the goal with this name hash or at its first goal. false: there is no such job.
bool dev_start_job(PPUContext& c, GuestMemory& m, int job, uint32_t goal = 0);
void dev_go_to_goal(PPUContext& c, GuestMemory& m, uint32_t goal);
bool dev_title_seen();
// False while a film runs. It then ends the film, because a jump out of it would leave the edge smoothing off.
bool dev_can_jump(GuestMemory& m);
void dev_place(const std::string& name, double settles);  // ends the measurement at a place and begins the next one
void dev_goal_log(bool on);  // logs every job, goal and level change

void dev_loading_screen(std::shared_ptr<PpuThread> t);  // the game started its thread for the loading screen

// Called by the game's main thread once per frame (cellSysutilCheckCallback).
void dev_tick(PPUContext& c, GuestMemory& m);

}  // namespace sly4
