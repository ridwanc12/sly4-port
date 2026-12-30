#pragma once
// The motion sensor of the PS3 controller. The game uses it for safes, for some minigames and in a few jobs, without another way to
// play them. A controller with such a sensor is read as it is. For all others the right stick tilts, and a quick move of it from one
// side to the opposite one shakes.
#include <cstdint>

namespace sly4 {

struct MotionSensor {
    uint16_t x = 512, y = 399, z = 512;  // 512 is zero and 113 is the gravity. Lying flat, it is all in y
};

class PadMotion {
public:
    // stick_x, stick_y: 0 to 255 with 128 in the middle, y down. gravity: what a real sensor measures, in g, with x to the right, y up
    // and z to the player, or null. now: seconds.
    MotionSensor read(uint16_t stick_x, uint16_t stick_y, const float* gravity, double now);

private:
    double side_x_ = 0, side_y_ = 0, side_at_ = -1;  // where the stick was far out the last time
    double shaken_at_ = -1;
};

}  // namespace sly4
