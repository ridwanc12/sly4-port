#include <cmath>

#include "check.h"
#include "kernel/pad_motion.h"

using sly4::MotionSensor;
using sly4::PadMotion;

TEST(pad_motion_at_rest_lies_flat) {
    PadMotion m;
    const MotionSensor s = m.read(128, 128, nullptr, 0);
    CHECK_EQ(s.x, 512); CHECK_EQ(s.y, 399); CHECK_EQ(s.z, 512);
}

TEST(pad_motion_stick_tilts) {
    PadMotion m;
    const MotionSensor right = m.read(255, 128, nullptr, 0), half = m.read(200, 128, nullptr, 1), forward = m.read(128, 0, nullptr, 2);
    CHECK(right.x > 612 && right.z == 512 && right.y > 470);
    CHECK(half.x > 512 && half.x < right.x && half.y < right.y);
    CHECK(forward.z < 412 && forward.x == 512);
}

TEST(pad_motion_length_is_the_gravity) {
    PadMotion m;
    for (int x = 0; x < 256; x += 15)
        for (int y = 0; y < 256; y += 15) {
            const MotionSensor s = m.read(uint16_t(x), uint16_t(y), nullptr, x * 1000 + y);
            const int dx = s.x - 512, dy = s.y - 512, dz = s.z - 512, way = dx * dx + dy * dy + dz * dz;
            CHECK(way > 111 * 111 && way < 115 * 115);
        }
}

TEST(pad_motion_real_sensor) {
    PadMotion m;
    const float flat[3] = {0, 1, 0}, right_side_down[3] = {-1, 0, 0};
    const MotionSensor a = m.read(128, 128, flat, 0), b = m.read(128, 128, right_side_down, 1), stick = m.read(255, 128, flat, 2);
    CHECK_EQ(a.x, 512); CHECK_EQ(a.y, 399); CHECK_EQ(a.z, 512);
    CHECK_EQ(b.x, 625); CHECK_EQ(b.y, 512);
    CHECK(stick.x > 612);
}

TEST(pad_motion_shake) {
    PadMotion m;
    const auto strength = [](const MotionSensor& s) { return std::hypot((s.x - 512) / 511.0, (s.y - 512) / 511.0, (s.z - 512) / 511.0); };
    const auto shakes = [&](uint16_t x, double at) { return strength(m.read(x, 128, nullptr, at)) > 1.02; };
    CHECK(!shakes(0, 0) && !shakes(128, 0.1));
    CHECK(shakes(255, 0.2) && shakes(255, 0.25));  // from left to right in 0.2 s
    CHECK(!shakes(255, 0.31));
    CHECK(!shakes(255, 1) && !shakes(128, 1.1) && !shakes(0, 1.6));  // too slow
    CHECK(strength(m.read(128, 0, nullptr, 3)) < 0.3 && strength(m.read(128, 255, nullptr, 3.1)) > 1.02);  // up and down
}
