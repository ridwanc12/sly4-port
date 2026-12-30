#include "gpu/button_pictures.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

namespace sly4::rsx {
namespace {

std::atomic<bool> g_xbox{false}, g_stick_tilts{false};

constexpr size_t kSheetPixels = 512 * 512;

struct Color {
    float r, g, b;
};
constexpr Color kGreen{120, 205, 70}, kRed{235, 70, 60}, kBlue{80, 155, 245}, kYellow{250, 200, 55};
constexpr Color kEngraved{27, 33, 34}, kEdge{150, 160, 160};

Color mix(Color a, Color b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }

struct Point {
    float x, y;
};
using Line = std::vector<Point>;

// Part of an ellipse, angles in degrees, 0 = right, 90 = down.
Line arc(float cx, float cy, float rx, float ry, float from, float to) {
    constexpr int kSteps = 12;
    Line l;
    for (int i = 0; i <= kSteps; ++i) {
        const float a = (from + (to - from) * i / kSteps) * 3.14159265f / 180;
        l.push_back({cx + rx * std::cos(a), cy + ry * std::sin(a)});
    }
    return l;
}
Line join(Line a, const Line& b, const Line& c = {}) {
    a.insert(a.end(), b.begin(), b.end());
    a.insert(a.end(), c.begin(), c.end());
    return a;
}

// The strokes of a letter in a box from 0,0 to 1,1.
std::vector<Line> letter(char c) {
    switch (c) {
        case 'A': return {{{0, 1}, {0.5f, 0}, {1, 1}}, {{0.2f, 0.66f}, {0.8f, 0.66f}}};
        case 'B':
            return {{{0, 0}, {0, 1}},
                    join({{0, 0}}, arc(0.55f, 0.24f, 0.36f, 0.24f, -90, 90), {{0, 0.48f}}),
                    join({{0, 0.48f}}, arc(0.6f, 0.74f, 0.4f, 0.26f, -90, 90), {{0, 1}})};
        case 'L': return {{{0, 0}, {0, 1}, {0.9f, 1}}};
        case 'R':
            return {{{0, 1}, {0, 0}}, join({{0, 0}}, arc(0.6f, 0.28f, 0.38f, 0.28f, -90, 90), {{0, 0.56f}}), {{0.55f, 0.56f}, {1, 1}}};
        case 'S': return {join(arc(0.5f, 0.25f, 0.46f, 0.25f, -25, -270), arc(0.5f, 0.75f, 0.46f, 0.25f, -90, 155))};
        case 'T': return {{{0, 0}, {1, 0}}, {{0.5f, 0}, {0.5f, 1}}};
        case 'X': return {{{0, 0}, {1, 1}}, {{1, 0}, {0, 1}}};
        case 'Y': return {{{0, 0}, {0.5f, 0.52f}, {1, 0}}, {{0.5f, 0.52f}, {0.5f, 1}}};
        default: return {};
    }
}

float distance(Point p, Point a, Point b) {
    const float dx = b.x - a.x, dy = b.y - a.y, length = dx * dx + dy * dy;
    const float t = length > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / length, 0.0f, 1.0f) : 0;
    return std::hypot(p.x - a.x - dx * t, p.y - a.y - dy * t);
}

struct Box {
    float x0, y0, x1, y1;
};

class Sheet {
public:
    Sheet(std::vector<uint8_t>& pixels, int width) : pixels_(pixels), width_(width), height_(int(pixels.size() / 4) / width) {}

    // The letters of a name side by side in the box.
    void text(const char* name, Box box, float thick, Color color, float gap = 0) {
        const int count = int(std::char_traits<char>::length(name));
        const float w = (box.x1 - box.x0 - gap * (count - 1)) / count, h = box.y1 - box.y0;
        for (int i = 0; i < count; ++i) {
            const float x = box.x0 + (w + gap) * i;
            std::vector<Line> lines = letter(name[i]);
            for (Line& l : lines)
                for (Point& p : l) p = {x + p.x * w, box.y0 + p.y * h};
            each({x - thick, box.y0 - thick, x + w + thick, box.y1 + thick}, [&](Point p, uint8_t* to) {
                float d = 1e9f;
                for (const Line& l : lines)
                    for (size_t k = 1; k < l.size(); ++k) d = std::min(d, distance(p, l[k - 1], l[k]));
                paint(to, color, cover(thick / 2 - d));
            });
        }
    }

