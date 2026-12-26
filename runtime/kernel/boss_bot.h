#pragma once
// A simple player for the first boss fight. Both ports use this same file, so that the two fights can be compared.
#include <algorithm>
#include <cmath>

struct BossBotView {
    float dt = 0;
    float player[3]{}, boss[3]{};
    float camera[2]{};  // x and z of the view direction
    int state = 0;
    bool swords = false, armour = false, control = false;
    float ball = -1;  // metres to the nearest fireball that comes to the player, below 0: none
};

struct BossBotPad {
    float x = 0, y = 0;  // -1 to 1, right and up
    bool cross = false, square = false, l2 = false;
};

class BossBot {
public:
    BossBotPad step(const BossBotView& v) {
        constexpr int kFire = 5, kLargeRing = 6, kSmallRing = 7, kStunned = 18;
        BossBotPad pad;
        const bool ground = std::fabs(v.player[1] - last_height_) < 0.02f;
        last_height_ = v.player[1];
        jump_ = std::max(0.0f, jump_ - v.dt);
        swap_ = std::max(0.0f, swap_ - v.dt);
        swing_ += v.dt;
        if (!v.control) return pad;
        float x = v.boss[0] - v.player[0], z = v.boss[2] - v.player[2];
        const float distance = std::hypot(x, z);
        if (distance > 0.001f) x /= distance, z /= distance;
        const auto walk = [&](float speed) {
            pad.x = (z * v.camera[0] - x * v.camera[1]) * speed;
            pad.y = (x * v.camera[0] + z * v.camera[1]) * speed;
        };
        // The armour stops fire and sends fireballs back, but it cannot jump over the blades.
        const bool want = v.state == kFire || v.state == kLargeRing || v.state == kSmallRing || (v.state == kStunned && v.armour);
        if (want != v.armour && swap_ <= 0 && ground) swap_ = 1.5f;
        if (want != v.armour && swap_ > 0) {
            pad.l2 = swap_ > 1.4f;
            return pad;
        }
        if (v.state == kStunned) {
            const float hold = v.armour ? 0.35f : 0.1f, period = v.armour ? 1.2f : 0.5f;
            walk(distance > 2.0f ? 1.0f : 0.3f);
            if (distance > 2.0f) swing_ = 10;
            else if (swing_ > period) swing_ = 0;
            pad.square = swing_ < hold;
            return pad;
        }
        if (distance < 6.5f) walk(-1);
        else if (distance > 10.0f) walk(1);
        if (v.ball < 0 || !v.armour) guard_ = 0;
        else if (guard_ == 0 && v.ball < 9.0f) guard_ = 1;
        if (guard_ == 1 && v.ball < 2.4f) guard_ = 2;
        if (guard_ == 1) {
            pad.square = true;
            walk(0.6f);
        }
        if (ground && jump_ <= 0 && !v.armour && v.swords) jump_ = 0.2f;
        pad.cross = jump_ > 0.1f;
        return pad;
    }

private:
    float last_height_ = 0, jump_ = 0, swap_ = 0, swing_ = 10;
    int guard_ = 0;  // 1: the shield is raised for a fireball, 2: it was released
};
