#include "pad_input.h"

#include <algorithm>
#include <cmath>

#include "core/log.h"
#include "kernel/hle.h"

namespace sly4 {

namespace {

// DualShock 3 bits (CellPadData words 2 and 3) and pressure slots (words 8-19).
enum : uint16_t {
    kSelect = 0x01, kL3 = 0x02, kR3 = 0x04, kStart = 0x08, kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80,
    kL2 = 0x01, kR2 = 0x02, kL1 = 0x04, kR1 = 0x08, kTriangle = 0x10, kCircle = 0x20, kCross = 0x40, kSquare = 0x80,
};
enum { pRight, pLeft, pUp, pDown, pTriangle, pCircle, pCross, pSquare, pL1, pR1, pL2, pR2 };

struct Button {
    int word;          // 1 or 2 (digital1 / digital2)
    uint16_t bit;
    int pressure;      // slot, or -1
};
constexpr Button kSelectB{1, kSelect, -1}, kL3B{1, kL3, -1}, kR3B{1, kR3, -1}, kStartB{1, kStart, -1},
    kUpB{1, kUp, pUp}, kRightB{1, kRight, pRight}, kDownB{1, kDown, pDown}, kLeftB{1, kLeft, pLeft},
    kL2B{2, kL2, pL2}, kR2B{2, kR2, pR2}, kL1B{2, kL1, pL1}, kR1B{2, kR1, pR1}, kTriangleB{2, kTriangle, pTriangle},
    kCircleB{2, kCircle, pCircle}, kCrossB{2, kCross, pCross}, kSquareB{2, kSquare, pSquare};

void press(PadState& s, const Button& b, uint16_t pressure = 255) {
    (b.word == 1 ? s.digital1 : s.digital2) |= b.bit;
    if (b.pressure >= 0) s.pressure[b.pressure] = std::max(s.pressure[b.pressure], pressure);
}

// An SDL stick (-32768..32767, y down) in the 0..255 of the PS3 (0x80 centred, y down too). The dead zone is small, because
// the game has one of 8 % too, and the movement starts from zero behind it.
void read_stick(SDL_Gamepad* pad, SDL_GamepadAxis x, SDL_GamepadAxis y, uint16_t& to_x, uint16_t& to_y) {
    constexpr double kDeadZone = 0.08;
    const double dx = SDL_GetGamepadAxis(pad, x) / 32767.0, dy = SDL_GetGamepadAxis(pad, y) / 32767.0, way = std::hypot(dx, dy);
    if (way <= kDeadZone) return;
    const double scale = (way - kDeadZone) / (1 - kDeadZone) / way;
    const auto byte = [&](double v) { return uint16_t(std::clamp(std::lround(128 + v * scale * 127), 0l, 255l)); };
    to_x = byte(dx), to_y = byte(dy);
}

}  // namespace

PadInput::~PadInput() {
    if (gamepad_) SDL_CloseGamepad(gamepad_);
}

void PadInput::open(SDL_JoystickID id) {
    if (gamepad_) return;
    gamepad_ = SDL_OpenGamepad(id);
    if (!gamepad_) {
        SLY4_WARN("controller: SDL_OpenGamepad: %s", SDL_GetError());
        return;
    }
    id_ = id;
    rumble_ = 0;
    motion_ = SDL_GamepadHasSensor(gamepad_, SDL_SENSOR_ACCEL) && SDL_SetGamepadSensorEnabled(gamepad_, SDL_SENSOR_ACCEL, true);
    SLY4_INFO("controller: %s connected%s", gamepad_name(), motion_ ? ", with a motion sensor" : "");
}

const char* PadInput::gamepad_name() const {
    const char* n = gamepad_ ? SDL_GetGamepadName(gamepad_) : nullptr;
    return n ? n : "gamepad";
}

bool PadInput::has_xbox_names() const {
    const SDL_GamepadType type = gamepad_ ? SDL_GetGamepadType(gamepad_) : SDL_GAMEPAD_TYPE_UNKNOWN;
    return type == SDL_GAMEPAD_TYPE_XBOX360 || type == SDL_GAMEPAD_TYPE_XBOXONE || type == SDL_GAMEPAD_TYPE_STANDARD;
}

void PadInput::handle(const SDL_Event& ev) {
    if (ev.type == SDL_EVENT_GAMEPAD_ADDED) {
        open(ev.gdevice.which);
    } else if (ev.type == SDL_EVENT_GAMEPAD_REMOVED && gamepad_ && ev.gdevice.which == id_) {
        SLY4_INFO("controller: %s disconnected", gamepad_name());
        SDL_CloseGamepad(gamepad_);
        gamepad_ = nullptr;
        // Another one still plugged in takes over.
        int n = 0;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
            if (n > 0) open(ids[0]);
            SDL_free(ids);
        }
    }
}

// The small motor is on or off, the large one has a strength. A motor of the PS3 runs until the game stops it, one of SDL for a
// time, so the order is repeated. If this program hangs, the vibration ends.
void PadInput::vibrate() {
    constexpr uint32_t kLasts = 1000, kRepeat = 400;  // ms
    const PadRumble r = vibration_ && !menu_ ? pad_rumble() : PadRumble{};
    const uint32_t order = r.small << 8 | r.large;
    const uint64_t now = SDL_GetTicks();
    if (order == rumble_ && (!order || now - rumble_at_ < kRepeat)) return;
    SDL_RumbleGamepad(gamepad_, uint16_t(r.large * 257), r.small ? 0xFFFF : 0, order ? kLasts : 0);
    rumble_ = order, rumble_at_ = now;
}

