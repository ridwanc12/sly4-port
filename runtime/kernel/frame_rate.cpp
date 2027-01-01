#include "kernel/frame_rate.h"

#include <algorithm>
#include <cmath>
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

// A number of the game that is right for 60 only.
struct PerFrame {
    uint32_t at;
    float original = 0, written = 0;

    void scale(GuestMemory& m, float factor) {
        const float now = m.read<float>(at);
        if (now != written) original = now;
        m.write<float>(at, written = original * factor);
    }
};

// Values that the game adds once in each frame.
PerFrame g_per_frame[] = {
    {0x01088838},  // turn of the costume in the hideout
    {0x003CD288},  // ping-pong: step of the player
    {0x003D0398},  // ping-pong: step of the computer
};

// The part of a frame at 60 that a step has.
float part_of_60(float step) { return std::clamp(step * 60, 0.0f, 1.0f); }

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
    if (vblank_hz() > 60) g_eye_turn.scale(m, (1 - kEyeDamping / 60) / (1 - kEyeDamping * std::min(float(c.f(1)), 1.0f / 60)));
    g_pull_eye(c, m);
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
    for (int i = 0; i < kSmoothings; ++i) {
        if (!rt::has_direct_call(kSmoothing[i])) SLY4_WARN("frame rate: the game code was translated by an older version, run tools/setup.sh again");
        g_smoothing[i] = rt::replace_function(kSmoothing[i], kWith[i]);
    }
    g_pull_eye = rt::replace_function(kPullEye, pull_eye);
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
    for (PerFrame& v : g_per_frame) v.scale(m, part);
}

}  // namespace sly4
