#include "kernel/frame_rate.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <unordered_set>
#include <utility>

#include "core/log.h"
#include "cpu/ppu_hook.h"
#include "kernel/hle.h"
#include "kernel/kernel.h"

namespace sly4 {
namespace {

// Addresses of the USA disc, version 1.02.
constexpr uint32_t kRefreshRate = 0x010C5A34;  // float: the game divides the VBlanks a frame took by it
constexpr uint32_t kHighestRate = 0x010B7AA4;  // integer, 60: the step of the game logic is never shorter than 1 / this
constexpr uint32_t kFrameTime = 0x011DE098;    // float, seconds: the step of the current frame

// The part of a frame at 60 that a step has.
float part_of_60(float step) { return std::clamp(step * 60, 0.0f, 1.0f); }

// A number of the game that is right for 60 only.
struct PerFrame {
    enum Kind {
        Added,     // to a value in each frame
        Kept,      // the part of a value that is left after each frame
        Approached,  // the part of the way to a target in each frame
    };
    uint32_t at;
    Kind kind = Added;
    float original = 0, written = 0;

    void write(GuestMemory& m, float (*change)(float original, float with), float with) {
        const float now = m.read<float>(at);
        if (now != written) original = now;
        m.write<float>(at, written = change(original, with));
    }
    void fit(GuestMemory& m, float part) {
        write(m, kind == Added  ? [](float was, float p) { return was * p; }
                 : kind == Kept ? [](float was, float p) { return std::pow(was, p); }
                                : [](float was, float p) { return 1 - std::pow(1 - was, p); }, part);
    }
};

PerFrame g_per_frame[] = {
    {0x01088838},  // turn of the costume in the hideout
    {0x003CD288},  // ping-pong: step of the player
    {0x003D0398},  // ping-pong: step of the computer
    {0x00185D00},  // 1/60 s: step of the legs of a walker with more than two
    {0x0047C2D4},  // 1/60 s: step of the menus while the game stands still
    {0x00505CAC},  // 1/60 s: the way after a collision of a particle
    {0x00165DAC, PerFrame::Kept},  // directions in which the player touched a wall
    {0x00189F04, PerFrame::Kept}, {0x00189F08, PerFrame::Approached},  // direction of the walker
    {0x001867CC, PerFrame::Approached}, {0x0018BC80, PerFrame::Approached},  // ground below the walker and its turn
    {0x00283880, PerFrame::Kept}, {0x00283884, PerFrame::Approached},  // distances of objects on a path to their neighbours
    {0x003ECD44, PerFrame::Kept},  // minigames: shake of the bars, brakes of the ship, push in a fight
    {0x00411D24, PerFrame::Kept}, {0x0041262C, PerFrame::Kept},
    {0x010890A8, PerFrame::Approached},
};

// Smoothing: a value keeps a part of its distance to the target after each frame of 1/60 s. The game counts whole frames, at least one and at most
// six, and takes part ^ frames from a table. So a shorter frame would count as a full one.
constexpr uint32_t kTable = 0x00AEB804;  // 400 parts, 6 frames
constexpr float kLeast = 0.0025f, kMost = 0.9975f;
constexpr int kParts = 400, kMostFrames = 6;
// These calls give the step as the friction and a fixed time as the step.
constexpr uint32_t kSwapped[] = {0x113A70, 0x113AAC, 0x113AD4, 0x114E74, 0x115060, 0x132324, 0x1324B8, 0x148870};

enum Smoothing { Kept, Towards, Towards2, Towards3, TowardsAngle, kSmoothings };
constexpr uint32_t kSmoothing[kSmoothings] = {0x4A83A0, 0x4A8458, 0x4A8528, 0x4A8618, 0x4A8720};
rt::GenFn g_smoothing[kSmoothings] = {};

float kept_of(PPUContext& c, GuestMemory& m, float kept, float seconds) {
    return smoothing_kept(m, kept, seconds, std::ranges::count(kSwapped, uint32_t(c.lr) - 4) != 0);
}

template <Smoothing S>
void smoothing(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() <= 60) return g_smoothing[S](c, m);
    const auto f = [&](int n) { return float(c.f(n)); };
    if constexpr (S == Kept) {
        c.set_f(1, kept_of(c, m, f(1), f(2)));
    } else if constexpr (S == Towards || S == TowardsAngle) {
        c.set_f(1, std::fma(f(2) - f(1), 1.0f - kept_of(c, m, 1.0f - f(3), f(4)), f(1)));
    } else {
        const uint32_t out = uint32_t(c.gpr[3]), from = uint32_t(c.gpr[4]), to = uint32_t(c.gpr[5]);
        const float gone = 1.0f - kept_of(c, m, 1.0f - f(1), f(2));
        float result[3];
        constexpr uint32_t kCount = S == Towards2 ? 2 : 3;
        for (uint32_t i = 0; i < kCount; ++i) {
            const float a = m.read<float>(from + i * 4);
            result[i] = std::fma(m.read<float>(to + i * 4) - a, gone, a);
        }
        for (uint32_t i = 0; i < kCount; ++i) m.write<float>(out + i * 4, result[i]);
    }
}

// The eye of the camera is a body that turns to its place within one frame. The physics then takes damping * step of the turn away, and the game
// multiplies the turn by a fixed number that makes up for this at 60.
constexpr uint32_t kPullEye = 0x00104508;  // (camera, step)
constexpr float kEyeDamping = 7;           // per second
PerFrame g_eye_turn{0x010355A0};
rt::GenFn g_pull_eye = nullptr;

void pull_eye(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() > 60)
        g_eye_turn.write(m, [](float was, float step) { return was * (1 - kEyeDamping / 60) / (1 - kEyeDamping * step); }, std::min(float(c.f(1)), 1.0f / 60));
    g_pull_eye(c, m);
}

