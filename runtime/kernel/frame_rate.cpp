#include "kernel/frame_rate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <unordered_map>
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
constexpr uint32_t kRefreshesPerFrame = 0x010F0E68;  // integer: 1, and 2 in films

// The part of a frame at 60 that a step has.
float part_of_60(float step) { return std::clamp(step * 60, 0.0f, 1.0f); }

// The length of a frame in the original: 1/60 s, and 1/30 s in films and while a level begins. Work that happens once in a frame counts these frames.
float g_usual_step = 1.0f / 60;
float part_of_frame(float step) { return std::clamp(step / g_usual_step, 0.0f, 1.0f); }

// The part of the way to a target for this frame, when a frame of the original goes the part of_frame.
float part_of_way(GuestMemory& m, float of_frame) { return 1 - std::pow(1 - of_frame, part_of_frame(m.read<float>(kFrameTime))); }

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
    void restore(GuestMemory& m) {
        write(m, [](float was, float) { return was; }, 0);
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
    {0x0105C608},  // most that the physics changes the speed of a character
    {0x0017337C},  // most way of an object in one of its states
    {0x0018A560},  // cost of an ability while the button is held
    {0x003E070C},  // minigame: distance of the camera from several characters
    {0x00165DAC, PerFrame::Kept},  // directions in which the player touched a wall
    {0x00189F04, PerFrame::Kept}, {0x00189F08, PerFrame::Approached},  // direction of the walker
    {0x001867CC, PerFrame::Approached}, {0x0018BC80, PerFrame::Approached},  // ground below the walker and its turn
    {0x00189B14, PerFrame::Kept}, {0x00189B18, PerFrame::Approached},  // direction of two more walkers
    {0x0018AD60, PerFrame::Kept}, {0x0018AD64, PerFrame::Approached},
    {0x0019111C, PerFrame::Approached},  // an enemy gets upright again
    {0x00195424, PerFrame::Kept}, {0x00195428, PerFrame::Approached},  // direction of an enemy that keeps away from others
    {0x0003DC88, PerFrame::Kept}, {0x0003DC8C, PerFrame::Approached},  // tilt of an object on the ground
    {0x00109870, PerFrame::Approached},  // place that the camera looks at, between the player and a target
    {0x002AF608, PerFrame::Approached},  // points of a chain that follow a path
    {0x003E0298, PerFrame::Approached}, {0x00417EB0, PerFrame::Approached},  // cameras of two minigames
    {0x00283880, PerFrame::Kept}, {0x00283884, PerFrame::Approached},  // distances of objects on a path to their neighbours
    {0x003ECD44, PerFrame::Kept},  // minigames: shake of the bars, brakes of the ship, push in a fight
    {0x00411D24, PerFrame::Kept}, {0x0041262C, PerFrame::Kept},
    {0x010890A8, PerFrame::Approached}, {0x003E071C, PerFrame::Approached}, {0x01085AA0, PerFrame::Approached},  // cameras of minigames
    {0x010418A8, PerFrame::Approached}, {0x00039668, PerFrame::Approached},  // turn of an object and the way of another to its place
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
        g_eye_turn.write(m, [](float was, float step) { return was * (1 - kEyeDamping * g_usual_step) / (1 - kEyeDamping * step); }, std::min(float(c.f(1)), g_usual_step));
    g_pull_eye(c, m);
}

// Moves a value to a target and brakes before it. The result is the same for any number of steps if the target stays where it is. The progress of a
// roller, a drum that the player turns by running, goes to a target that is only input * step away, so it was slower with shorter steps.
constexpr uint32_t kBrakeTo = 0x004A87F8;  // (value, target, step) -> value
constexpr uint32_t kRollerProgress = 0x001B11D4;
rt::GenFn g_brake_to = nullptr;

