#pragma once
// Writes one line per frame of the first boss fight, in the format that tools/play/bosscmp.py compares.
#include <string>

#include "cpu/ppu_context.h"
#include "memory/guest_memory.h"

namespace sly4 {

struct BossTraceOptions {
    std::string file;
    float step = 0;       // seconds of game time per frame from the start of the fight, 0: real time
    bool refill = false;  // the player's health is full again after each frame
    float end = 0;        // the run stops at this time of the fight, 0: never
    bool bot = false;     // the player of boss_bot.h fights
};
void boss_trace(const BossTraceOptions& options);

// Installs the wrappers. Called once per frame on the main thread of the game.
void boss_trace_tick(PPUContext& c, GuestMemory& m);

}  // namespace sly4