// Moves a value to a target and brakes before it. The result is the same for any number of steps if the target stays where it is. The progress of a
// roller, a drum that the player turns by running, goes to a target that is only input * step away, so it was slower with shorter steps.
constexpr uint32_t kBrakeTo = 0x004A87F8;  // (value, target, step) -> value
constexpr uint32_t kRollerProgress = 0x001B11D4;
rt::GenFn g_brake_to = nullptr;

void brake_to(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() <= 60 || uint32_t(c.lr) - 4 != kRollerProgress) return g_brake_to(c, m);
    const float from = float(c.f(1)), to = float(c.f(2)), step = float(c.f(3)), part = part_of_60(step);
    if (part <= 0) return g_brake_to(c, m);
    c.set_f(2, from + (to - from) / part);
    c.set_f(3, step / part);
    g_brake_to(c, m);
    c.set_f(1, from + (float(c.f(1)) - from) * part);
}

// Advances the state machine of an object. Code that has no step at hand gives one frame at 60, in the main loop too.
constexpr uint32_t kAdvanceStates = 0x004CF790;  // (object, step)
constexpr float kOneFrame = 0.0167f;
rt::GenFn g_advance_states = nullptr;

void advance_states(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() > 60 && float(c.f(1)) == kOneFrame) c.set_f(1, std::min(kOneFrame, m.read<float>(kFrameTime)));
    g_advance_states(c, m);
}

// Turns an object by a part of the way in each frame. Other code uses the same number correctly.
constexpr uint32_t kTurn = 0x00195440;  // (object, step)
constexpr uint32_t kTurnPart = 0x1F0;
rt::GenFn g_turn = nullptr;

void turn(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() <= 60) return g_turn(c, m);
    const uint32_t at = uint32_t(c.gpr[3]) + kTurnPart;
    const float was = m.read<float>(at);
    m.write<float>(at, 1 - std::pow(1 - was, part_of_60(float(c.f(1)))));
    g_turn(c, m);
    m.write<float>(at, was);
}

// A minigame after its end: the four speeds keep 0.9 in each frame. The same number is also the limit of an angle.
constexpr uint32_t kCoast = 0x003FC468;  // (game, frame with the step at +4)
constexpr uint32_t kSpeeds[] = {0x68, 0x6C, 0x78, 0x7C};
rt::GenFn g_coast = nullptr;

void coast(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() <= 60) return g_coast(c, m);
    const uint32_t game = uint32_t(c.gpr[3]);
    const float part = part_of_60(m.read<float>(uint32_t(c.gpr[4]) + 4));
    float was[std::size(kSpeeds)];
    for (size_t i = 0; i < std::size(kSpeeds); ++i) was[i] = m.read<float>(game + kSpeeds[i]);
    g_coast(c, m);
    for (size_t i = 0; i < std::size(kSpeeds); ++i)
        if (was[i] != 0 && m.read<float>(game + kSpeeds[i]) == was[i] * 0.9f) m.write<float>(game + kSpeeds[i], was[i] * std::pow(0.9f, part));
}

// Moves the points of a rope, in part steps of about 1/180 s. The springs and dampings count the part steps and not their length.
constexpr uint32_t kMoveRope = 0x001BC0F0, kMoveRopeOnSpu = 0x00456FB8;  // (rope), filled again for each frame
constexpr uint32_t kPartStep = 0x14, kSprings[] = {0x1C, 0x20, 0x24}, kDamping = 0x28;
rt::GenFn g_move_rope = nullptr, g_move_rope_on_spu = nullptr;