    // Dark letters with a light edge below them, in place of the ones in the box.
    void engraved(const char* name, Box old, float thick) {
        erase(old);
        constexpr float kSide = 4, kTop = 4.5f, kGap = 9;
        const Box box{old.x0 + kSide, old.y0 + kTop, old.x1 - kSide, old.y1 - kTop};
        text(name, {box.x0 + 0.8f, box.y0 + 0.8f, box.x1 + 0.8f, box.y1 + 0.8f}, thick, kEdge, kGap);
        text(name, box, thick, kEngraved, kGap);
    }

    // A round cap without a symbol. under_edge: the white edge of the picture lies over its upper part.
    void cap(Point at, float rx, float ry, Color top, Color bottom, bool under_edge) {
        each({at.x - rx - 1, at.y - ry - 1, at.x + rx + 1, at.y + ry + 1}, [&](Point p, uint8_t* to) {
            const float dx = (p.x - at.x) / rx, dy = (p.y - at.y) / ry;
            float amount = cover((1 - std::hypot(dx, dy)) * std::min(rx, ry));
            if (under_edge && dy < -0.35f)
                amount *= 1 - std::clamp((float(std::min({to[0], to[1], to[2]})) - 120) / 120, 0.0f, 1.0f);
            paint(to, mix(top, bottom, (dy + 1) / 2), amount);
        });
    }

    void clear(Box box) {
        each(box, [](Point, uint8_t* to) { std::memset(to, 0, 4); });
    }

    // A round shape of its own, not only a color on something that is there.
    void disc(Point at, float r, Color color) {
        each({at.x - r - 1, at.y - r - 1, at.x + r + 1, at.y + r + 1}, [&](Point p, uint8_t* to) {
            const float amount = cover(r - std::hypot(p.x - at.x, p.y - at.y));
            if (amount <= 0) return;
            if (!to[3]) to[0] = uint8_t(color.r), to[1] = uint8_t(color.g), to[2] = uint8_t(color.b);
            paint(to, color, amount);
            to[3] = std::max(to[3], uint8_t(amount * 255 + 0.5f));
        });
    }

private:
    static float cover(float inside) { return std::clamp(inside + 0.5f, 0.0f, 1.0f); }

    template <class F>
    void each(Box b, F&& draw) {
        const int x1 = std::min(width_, int(std::ceil(b.x1))), y1 = std::min(height_, int(std::ceil(b.y1)));
        for (int y = std::max(0, int(b.y0)); y < y1; ++y)
            for (int x = std::max(0, int(b.x0)); x < x1; ++x) draw({x + 0.5f, y + 0.5f}, at(x, y));
    }

    static void paint(uint8_t* to, Color c, float amount) {
        const Color now = mix({float(to[0]), float(to[1]), float(to[2])}, c, amount);
        to[0] = uint8_t(now.r + 0.5f), to[1] = uint8_t(now.g + 0.5f), to[2] = uint8_t(now.b + 0.5f);
    }

    // Each row goes smoothly from the pixel left of the box to the one right of it.
    void erase(Box b) {
        const int x0 = int(b.x0), x1 = int(b.x1);
        for (int y = int(b.y0); y < int(b.y1); ++y) {
            const uint8_t *left = at(x0, y), *right = at(x1, y);
            const Color a{float(left[0]), float(left[1]), float(left[2])}, c{float(right[0]), float(right[1]), float(right[2])};
            for (int x = x0 + 1; x < x1; ++x) paint(at(x, y), mix(a, c, float(x - x0) / float(x1 - x0)), 1);
        }
    }

