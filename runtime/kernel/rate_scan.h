#pragma once
// Finds values of the game that grow with the number of frames and not with the time (--rate-scan FILE). Above 60 frames per second such a value runs
// too fast. At each place of --warp, groups of frames run fast and slow in turns, and every word of the memory is compared between the groups.
// It also counts the draws of the random generator by the code that draws.
#include <string>

#include "memory/guest_memory.h"

namespace sly4 {

bool rate_scan(const std::string& spec);  // "FILE[,LONGER]", LONGER times as many frames in each group
bool push_log(const std::string& file);   // --push-log: which code changes the speed of bodies, and in how many frames in a row
void rate_scan_tick(GuestMemory& m);  // once in each frame, on the main thread of the game

}  // namespace sly4
