#pragma once

namespace sly4 {

class GuestMemory;
struct PPUContext;

// What the game needs to play the same above 60 frames per second. At 60 nothing changes.
void install_frame_rate();  // once, after the function table is set
void frame_rate_tick(GuestMemory& m);  // once in each frame, on the main thread

// The part of the distance to a target that is left after this frame, when a frame of 1/60 s leaves the part kept.
// swapped: the caller gives 1 - step as the part and a fixed time in seconds.
float smoothing_kept(GuestMemory& m, float kept, float seconds, bool swapped);

// A body that attracts others pushes the loose ones in this frame: 60 times in a second, at 60 in each frame.
bool pushes_in_this_frame();

}  // namespace sly4
