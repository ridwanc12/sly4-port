#include "check.h"
#include "kernel/frame_rate.h"
#include "kernel/hle.h"
#include "memory/guest_memory.h"

#include <cmath>

using namespace sly4;

namespace {

constexpr uint32_t kFrameTime = 0x011DE098, kRefreshesPerFrame = 0x010F0E68, kTable = 0x00AEB804;

// The table of the game: part ^ frames for 400 parts and 1 to 6 frames.
void fill(GuestMemory& m) {
    m.reserve();
    m.commit(kTable & ~0xFFFu, 0x4000, Protection::ReadWrite);
    m.commit(kFrameTime & ~0xFFFu, 0x1000, Protection::ReadWrite);
    for (uint32_t part = 0; part < 400; ++part)
        for (uint32_t frames = 1; frames <= 6; ++frames)
            m.write<float>(kTable + (part * 6 + frames - 1) * 4, float(std::pow(part / 400.0, frames)));
}

// What is left after one 60th of a second in steps of 1 / (60 * n). time_scale is the slow motion of an object.
float after_a_60th(GuestMemory& m, int n, float kept, float seconds, bool swapped) {
    const float step = 1.0f / float(60 * n);
    m.write<float>(kFrameTime, step);
    float left = 1;
    for (int i = 0; i < n; ++i) left *= swapped ? smoothing_kept(m, 1.0f - step, seconds, true) : smoothing_kept(m, kept, seconds * step * 60, false);
    return left;
}

}  // namespace

TEST(smoothing_is_the_same_at_any_frame_rate) {
    GuestMemory m;
    fill(m);
    for (const float kept : {0.001f, 0.0325f, 0.3f, 0.5f, 0.875f, 0.985f, 0.9975f, 0.999f})
        for (const float seconds : {1.0f / 60, 0.5f / 60, 3.0f / 60}) {  // normal, slow and fast objects
            const float at_60 = after_a_60th(m, 1, kept, seconds, false);
            for (const int n : {2, 3, 4, 8}) CHECK(std::abs(after_a_60th(m, n, kept, seconds, false) - at_60) < 1e-4f);
        }
    for (const float seconds : {0.01f, 0.05f, 0.1f, 1.0f}) {
        const float at_60 = after_a_60th(m, 1, 0, seconds, true);
        for (const int n : {2, 3, 4, 8}) CHECK(std::abs(after_a_60th(m, n, 0, seconds, true) - at_60) < 1e-4f);
    }
}

TEST(smoothing_at_60_is_the_table_of_the_game) {
    GuestMemory m;
    fill(m);
    m.write<float>(kFrameTime, 1.0f / 60);
    CHECK(smoothing_kept(m, 0.875f, 1.0f / 60, false) == 0.875f);
    CHECK(smoothing_kept(m, 0.5f, 2.0f / 60, false) == 0.25f);
    CHECK(smoothing_kept(m, 0.999f, 1.0f / 60, false) == 0.999f);
}

TEST(work_without_a_step_happens_60_times_in_a_second_and_30_times_in_a_film) {
    GuestMemory m;
    m.reserve();
    m.commit(0x00010000, 0x00B00000, Protection::ReadWrite);
    m.commit(0x01000000, 0x00200000, Protection::ReadWrite);
    for (const bool film : {false, true})
        for (const double rate : {120.0, 144.0, 165.0, 240.0, 1000.0}) {
            set_vblank_hz(rate);
            m.write<uint32_t>(kRefreshesPerFrame, film ? 2 : 1);
            m.write<float>(kFrameTime, float(1 / rate));
            int beats = 0;
            for (int i = 0; i < int(rate) * 10; ++i) frame_rate_tick(m), beats += is_beat();
            CHECK(std::abs(beats - (film ? 300 : 600)) <= 1);
        }
    m.write<uint32_t>(kRefreshesPerFrame, 1);
    set_vblank_hz(60);
    for (int i = 0; i < 3; ++i) {
        frame_rate_tick(m);
        CHECK(is_beat());
    }
}