void fit_rope(GuestMemory& m, uint32_t rope) {
    if (vblank_hz() <= 60) return;
    const float part = m.read<float>(rope + kPartStep) * 180;
    for (const uint32_t at : kSprings) m.write<float>(rope + at, m.read<float>(rope + at) * part);
    m.write<float>(rope + kDamping, 1 - std::pow(1 - m.read<float>(rope + kDamping), part));
}
void move_rope(PPUContext& c, GuestMemory& m) {
    fit_rope(m, uint32_t(c.gpr[3]));
    g_move_rope(c, m);
}
void move_rope_on_spu(PPUContext& c, GuestMemory& m) {
    fit_rope(m, uint32_t(c.gpr[3]));
    g_move_rope_on_spu(c, m);
}

// Moves the body of a character. The first step after a launch has no gravity, and a longer first step makes a higher jump. A little more speed at the
// launch gives the curve of 60: 2.02 m instead of 1.98 m at 120.
constexpr uint32_t kMoveBody = 0x00269860;  // (step, body)
constexpr uint32_t kBodyState = 0x1A0;      // bits 28 to 30: 2 in the air, bit 23: takes a new speed
constexpr uint32_t kNewSpeedUp = 0x2A4, kBodyGravity = 0x294, kBodyGravityPart = 0xC0, kGravityScale = 0x01057358;
rt::GenFn g_move_body = nullptr;

void move_body(PPUContext& c, GuestMemory& m) {
    static std::unordered_set<uint32_t> launched;  // in the last step, because some moves set the speed in each step
    const float step = float(c.f(1));
    const uint32_t body = uint32_t(c.gpr[3]);
    if (vblank_hz() > 60 && step > 0 && step < 1.0f / 60) {
        const uint32_t state = m.read<uint32_t>(body + kBodyState);
        const float up = m.read<float>(body + kNewSpeedUp);
        if ((state >> 28 & 7) != 2 || !(state >> 23 & 1) || !(up > 0)) launched.erase(body);
        else if (launched.insert(body).second) {
            const float gravity = m.read<float>(body + kBodyGravity) * m.read<float>(kGravityScale) * m.read<float>(body + kBodyGravityPart);
            m.write<float>(body + kNewSpeedUp, up - gravity * (1.0f / 60 - step) / 2);
        }
    }
    g_move_body(c, m);
}

}  // namespace

float smoothing_kept(GuestMemory& m, float kept, float seconds, bool swapped) {
    const float step = m.read<float>(kFrameTime), part = step > 0 ? part_of_60(step) : 60 / float(vblank_hz());
    if (swapped) kept = 1.0f - (1.0f - kept) / part;
    else seconds /= part;
    if (kept >= kLeast && kept <= kMost) {
        const int frames = std::clamp(int(std::fma(seconds, 60.0f, 0.5f)), 1, kMostFrames);
        kept = m.read<float>(kTable + uint32_t(int(kept * kParts) * kMostFrames + frames - 1) * 4);
    }
    return kept > 0 ? std::pow(kept, part) : kept;
}

void install_frame_rate() {
    constexpr rt::GenFn kWith[kSmoothings] = {smoothing<Kept>, smoothing<Towards>, smoothing<Towards2>, smoothing<Towards3>, smoothing<TowardsAngle>};
    const auto replace = [](uint32_t function, rt::GenFn with) {
        if (!rt::has_direct_call(function)) SLY4_WARN("frame rate: the game code was translated by an older version, run tools/setup.sh again");
        return rt::replace_function(function, with);
    };
    for (int i = 0; i < kSmoothings; ++i) g_smoothing[i] = replace(kSmoothing[i], kWith[i]);
    g_brake_to = replace(kBrakeTo, brake_to);
    g_advance_states = replace(kAdvanceStates, advance_states);
    g_turn = replace(kTurn, turn);
    g_coast = rt::replace_function(kCoast, coast);
    g_pull_eye = rt::replace_function(kPullEye, pull_eye);
    g_move_body = rt::replace_function(kMoveBody, move_body);
    g_move_rope = replace(kMoveRope, move_rope);
    g_move_rope_on_spu = replace(kMoveRopeOnSpu, move_rope_on_spu);
}

void frame_rate_tick(GuestMemory& m) {
    if (vblank_hz() == 60) return;
    m.write<float>(kRefreshRate, float(vblank_hz()));
    if (vblank_hz() < 60) return;
    m.write<uint32_t>(kHighestRate, 1000);
    // Some of the values are beside the code, which is read only.
    static bool open = false;
    if (!std::exchange(open, true))
        for (const PerFrame& v : g_per_frame) m.protect(v.at & ~0xFFFu, 0x1000, Protection::ReadWrite);
    const float part = part_of_60(m.read<float>(kFrameTime));
    for (PerFrame& v : g_per_frame) v.fit(m, part);
}

}  // namespace sly4