bool PadInput::wants_menu(const SDL_Event& ev) const {
    if (ev.type == SDL_EVENT_KEY_DOWN) return ev.key.key == SDLK_F1 && !ev.key.repeat;
    if (ev.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN || !gamepad_ || ev.gbutton.which != id_) return false;
    if (ev.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) return true;
    return ev.gbutton.button == SDL_GAMEPAD_BUTTON_START && SDL_GetGamepadButton(gamepad_, SDL_GAMEPAD_BUTTON_BACK);
}

void PadInput::set_menu(bool open) {
    menu_ = open;
    held_back_ = true;
}

void PadInput::update(bool focused) {
    PadState s;
    if (gamepad_) {
        struct Map {
            SDL_GamepadButton from;
            const Button* to;
        };
        static constexpr Map kMap[] = {
            {SDL_GAMEPAD_BUTTON_SOUTH, &kCrossB},          {SDL_GAMEPAD_BUTTON_EAST, &kCircleB},
            {SDL_GAMEPAD_BUTTON_WEST, &kSquareB},          {SDL_GAMEPAD_BUTTON_NORTH, &kTriangleB},
            {SDL_GAMEPAD_BUTTON_BACK, &kSelectB},          {SDL_GAMEPAD_BUTTON_START, &kStartB},
            {SDL_GAMEPAD_BUTTON_LEFT_STICK, &kL3B},        {SDL_GAMEPAD_BUTTON_RIGHT_STICK, &kR3B},
            {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, &kL1B},     {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, &kR1B},
            {SDL_GAMEPAD_BUTTON_DPAD_UP, &kUpB},           {SDL_GAMEPAD_BUTTON_DPAD_DOWN, &kDownB},
            {SDL_GAMEPAD_BUTTON_DPAD_LEFT, &kLeftB},       {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, &kRightB},
        };
        for (const Map& m : kMap)
            if (SDL_GetGamepadButton(gamepad_, m.from)) press(s, *m.to);
        // Triggers are analog: their pressure, and the button past a quarter of the way.
        const int lt = SDL_GetGamepadAxis(gamepad_, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) >> 7;
        const int rt = SDL_GetGamepadAxis(gamepad_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >> 7;
        if (lt > 64) press(s, kL2B, uint16_t(std::min(lt, 255)));
        if (rt > 64) press(s, kR2B, uint16_t(std::min(rt, 255)));
        read_stick(gamepad_, SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, s.left_x, s.left_y);
        read_stick(gamepad_, SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, s.right_x, s.right_y);
        if (motion_ && SDL_GetGamepadSensorData(gamepad_, SDL_SENSOR_ACCEL, s.gravity, 3)) {
            s.has_motion = true;
            for (float& g : s.gravity) g /= SDL_STANDARD_GRAVITY;
        }
        vibrate();
    }
    if (focused && !(SDL_GetModState() & SDL_KMOD_ALT)) {  // Alt+Enter and Alt+F4 are for the window
        const bool* k = SDL_GetKeyboardState(nullptr);
        struct Key {
            SDL_Scancode from;
            const Button* to;
        };
        static constexpr Key kKeys[] = {
            {SDL_SCANCODE_UP, &kUpB},         {SDL_SCANCODE_DOWN, &kDownB},     {SDL_SCANCODE_LEFT, &kLeftB},
            {SDL_SCANCODE_RIGHT, &kRightB},   {SDL_SCANCODE_RETURN, &kStartB},  {SDL_SCANCODE_KP_ENTER, &kStartB},
            {SDL_SCANCODE_SPACE, &kSelectB},  {SDL_SCANCODE_X, &kCrossB},       {SDL_SCANCODE_C, &kCircleB},
            {SDL_SCANCODE_Z, &kSquareB},      {SDL_SCANCODE_V, &kTriangleB},    {SDL_SCANCODE_Q, &kL1B},
            {SDL_SCANCODE_E, &kR1B},          {SDL_SCANCODE_R, &kL2B},          {SDL_SCANCODE_T, &kR2B},
            {SDL_SCANCODE_F, &kL3B},          {SDL_SCANCODE_G, &kR3B},      {SDL_SCANCODE_ESCAPE, &kStartB},
        };
        for (const Key& m : kKeys)
            if (k[m.from]) press(s, *m.to);
        auto keys_axis = [&](SDL_Scancode neg, SDL_Scancode pos, uint16_t& v) {
            if (k[neg] != k[pos]) v = k[neg] ? 0 : 255;
        };
        keys_axis(SDL_SCANCODE_A, SDL_SCANCODE_D, s.left_x);
        keys_axis(SDL_SCANCODE_W, SDL_SCANCODE_S, s.left_y);
        keys_axis(SDL_SCANCODE_J, SDL_SCANCODE_L, s.right_x);
        keys_axis(SDL_SCANCODE_I, SDL_SCANCODE_K, s.right_y);
    }
    if (!menu_ && !s.digital1 && !s.digital2) held_back_ = false;
    set_pad_state(held_back_ ? PadState{} : s, PadSource::Device);
}

}  // namespace sly4