void brake_to(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() <= 60 || uint32_t(c.lr) - 4 != kRollerProgress) return g_brake_to(c, m);
    const float from = float(c.f(1)), to = float(c.f(2)), step = float(c.f(3)), part = part_of_frame(step);
    if (part <= 0) return g_brake_to(c, m);
    c.set_f(2, from + (to - from) / part);
    c.set_f(3, step / part);
    g_brake_to(c, m);
    c.set_f(1, from + (float(c.f(1)) - from) * part);
}

// Advances the state machine of an object. Code that has no step at hand gives 1/60 s in each frame, in the main loop too.
constexpr uint32_t kAdvanceStates = 0x004CF790;  // (object, step)
constexpr float kOneFrame = 0.0167f;
rt::GenFn g_advance_states = nullptr;

void advance_states(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() > 60 && float(c.f(1)) == kOneFrame) c.set_f(1, kOneFrame * part_of_frame(m.read<float>(kFrameTime)));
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
    m.write<float>(at, 1 - std::pow(1 - was, part_of_frame(float(c.f(1)))));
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
    const float part = part_of_frame(m.read<float>(uint32_t(c.gpr[4]) + 4));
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
constexpr uint32_t kBodyOwner = 0x20, kBody = 0x10;
rt::GenFn g_move_body = nullptr;

uint32_t physics_body(GuestMemory& m, uint32_t character) {
    const uint32_t owner = m.read<uint32_t>(character + kBodyOwner);
    return owner ? m.read<uint32_t>(owner + kBody) : 0;
}

std::unordered_map<uint32_t, uint32_t> g_moved;  // body of a character, last frame in which its speed was set
uint32_t g_frame = 0;

bool is_of_character(uint32_t body) {
    const auto it = g_moved.find(body);
    return it != g_moved.end() && g_frame - it->second <= 1;
}

void move_body(PPUContext& c, GuestMemory& m) {
    static std::unordered_set<uint32_t> launched;  // in the last step, because some moves set the speed in each step
    const float step = float(c.f(1));
    const uint32_t body = uint32_t(c.gpr[3]);
    if (vblank_hz() > 60 && step > 0 && step < 1.0f / 60) {
        if (g_moved.size() > 1000) g_moved.clear();
        g_moved[physics_body(m, body)] = g_frame;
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

// Blends of two places and of two turns. These calls give a part that is fixed for each frame.
constexpr uint32_t kBlend[] = {0x00735C20, 0x0074BDF8};  // (part, result, from, to)
constexpr uint32_t kBlendsOf60[] = {0x171024, 0x171098, 0x281080, 0x281974};
rt::GenFn g_blend[std::size(kBlend)] = {};

template <size_t I>
void blend(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() > 60 && std::ranges::count(kBlendsOf60, uint32_t(c.lr) - 4)) c.set_f(1, part_of_way(m, float(c.f(1))));
    g_blend[I](c, m);
}

// In one of its states a camera goes a tenth of the way to a fixed place in each frame.
constexpr uint32_t kFixedCamera = 0x00112CC8;  // (camera, -, result)
rt::GenFn g_fixed_camera = nullptr;

void fixed_camera(PPUContext& c, GuestMemory& m) {
    const uint32_t camera = uint32_t(c.gpr[3]), result = uint32_t(c.gpr[5]) + 0x30;
    if (vblank_hz() <= 60 || !m.read<uint8_t>(camera + 0x50)) return g_fixed_camera(c, m);
    const uint32_t at = m.read<uint32_t>(camera + 4) + 0x90;
    const std::array<float, 3> from = {m.read<float>(at), m.read<float>(at + 4), m.read<float>(at + 8)};
    g_fixed_camera(c, m);
    const float share = part_of_way(m, 0.1f) / 0.1f;
    for (uint32_t i = 0; i < 3; ++i) m.write<float>(result + i * 4, from[i] + (m.read<float>(result + i * 4) - from[i]) * share);
}

// A minigame keeps 0.9 of a value in each frame and adds 0.1 of its target. The code uses the same 0.1 for other things.
constexpr uint32_t kGlide = 0x003F4198;  // (game, -)
constexpr uint32_t kGlideTarget = 0x9C, kGlideValue = 0xA0;
rt::GenFn g_glide = nullptr;

void glide(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() <= 60) return g_glide(c, m);
    const uint32_t at = uint32_t(c.gpr[3]) + kGlideValue;
    const float was = m.read<float>(at), to = m.read<float>(uint32_t(c.gpr[3]) + kGlideTarget);
    const float given = to + (was - to) * (1 - part_of_way(m, 0.1f)) / 0.9f;
    m.write<float>(at, given);
    g_glide(c, m);
    if (m.read<float>(at) == given) m.write<float>(at, was);  // not used in this frame
}

