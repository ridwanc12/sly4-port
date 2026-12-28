#include "kernel/game_fixes.h"

#include <vector>

#include "core/log.h"
#include "cpu/ppu_hook.h"
#include "kernel/dev_tools.h"

namespace sly4 {
namespace {

constexpr uint32_t kStrikeEffect = 0x84584;    // (event, script)
constexpr uint32_t kFindObject = 0x4BB860;     // (script, name, 0)
constexpr uint32_t kScripts = 0x10C2894;       // the loaded scripts: a tree of packages with a tree of scripts each
constexpr uint32_t kWeapon = 0x2235C33;
rt::GenFn g_strike_effect = nullptr;

uint32_t rd(GuestMemory& m, uint32_t at) { return m.is_committed(at, 4) ? m.read<uint32_t>(at) : 0; }

template <class F>
bool any_value(GuestMemory& m, uint32_t root, F&& test) {
    std::vector<uint32_t> open{root};
    while (!open.empty()) {
        const uint32_t node = open.back();
        open.pop_back();
        if (!node) continue;
        if (test(rd(m, node + 8))) return true;
        open.push_back(rd(m, node + 12));
        open.push_back(rd(m, node + 16));
    }
    return false;
}

bool is_loaded(GuestMemory& m, uint32_t script) {
    return any_value(m, rd(m, rd(m, kScripts)), [&](uint32_t package) {
        return any_value(m, rd(m, rd(m, package + 16)), [&](uint32_t s) { return s == script; });
    });
}

// A weapon keeps the address of its effect script when a new goal unloads that script, and the next strike would use freed memory.
void strike_effect(PPUContext& c, GuestMemory& m) {
    const uint32_t event = uint32_t(c.gpr[3]);
    const uint32_t object = dev_call(c, m, kFindObject, {c.gpr[4], rd(m, event + 0x20), 0});
    const uint32_t weapon = object && rd(m, object + 0x114) == kWeapon ? rd(m, object + 0x118) : 0;
    if (const uint32_t script = weapon ? rd(m, weapon + 0x168) : 0; script && !is_loaded(m, script)) {
        SLY4_INFO("fix: the effect script 0x%08X of a weapon is not loaded any more", script);
        m.write<uint32_t>(weapon + 0x168, 0);
    }
    g_strike_effect(c, m);
}

}  // namespace

void install_game_fixes() {
    g_strike_effect = rt::replace_function(kStrikeEffect, strike_effect);
    if (!g_strike_effect) SLY4_ERROR("fix: 0x%x is not in the function table", kStrikeEffect);
}

}  // namespace sly4
