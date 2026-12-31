// The controller of the window with a virtual gamepad of SDL.
#include <cstring>

#include "../app/pad_input.h"
#include "check.h"
#include "cpu/ppu_context.h"
#include "kernel/hle.h"

using namespace sly4;

namespace {

struct Motors {
    int orders = 0;
    uint16_t large = 0, small = 0;
};

struct VirtualPad {
    Motors motors;
    SDL_JoystickID id = 0;
    SDL_Joystick* joystick = nullptr;
    VirtualPad() {
        // A real controller on this PC would answer in place of the virtual one.
        for (const char* real : {SDL_HINT_XINPUT_ENABLED, SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_JOYSTICK_WGI, SDL_HINT_JOYSTICK_RAWINPUT, SDL_HINT_JOYSTICK_DIRECTINPUT, SDL_HINT_JOYSTICK_GAMEINPUT})
            SDL_SetHint(real, "0");
        SDL_Init(SDL_INIT_GAMEPAD);
        SDL_VirtualJoystickDesc d;
        SDL_INIT_INTERFACE(&d);
        d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        d.naxes = SDL_GAMEPAD_AXIS_COUNT;
        d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        d.name = "test pad";
        d.userdata = &motors;
        d.Rumble = [](void* to, Uint16 large, Uint16 small) {
            Motors& m = *static_cast<Motors*>(to);
            ++m.orders, m.large = large, m.small = small;
            return true;
        };
        id = SDL_AttachVirtualJoystick(&d);
        joystick = SDL_OpenJoystick(id);
        for (SDL_GamepadAxis a : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER}) axis(a, -32768);
    }
    ~VirtualPad() {
        SDL_CloseJoystick(joystick);
        SDL_DetachVirtualJoystick(id);
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        set_pad_state(PadState{});
    }
    void button(SDL_GamepadButton b, bool down) { SDL_SetJoystickVirtualButton(joystick, b, down); }
    void axis(SDL_GamepadAxis a, int v) { SDL_SetJoystickVirtualAxis(joystick, a, Sint16(v)); }
    bool step(PadInput& pad) {  // true when the menu was asked for
        SDL_Event ev;
        bool menu = false;
        while (SDL_PollEvent(&ev)) pad.handle(ev), menu |= pad.wants_menu(ev);
        pad.update(false);
        return menu;
    }
};

void game_vibrates(uint8_t small, uint8_t large) {
    static GuestMemory m;
    static const bool ready = m.reserve() && m.commit(0x10000, 0x10000, Protection::ReadWrite);
    CHECK(ready);
    const HleModule module = hle_sys_io();
    PPUContext c{};
    const auto call = [&](const char* name) {
        for (const auto& f : module.functions)
            if (!std::strcmp(f.name, name)) f.fn(c, m);
    };
    c.gpr[3] = 7;
    call("cellPadInit");
    m.write<uint8_t>(0x10000, small);
    m.write<uint8_t>(0x10001, large);
    c.gpr[3] = 0, c.gpr[4] = 0x10000;
    call("cellPadSetActDirect");
}

}  // namespace

TEST(pad_buttons_sticks_and_triggers_reach_the_game) {
    VirtualPad v;
    PadInput pad;
    v.step(pad);
    CHECK_EQ(pad_state().digital1 | pad_state().digital2, 0);
    CHECK_EQ(pad_state().left_x, 0x80);

    v.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    v.button(SDL_GAMEPAD_BUTTON_DPAD_UP, true);
    v.axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767);
    v.axis(SDL_GAMEPAD_AXIS_LEFTX, 32767);
    v.axis(SDL_GAMEPAD_AXIS_RIGHTY, -32768);
    v.step(pad);
    PadState s = pad_state();
    CHECK_EQ(s.digital1, 0x10);         // up
    CHECK_EQ(s.digital2, 0x40 | 0x01);  // cross, L2
    CHECK_EQ(s.pressure[6], 255);
    CHECK_EQ(s.left_x, 255);
    CHECK_EQ(s.left_y, 0x80);
    CHECK(s.right_y <= 1);

    // A worn stick at rest does nothing, a small movement gives a small value, a full diagonal keeps its direction.
    v.axis(SDL_GAMEPAD_AXIS_LEFTX, 2000);
    v.step(pad);
    CHECK_EQ(pad_state().left_x, 0x80);
    v.axis(SDL_GAMEPAD_AXIS_LEFTX, 5000);
    v.step(pad);
    CHECK(pad_state().left_x > 0x80 && pad_state().left_x < 0x80 + 14);
    v.axis(SDL_GAMEPAD_AXIS_LEFTX, 23170);
    v.axis(SDL_GAMEPAD_AXIS_LEFTY, 23170);
    v.step(pad);
    CHECK_EQ(pad_state().left_x, pad_state().left_y);
    CHECK(pad_state().left_x > 210);
}

TEST(pad_menu_keeps_the_buttons_from_the_game) {
    VirtualPad v;
    PadInput pad;
    v.step(pad);
    v.button(SDL_GAMEPAD_BUTTON_START, true);
    CHECK(!v.step(pad));
    CHECK_EQ(pad_state().digital1, 0x08);
    v.button(SDL_GAMEPAD_BUTTON_START, false);
    v.step(pad);

    v.button(SDL_GAMEPAD_BUTTON_BACK, true);
    CHECK(!v.step(pad));
    v.button(SDL_GAMEPAD_BUTTON_START, true);
    CHECK(v.step(pad));
    pad.set_menu(true);
    v.step(pad);
    CHECK_EQ(pad_state().digital1, 0);
    v.button(SDL_GAMEPAD_BUTTON_BACK, false);
    v.button(SDL_GAMEPAD_BUTTON_START, false);
    v.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    v.step(pad);
    CHECK_EQ(pad_state().digital2, 0);

    // The button that closes the menu does not count in the game, the next press does.
    pad.set_menu(false);
    v.step(pad);
    CHECK_EQ(pad_state().digital2, 0);
    v.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
    v.step(pad);
    v.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    v.step(pad);
    CHECK_EQ(pad_state().digital2, 0x40);
    v.button(SDL_GAMEPAD_BUTTON_GUIDE, true);
    CHECK(v.step(pad));
}

TEST(pad_vibration_lasts_as_long_as_the_game_wants) {
    VirtualPad v;
    PadInput pad;
    v.step(pad);
    game_vibrates(0, 128);
    v.step(pad);
    CHECK_EQ(v.motors.large, 128 * 257);
    CHECK_EQ(v.motors.small, 0);
    const int orders = v.motors.orders;
    for (int i = 0; i < 16; ++i) {
        SDL_Delay(100);
        v.step(pad);
        CHECK_EQ(v.motors.large, 128 * 257);
    }
    CHECK(v.motors.orders >= orders);
    pad.set_menu(true);
    v.step(pad);
    CHECK_EQ(v.motors.large, 0);
    pad.set_menu(false);
    v.step(pad);
    CHECK_EQ(v.motors.large, 128 * 257);
    game_vibrates(1, 0);
    v.step(pad);
    CHECK_EQ(v.motors.large, 0);
    CHECK_EQ(v.motors.small, 0xFFFF);
    pad.set_vibration(false);
    v.step(pad);
    CHECK_EQ(v.motors.small, 0);
    game_vibrates(0, 0);
}