// Switches the movement of a character by the physics on or off, it is off in a film. Off puts the body to its object, but the physics still pushes the
// body out of the ground, faster with shorter steps. So it left the ground for good, and the character was in the air after the film.
constexpr uint32_t kSwitchBody = 0x0026D7B0;  // (character, on)
constexpr uint32_t kIsOn = 0x10, kBodyPlace = 0x120, kPlace = 0x1E0, kUp = 0x210, kHalfHeight = 0x1D0;
constexpr float kLeftGround = 0.02f;  // m
rt::GenFn g_switch_body = nullptr;

bool has_left_its_place(GuestMemory& m, uint32_t character) {
    const uint32_t body = physics_body(m, character);
    if (!body) return false;
    float way[3];
    for (uint32_t i = 0; i < 3; ++i) {
        const float middle = m.read<float>(character + kPlace + i * 4) + m.read<float>(character + kUp + i * 4) * m.read<float>(character + kHalfHeight);
        way[i] = m.read<float>(body + kBodyPlace + i * 4) - middle;
    }
    return std::hypot(way[0], way[1], way[2]) > kLeftGround;
}

void switch_body(PPUContext& c, GuestMemory& m) {
    const uint64_t character = c.gpr[3], on = c.gpr[4];
    if (vblank_hz() > 60 && uint8_t(on) && !m.read<uint8_t>(uint32_t(character) + kIsOn) && has_left_its_place(m, uint32_t(character))) {
        c.gpr[4] = 0;
        g_switch_body(c, m);
        c.gpr[3] = character;
        c.gpr[4] = on;
    }
    g_switch_body(c, m);
}

// Some work happens once in a frame and has no step. Above 60 it happens in some of the frames only, 60 times in a second, and 30
// times in films.
double g_since_beat = 0;  // in frames at 60
bool g_beat = true;

void next_beat(float part) {  // once in each frame
    g_beat = (g_since_beat += part) > 0.999;
    if (g_beat) g_since_beat = std::max(g_since_beat - 1, 0.0);
}

// A body that attracts others pushes each of them in every frame, and a push has no step. It breaks a loose one that is nearer than 1 m. A loose body keeps the speed. Near the middle one push changes
// it by 27 m/s, so loose bodies shake there by whole steps, and smaller pushes are not the same: both happen 60 times in a second. The speed of
// a character is set again in each frame, so a push lasts for one frame only: a character gets all of them.
constexpr uint32_t kPush = 0x00922CF0;  // (motion of a body, push)
constexpr uint32_t kAttract = 0x002B0B10, kAttractEnd = 0x002B1628, kMotion = 0xE0;
rt::GenFn g_push = nullptr;

void push(PPUContext& c, GuestMemory& m) {
    const uint32_t from = uint32_t(c.lr) - 4;
    if (g_beat || from < kAttract || from >= kAttractEnd || is_of_character(uint32_t(c.gpr[3]) - kMotion)) g_push(c, m);
}

constexpr uint32_t kIsBroken = 0x007377D8, kBeforeBreak = 0x002B0FAC;  // (object) -> 1 when it is broken already, and the call before a break
constexpr uint32_t kObjectFlags = 0xC0, kAlive = 0x500;
rt::GenFn g_is_broken = nullptr;

