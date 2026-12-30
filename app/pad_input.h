// The window's controller: the first SDL gamepad plugged in (any SDL knows: DualShock,
// DualSense, Xbox...) and the keyboard, read once a frame into cellPad's state
// (kernel/hle_cell_pad.cpp); the game's vibration goes back to the gamepad.
//
// Keyboard: arrows = D-pad, W A S D = left stick, I J K L = right stick, Enter or Esc = Start,
// Space = Select, X = Cross, C = Circle, Z = Square, V = Triangle, Q / E = L1 / R1,
// R / T = L2 / R2, F / G = L3 / R3.
#pragma once

#include <cstdint>

#include <SDL3/SDL.h>

namespace sly4 {

class PadInput {
public:
    ~PadInput();
    void handle(const SDL_Event& ev);  // gamepads plugged in and out
    void update(bool focused);         // reads the devices into the pad state; vibration
    const char* gamepad_name() const;
    bool has_xbox_names() const;  // A B X Y on the buttons
    bool has_motion() const { return motion_; }
    void set_vibration(bool on) { vibration_ = on; }
    // The game sees no button while the menu is open, and after it not before all are up again.
    void set_menu(bool open);
    // F1, the PS or guide button, or Start while Select is held.
    bool wants_menu(const SDL_Event& ev) const;

private:
    void open(SDL_JoystickID id);
    void vibrate();
    SDL_Gamepad* gamepad_ = nullptr;
    SDL_JoystickID id_ = 0;
    uint32_t rumble_ = 0;  // what the motors do now
    uint64_t rumble_at_ = 0;
    bool vibration_ = true;
    bool motion_ = false;  // the gamepad has a motion sensor
    bool menu_ = false, held_back_ = false;
};

}  // namespace sly4
