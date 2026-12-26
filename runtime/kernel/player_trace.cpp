#include "kernel/player_trace.h"

#include <chrono>
#include <cstdio>
#include <vector>

#include "core/log.h"
#include "kernel/hle.h"

// File: "S4PT", then for each frame
//   u32 frame, f32 seconds of the frame, u16 pad[6] (digital 1 and 2, right x and y, left x and y), u32 entity
//   and, with an entity: u32 blocks, then per block u32 address, u32 type (0: the entity), u32 bytes, the bytes.
// Numbers are little endian, the bytes of the blocks are as in the PS3's memory.
namespace sly4 {
namespace {

constexpr GuestAddr kGame = 0xF65CA0, kFrameTime = 0x11DE098;
constexpr uint32_t kPlayer = 0x1078, kComponents = 0xF8, kEntityBytes = 0x300, kComponentBytes = 0x700;

FILE* g_file = nullptr;
uint32_t g_random = 0, g_frame = 0;
double g_after = 30;
PadState g_pad;

uint32_t rd(GuestMemory& m, uint32_t at) { return m.is_committed(at, 4) ? m.read<uint32_t>(at) : 0; }

uint32_t next_random(uint32_t below) {
    g_random ^= g_random << 13;
    g_random ^= g_random >> 17;
    g_random ^= g_random << 5;
    return g_random % below;
}

void put(uint32_t v) { std::fwrite(&v, 4, 1, g_file); }

void block(GuestMemory& m, uint32_t at, uint32_t type, uint32_t bytes) {
    while (bytes && !m.is_committed(at, bytes)) bytes /= 2;
    std::vector<uint8_t> data(bytes);
    for (uint32_t i = 0; i < bytes; ++i) data[i] = m.read<uint8_t>(at + i);
    put(at), put(type), put(bytes);
    std::fwrite(data.data(), 1, data.size(), g_file);
}

// Each choice stays for 6 to 90 frames. The sticks take any angle, often at full deflection.
void random_pad() {
    static int stick = 0, look = 0, button = 0;
    if (--stick <= 0) {
        stick = 6 + int(next_random(85));
        const bool rest = next_random(6) == 0, full = next_random(3) != 0;
        const auto axis = [&] { return uint16_t(rest ? 0x80 : full ? (next_random(2) ? 0xFF : 0) : next_random(256)); };
        g_pad.left_x = axis(), g_pad.left_y = axis();
        if (!rest && next_random(3) == 0) (next_random(2) ? g_pad.left_x : g_pad.left_y) = 0x80;
    }
    if (--look <= 0) {
        look = 20 + int(next_random(120));
        g_pad.right_x = next_random(3) ? 0x80 : uint16_t(next_random(256));
    }
    if (--button <= 0) {
        button = 3 + int(next_random(40));
        // Cross, Square, Circle, Triangle, R1, or nothing
        constexpr uint16_t kButtons[] = {0x40, 0x40, 0x40, 0x80, 0x20, 0x10, 0x08, 0x08, 0, 0, 0, 0};
        g_pad.digital2 = kButtons[next_random(std::size(kButtons))];
        for (int i = 0; i < 12; ++i) g_pad.pressure[i] = 0;
        constexpr int kSlot[] = {9, 8, 11, 10, 4, 5, 6, 7};  // L2, R2, L1, R1, triangle, circle, cross, square
        for (int bit = 0; bit < 8; ++bit)
            if (g_pad.digital2 >> bit & 1) g_pad.pressure[kSlot[bit]] = 255;
    }
    set_pad_state(g_pad, PadSource::Script);
}

}  // namespace

bool player_trace(const std::string& spec) {
    const size_t comma = spec.find(',');
    if (comma != std::string::npos) std::sscanf(spec.c_str() + comma + 1, "%u,%lf", &g_random, &g_after);
    g_file = std::fopen(spec.substr(0, comma).c_str(), "wb");
    if (g_file) std::fwrite("S4PT", 1, 4, g_file);
    return g_file != nullptr;
}

void player_trace_tick(PPUContext&, GuestMemory& m) {
    if (!g_file) return;
    static const auto start = std::chrono::steady_clock::now();
    ++g_frame;
    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < g_after) return;
    const uint32_t game = rd(m, kGame), entity = game ? rd(m, game + kPlayer) : 0;
    put(g_frame), put(rd(m, kFrameTime));
    const uint16_t pad[6]{g_pad.digital1, g_pad.digital2, g_pad.right_x, g_pad.right_y, g_pad.left_x, g_pad.left_y};
    std::fwrite(pad, 2, 6, g_file);
    put(entity);
    if (entity) {
        const uint32_t vector = rd(m, entity + kComponents), list = vector ? rd(m, vector) : 0;
        const uint32_t n = vector ? m.read<uint16_t>(vector + 8) : 0;
        put(1 + n);
        block(m, entity, 0, kEntityBytes);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t component = rd(m, list + i * 4);
            block(m, component, rd(m, component + 0xC), kComponentBytes);
        }
    }
    if (g_random) random_pad();
}

}  // namespace sly4
