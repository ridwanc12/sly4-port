#include "kernel/boss_trace.h"

#include <bit>
#include <cstdio>
#include <iterator>

#include "core/log.h"
#include "cpu/ppu_hook.h"
#include "kernel/boss_bot.h"
#include "kernel/hle.h"
#include "kernel/kernel.h"

namespace sly4 {
namespace {

constexpr GuestAddr kSetup = 0x4A5A8, kFrame = 0x4CCF8, kProjectile = 0xEC5B8;
constexpr GuestAddr kGame = 0xF65CA0, kTimers = 0x1164AA0, kFrameTime = 0x11DE098;

BossTraceOptions g_options;
FILE* g_file = nullptr;
bool g_installed = false, g_fight = false;
double g_time = 0;
rt::GenFn g_setup = nullptr, g_frame = nullptr, g_timer = nullptr, g_projectile = nullptr, g_lose = nullptr;
int g_ticks = 0, g_setup_tick = 0;
BossBot g_bot;
float g_ball = -1;  // metres to the nearest fireball that flies to the player, below 0: none

uint32_t rd(GuestMemory& m, uint32_t at) { return m.is_committed(at, 4) ? m.read<uint32_t>(at) : 0; }
float rf(GuestMemory& m, uint32_t at) { return std::bit_cast<float>(rd(m, at)); }
uint32_t rb(GuestMemory& m, uint32_t at) { return m.is_committed(at, 1) ? m.read<uint8_t>(at) : 0; }

void timer(PPUContext& c, GuestMemory& m) {
    g_timer(c, m);
    ++g_ticks;
    if (g_fight && g_options.step > 0) m.write<uint32_t>(kFrameTime, std::bit_cast<uint32_t>(g_options.step));
}

// Virtual functions +0x14C to +0x15C of the player are its hit handlers: (entity, damage record).
constexpr uint32_t kHitSlots[] = {0x14C, 0x150, 0x154, 0x158, 0x15C};
rt::GenFn g_hit[std::size(kHitSlots)]{};

template <size_t N>
void hit(PPUContext& c, GuestMemory& m) {
    const uint32_t entity = uint32_t(c.gpr[3]), record = uint32_t(c.gpr[4]);
    std::fprintf(g_file, "! %.4f hit %x lr %x health %.2f words", g_time, kHitSlots[N], uint32_t(c.lr), rf(m, entity + 0x15C));
    for (uint32_t i = 0; i < 26; ++i) std::fprintf(g_file, " %08x", rd(m, record + i * 4));
    std::fprintf(g_file, "\n");
    g_hit[N](c, m);
}
constexpr rt::GenFn kHitHooks[] = {hit<0>, hit<1>, hit<2>, hit<3>, hit<4>};

// The update of one projectile: (seconds, projectile).
void projectile(PPUContext& c, GuestMemory& m) {
    const uint32_t p = uint32_t(c.gpr[3]);
    g_projectile(c, m);
    if (!g_fight) return;
    const uint32_t player = rd(m, rd(m, kGame) + 0x1078);
    float distance = 0, closing = 0;
    for (uint32_t i = 0; i < 12; i += 4) {
        const float way = rf(m, player + 0x90 + i) + (i == 4 ? 0.9f : 0.0f) - rf(m, p + 0x90 + i);
        distance += way * way;
        closing += way * rf(m, p + 0x80 + i);
    }
    distance = std::sqrt(distance);
    if (rd(m, p + 0x190) == 2 && closing > 0 && (g_ball < 0 || distance < g_ball)) g_ball = distance;
    std::fprintf(g_file, "! %.4f projectile %x state %d reason %d at %.3f %.3f %.3f dir %.4f %.4f %.4f\n", g_time, p, int(rd(m, p + 0x190)),
                 int(rd(m, p + 0x254)), rf(m, p + 0x90), rf(m, p + 0x94), rf(m, p + 0x98), rf(m, p + 0x80), rf(m, p + 0x84), rf(m, p + 0x88));
}

// Virtual function +0x160 of the player takes health away. The return addresses of the callers follow.
void lose(PPUContext& c, GuestMemory& m) {
    const uint32_t entity = uint32_t(c.gpr[3]);
    const float before = rf(m, entity + 0x15C);
    std::fprintf(g_file, "! %.4f lose %.2f from %x", g_time, c.f(1), uint32_t(c.lr));
    uint32_t sp = uint32_t(c.gpr[1]);
    for (int i = 0; i < 9 && sp; ++i) {
        sp = rd(m, sp + 4);
        std::fprintf(g_file, " %x", rd(m, sp + 0x14));
    }
    g_lose(c, m);
    std::fprintf(g_file, " health %.2f -> %.2f\n", before, rf(m, entity + 0x15C));
}

BossBotPad play(GuestMemory& m, uint32_t boss, uint32_t player, float dt) {
    BossBotView v;
    const uint32_t body = rd(m, boss + 0x3C), camera = rd(m, rd(m, kGame) + 0x1281E0);
    v.dt = dt;
    for (uint32_t i = 0; i < 3; ++i) v.player[i] = rf(m, player + 0x90 + i * 4), v.boss[i] = rf(m, body + 0x90 + i * 4);
    float x = rf(m, camera + 0x80), z = rf(m, camera + 0x88);
    if (x * (v.player[0] - rf(m, camera + 0x90)) + z * (v.player[2] - rf(m, camera + 0x98)) < 0) x = -x, z = -z;
    const float length = std::hypot(x, z);
    if (length > 0) v.camera[0] = x / length, v.camera[1] = z / length;
    v.state = int(rd(m, boss + 4));
    v.swords = rb(m, boss + 0x6F9) || rb(m, boss + 0x6FA);
    v.armour = rd(m, player + 0xBC) & 0x20;
    v.control = !(rd(m, body + 0xAC) >> 5 & 3) && rf(m, player + 0x15C) > 0;
    v.ball = g_ball;
    g_ball = -1;
    const BossBotPad pad = g_bot.step(v);
    PadState s;
    s.left_x = uint16_t(std::clamp(128 + pad.x * 127, 0.0f, 255.0f));
    s.left_y = uint16_t(std::clamp(128 - pad.y * 127, 0.0f, 255.0f));
    s.digital2 = uint16_t((pad.l2 ? 0x01 : 0) | (pad.cross ? 0x40 : 0) | (pad.square ? 0x80 : 0));
    if (pad.cross) s.pressure[6] = 255;
    if (pad.square) s.pressure[7] = 255;
    if (pad.l2) s.pressure[10] = 255;
    set_pad_state(s, PadSource::Script);
    return pad;
}

void setup(PPUContext& c, GuestMemory& m) {
    g_setup(c, m);
    g_fight = true;
    g_time = 0;
    g_setup_tick = g_ticks;
    SLY4_INFO("boss: setup");
    std::fprintf(g_file, "# t,dt,state,traverse,pattern,hits,slot,stage,clip,health,bx,by,bz,fx,fz,px,py,pz,phealth,rings,swords,cells,flags,cine,armour,pad\n");
}

void frame(PPUContext& c, GuestMemory& m) {
    const uint32_t boss = uint32_t(c.gpr[3]);
    const double dt = c.f(1);
    g_frame(c, m);
    if (g_time == 0) std::fprintf(g_file, "! first frame %d ticks after the setup\n", g_ticks - g_setup_tick);
    g_time += dt;
    const uint32_t body = rd(m, boss + 0x3C), player = rd(m, rd(m, kGame) + 0x1078);
    for (size_t i = 0; i < std::size(kHitSlots); ++i)
        if (!g_hit[i] && player) g_hit[i] = rt::replace_function(rd(m, rd(m, rd(m, player) + kHitSlots[i])), kHitHooks[i]);
    if (!g_lose && player) g_lose = rt::replace_function(rd(m, rd(m, rd(m, player) + 0x160)), lose);
    std::fprintf(g_file, "%.4f,%.4f,%d,%d,%d,%d,%d,%08x,%08x,%.2f", g_time, dt, int(rd(m, boss + 4)), int(rd(m, boss + 0x6DC)),
                 int(rd(m, boss + 0x6E0)), int(rd(m, boss + 0x6E4)), int(rd(m, boss + 0x704)), rd(m, boss + 0x708), rd(m, boss + 0x20),
                 rf(m, body + 0x15C));
    std::fprintf(g_file, ",%.3f,%.3f,%.3f,%.4f,%.4f", rf(m, body + 0x90), rf(m, body + 0x94), rf(m, body + 0x98), rf(m, body + 0x80), rf(m, body + 0x88));
    std::fprintf(g_file, ",%.3f,%.3f,%.3f,%.2f,", rf(m, player + 0x90), rf(m, player + 0x94), rf(m, player + 0x98), rf(m, player + 0x15C));
    for (uint32_t i = 0, r = boss + 0x420; i < 5; ++i, r += 8)
        if (rb(m, r)) std::fprintf(g_file, "%s%.3f ", rb(m, r + 1) ? "L" : "S", rf(m, r + 4));
    std::fprintf(g_file, ",%u%u,", rb(m, boss + 0x6F9), rb(m, boss + 0x6FA));
    for (uint32_t i = 0, r = boss + 0x450; i < 20; ++i, r += 0x20)
        if (rf(m, r) > 0) std::fprintf(g_file, "%u:%.3f:%.2f:%.2f ", i, rf(m, r), rf(m, r + 0x10), rf(m, r + 0x18));
    const BossBotPad pad = g_options.bot && player ? play(m, boss, player, float(dt)) : BossBotPad{};
    std::fprintf(g_file, ",%u%u%u,%u", rb(m, boss + 0x70C), rb(m, boss + 0x70D), rb(m, boss + 0x70E), rd(m, body + 0xAC) >> 5 & 3);
    std::fprintf(g_file, ",%d,%.2f:%.2f:%s%s%s\n", player && (rd(m, player + 0xBC) & 0x20) ? 1 : 0, pad.x, pad.y, pad.l2 ? "L" : "", pad.cross ? "X" : "", pad.square ? "S" : "");
    std::fflush(g_file);
    if (g_options.refill && player && rf(m, player + 0x15C) > 0) m.write<uint32_t>(player + 0x15C, rd(m, player + 0x158));
    if (g_options.end > 0 && g_time >= g_options.end) kernel().request_exit(0);
}

}  // namespace

void boss_trace(const BossTraceOptions& options) { g_options = options; }

void boss_trace_tick(PPUContext&, GuestMemory& m) {
    if (g_options.file.empty() || g_installed) return;
    const uint32_t timers = rd(m, kTimers);
    if (!timers) return;
    g_installed = true;
    g_file = std::fopen(g_options.file.c_str(), "w");
    if (!g_file) {
        SLY4_ERROR("boss: cannot write %s", g_options.file.c_str());
        return;
    }
    g_setup = rt::replace_function(kSetup, setup);
    g_frame = rt::replace_function(kFrame, frame);
    g_projectile = rt::replace_function(kProjectile, projectile);
    for (uint32_t node = rd(m, timers + 4); node; node = rd(m, node)) {
        const uint32_t object = node + 0x10, fn = rd(m, rd(m, rd(m, object) + 0x10));
        SLY4_INFO("boss: timer 0x%x runs 0x%x", object, fn);
        if (!g_timer) g_timer = rt::replace_function(fn, timer);
    }
}

}  // namespace sly4