    uint8_t* at(int x, int y) { return &pixels_[(size_t(y) * width_ + x) * 4]; }

    std::vector<uint8_t>& pixels_;
    int width_, height_;
};

void draw_flat(Sheet& s) {
    constexpr Color kTop{150, 156, 156}, kBottom{52, 58, 58};
    constexpr struct {
        const char* name;
        Point at;
        Color color;
    } kFaces[] = {{"Y", {89.5f, 153}, kYellow}, {"X", {202.5f, 153}, kBlue}, {"B", {314, 153}, kRed}, {"A", {426.5f, 153}, kGreen}};
    for (const auto& f : kFaces) {
        s.cap(f.at, 38, 33.5f, kTop, kBottom, false);
        s.text(f.name, {f.at.x - 13, f.at.y - 17, f.at.x + 13, f.at.y + 17}, 8.5f, f.color);
    }
    s.engraved("LB", {63, 222, 117, 264}, 8);
    s.engraved("RB", {384, 222, 439, 264}, 8);
    s.engraved("LT", {222, 226, 287, 268}, 8);
    s.engraved("RT", {40, 328, 113, 373}, 8);
    for (const auto& [name, x] : {std::pair{"LS", 202.5f}, std::pair{"RS", 307.5f}}) {
        s.cap({x, 354}, 36, 32, kTop, kBottom, false);
        s.text(name, {x - 24, 340, x + 24, 368}, 7.5f, kEngraved, 10);
    }
}

void draw_moving(Sheet& s) {
    constexpr Color kTop{98, 106, 106}, kBottom{58, 65, 65};
    constexpr struct {
        const char* name;
        Point up, down;
        Color color;
    } kFaces[] = {{"B", {192, 43}, {78, 52}, kRed}, {"X", {323, 43}, {437, 52}, kBlue}, {"A", {78, 142}, {192, 151}, kGreen}, {"Y", {323, 142}, {437, 151}, kYellow}};
    for (const auto& f : kFaces)
        for (const Point at : {f.up, f.down}) {
            s.cap(at, 38.5f, 21.5f, kTop, kBottom, true);
            s.text(f.name, {at.x - 14, at.y - 9, at.x + 14, at.y + 11}, 7.5f, f.color);
        }
    s.engraved("LB", {74, 227, 125, 251}, 5.5f);
    s.engraved("LB", {265, 236, 316, 260}, 5.5f);
    s.engraved("RB", {73, 327, 125, 351}, 5.5f);
    s.engraved("RB", {263, 336, 316, 361}, 5.5f);
    s.engraved("LT", {54, 423, 112, 449}, 5.5f);
    s.engraved("LT", {204, 432, 262, 458}, 5.5f);
}

// The controller lies flat, tilts to the sides, and moves up and down.
void draw_tilt(Sheet& s) {
    constexpr Color kRing{150, 168, 170}, kHole{34, 40, 41}, kRim{70, 78, 79}, kCap{108, 118, 119};
    constexpr float kFar = 9;
    constexpr struct {
        Point at, move;
    } kSticks[] = {{{63, 48}, {0, 0}},   {{154.5f, 50}, {-1, 0}}, {{246.5f, 50}, {1, 0}}, {{338.5f, 50}, {1, 0}},
                   {{432.5f, 48}, {-1, 0}}, {{567, 48}, {0, 1}},     {{659, 48}, {0, -1}}};
    s.clear({0, 0, 720, 100});
    for (const auto& k : kSticks) {
        const Point cap{k.at.x + k.move.x * kFar, k.at.y + k.move.y * kFar};
        s.disc(k.at, 25, kRing);
        s.disc(k.at, 22, kHole);
        s.disc(cap, 18, kRim);
        s.disc(cap, 16, kCap);
        s.text("R", {cap.x - 5, cap.y - 7, cap.x + 5, cap.y + 7}, 3.5f, kEngraved);
    }
}

uint64_t sum(const std::vector<uint8_t>& bytes) {
    uint64_t h = 0xCBF29CE484222325;
    for (const uint8_t b : bytes) h = (h ^ b) * 0x100000001B3;
    return h;
}

// Texture data of 4x4 pixels: 8 bytes of alpha, two colors of 16 bits and a number of 2 bits for each pixel.
void unpack_dxt5(const uint8_t* block, uint8_t* to, size_t pitch) {
    uint32_t alpha[8] = {block[0], block[1]}, color[4][3];
    for (uint32_t i = 1; i < 7; ++i)
        alpha[i + 1] = alpha[0] > alpha[1] ? ((7 - i) * alpha[0] + i * alpha[1]) / 7 : i < 5 ? ((5 - i) * alpha[0] + i * alpha[1]) / 5 : i == 5 ? 0 : 255;
    for (int i = 0; i < 2; ++i) {
        const uint32_t c = block[8 + i * 2] | uint32_t(block[9 + i * 2]) << 8, r = c >> 11, g = c >> 5 & 63, b = c & 31;
        color[i][0] = r << 3 | r >> 2, color[i][1] = g << 2 | g >> 4, color[i][2] = b << 3 | b >> 2;
    }
    for (int k = 0; k < 3; ++k) color[2][k] = (2 * color[0][k] + color[1][k]) / 3, color[3][k] = (color[0][k] + 2 * color[1][k]) / 3;
    uint64_t alpha_bits = 0;
    uint32_t color_bits = 0;
    std::memcpy(&alpha_bits, block + 2, 6);
    std::memcpy(&color_bits, block + 12, 4);
    for (int i = 0; i < 16; ++i, alpha_bits >>= 3, color_bits >>= 2) {
        uint8_t* pixel = to + i / 4 * pitch + i % 4 * 4;
        for (int k = 0; k < 3; ++k) pixel[k] = uint8_t(color[color_bits & 3][k]);
        pixel[3] = uint8_t(alpha[alpha_bits & 7]);
    }
}

}  // namespace

