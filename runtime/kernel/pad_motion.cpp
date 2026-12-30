#include "kernel/pad_motion.h"

#include <algorithm>
#include <cmath>

namespace sly4 {
namespace {

constexpr double kGravity = 113, kDeadZone = 0.12;
constexpr double kFullTilt = 1.3;                   // radians at the end of the stick, 75 degrees
constexpr double kFarOut = 0.6;                     // of the stick, for a shake
constexpr double kShakeWithin = 0.3, kShake = 0.1;  // seconds

uint16_t sensor(double g) { return uint16_t(std::clamp(std::lround(512 + g * kGravity), 0l, 1023l)); }

}  // namespace

MotionSensor PadMotion::read(uint16_t stick_x, uint16_t stick_y, const float* gravity, double now) {
    const double x = std::clamp((stick_x - 128) / 127.0, -1.0, 1.0), y = std::clamp((stick_y - 128) / 127.0, -1.0, 1.0);
    const double way = std::min(1.0, std::hypot(x, y));
    if (way > kFarOut) {
        if (x * side_x_ + y * side_y_ < -kFarOut * kFarOut && now - side_at_ < kShakeWithin) shaken_at_ = now;
        side_x_ = x, side_y_ = y, side_at_ = now;
    }
    double to[3] = {0, -1, 0};
    if (way > kDeadZone) {
        const double angle = (way - kDeadZone) / (1 - kDeadZone) * kFullTilt, flat = std::sin(angle) / std::hypot(x, y);
        to[0] = x * flat, to[1] = -std::cos(angle), to[2] = y * flat;
    } else if (gravity) {
        for (int i = 0; i < 3; ++i) to[i] = -gravity[i];
    }
    double strength = 1;
    if (shaken_at_ >= 0 && now - shaken_at_ < kShake)  // up to the end of the range, in the same direction
        strength = 512 / kGravity / std::max({std::abs(to[0]), std::abs(to[1]), std::abs(to[2]), 0.1});
    return {sensor(to[0] * strength), sensor(to[1] * strength), sensor(to[2] * strength)};
}

}  // namespace sly4