void is_broken(PPUContext& c, GuestMemory& m) {
    if (!g_beat && uint32_t(c.lr) - 4 == kBeforeBreak && !(m.read<uint32_t>(uint32_t(c.gpr[3]) + kObjectFlags) & kAlive)) c.gpr[3] = 1;
    else g_is_broken(c, m);
}

// Each group of places for enemies gets one try in every frame, until it has enough of them. Before a film a level had twice as many at 120.
constexpr uint32_t kPickPlace = 0x00453A88, kPickInFrame = 0x004540B8;  // (group, -) -> place or 0, and the call of the manager in each frame
rt::GenFn g_pick_place = nullptr;

void pick_place(PPUContext& c, GuestMemory& m) {
    if (!g_beat && uint32_t(c.lr) - 4 == kPickInFrame) c.gpr[3] = 0;
    else g_pick_place(c, m);
}

// Three rings go a part of the way to their angles in each frame. The parts are in the description of the object.
constexpr uint32_t kTurnRings = 0x001E79A8;  // (step, object)
constexpr uint32_t kDescription = 0xD8, kRingParts = 0x180;
rt::GenFn g_turn_rings = nullptr;

void turn_rings(PPUContext& c, GuestMemory& m) {
    if (vblank_hz() <= 60) return g_turn_rings(c, m);
    const uint32_t at = m.read<uint32_t>(uint32_t(c.gpr[3]) + kDescription) + kRingParts;
    std::array<float, 3> parts;
    for (uint32_t i = 0; i < 3; ++i) parts[i] = m.read<float>(at + i * 4), m.write<float>(at + i * 4, part_of_way(m, parts[i]));
    g_turn_rings(c, m);
    for (uint32_t i = 0; i < 3; ++i) m.write<float>(at + i * 4, parts[i]);
}

}  // namespace

bool is_beat() { return g_beat; }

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
    g_pick_place = replace(kPickPlace, pick_place);
    g_turn = replace(kTurn, turn);
    g_coast = rt::replace_function(kCoast, coast);
    g_pull_eye = rt::replace_function(kPullEye, pull_eye);
    g_move_body = rt::replace_function(kMoveBody, move_body);
    g_push = rt::replace_function(kPush, push);
    g_is_broken = rt::replace_function(kIsBroken, is_broken);
    g_turn_rings = rt::replace_function(kTurnRings, turn_rings);
    g_switch_body = rt::replace_function(kSwitchBody, switch_body);
    g_blend[0] = replace(kBlend[0], blend<0>);
    g_blend[1] = replace(kBlend[1], blend<1>);
    g_fixed_camera = rt::replace_function(kFixedCamera, fixed_camera);
    g_glide = rt::replace_function(kGlide, glide);
    g_move_rope = replace(kMoveRope, move_rope);
    g_move_rope_on_spu = replace(kMoveRopeOnSpu, move_rope_on_spu);
}

void frame_rate_tick(GuestMemory& m) {
    static bool was_fast = false, open = false;
    const bool fast = vblank_hz() > 60;
    m.write<float>(kRefreshRate, float(vblank_hz()));
    if (!fast && !was_fast) return;
    m.write<uint32_t>(kHighestRate, fast ? 1000 : 60);
    // Some of the values are beside the code, which is read only.
    if (!std::exchange(open, true))
        for (const PerFrame& v : g_per_frame) m.protect(v.at & ~0xFFFu, 0x1000, Protection::ReadWrite);
    g_usual_step = float(std::clamp(m.read<uint32_t>(kRefreshesPerFrame), 1u, 2u)) / 60;
    const float part = part_of_frame(m.read<float>(kFrameTime));
    for (PerFrame& v : g_per_frame) fast ? v.fit(m, part) : v.restore(m);
    next_beat(fast ? part : 1);
    ++g_frame;
    if (!fast) g_eye_turn.restore(m);
    was_fast = fast;
}

}  // namespace sly4