void set_button_pictures(bool xbox_names, bool stick_tilts) { g_xbox = xbox_names, g_stick_tilts = stick_tilts; }
bool changes_buttons(ButtonSheet sheet) { return sheet == ButtonSheet::Tilt ? g_stick_tilts.load() : sheet != ButtonSheet::None && g_xbox; }

ButtonSheet button_sheet(const std::vector<uint8_t>& blocks) {
    if (blocks.size() != kSheetPixels) return ButtonSheet::None;
    switch (sum(blocks)) {
        case 0x5A33803E654C1E8B: return ButtonSheet::Flat;
        case 0xDD560ECAAAA26B07: return ButtonSheet::Moving;
        case 0x06E19D94C2D7F759: return ButtonSheet::MovingTrigger;
        case 0xDE5A7F91FEEC4182: return ButtonSheet::Tilt;
        default: return ButtonSheet::None;
    }
}

std::vector<uint8_t> changed_buttons(ButtonSheet sheet, const std::vector<uint8_t>& blocks) {
    const size_t width = sheet == ButtonSheet::Tilt ? 1024 : 512, across = width / 4, pitch = width * 4;
    std::vector<uint8_t> pixels(kSheetPixels * 4);
    for (size_t i = 0; i < kSheetPixels / 16; ++i) unpack_dxt5(&blocks[i * 16], &pixels[i / across * 4 * pitch + i % across * 16], pitch);
    Sheet s(pixels, int(width));
    if (sheet == ButtonSheet::Tilt) draw_tilt(s);
    if (sheet == ButtonSheet::Flat) draw_flat(s);
    if (sheet == ButtonSheet::Moving) draw_moving(s);
    if (sheet == ButtonSheet::MovingTrigger) {
        s.engraved("RT", {52, 92, 113, 118}, 5.5f);
        s.engraved("RT", {199, 102, 262, 127}, 5.5f);
    }
    return pixels;
}

}  // namespace sly4::rsx
