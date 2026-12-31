#include "kernel/game_fixes.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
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
constexpr uint32_t kVoiceStart = 0x432AB4;     // (line)
constexpr uint32_t kVoiceUpdate = 0x432E08;    // (line), seconds in f1
constexpr uint32_t kVoiceSpeaker = 0xD8;       // the character that speaks, 0 for a voice without a body
constexpr uint32_t kDeleteCharacter = 0x121E24;  // (character)
constexpr uint32_t kParent = 0x150;
constexpr uint32_t kChildren = 0x154;          // a list of kChildSize bytes for each child
constexpr uint32_t kChildSize = 0xF0, kChildObject = 0xC0;
constexpr uint32_t kPictureMatrix = 0x50BA00;  // (animation), returns a matrix in memory that all threads share
constexpr uint32_t kSafeUpdate = 0x1E79A8;     // (safe), seconds in f1
constexpr uint32_t kDeleteTimer = 0x3403F0;    // (timer)
constexpr uint32_t kScreenManager = 0xF64C20, kRunningTimer = 0x50;
constexpr uint32_t kSafeValues = 0xD8, kDialEasing = 0x180, kDialSpeed = 0x1DC;
rt::GenFn g_strike_effect = nullptr, g_voice_start = nullptr, g_voice_update = nullptr, g_delete_character = nullptr, g_picture_matrix = nullptr,
          g_safe_update = nullptr, g_delete_timer = nullptr;

struct Speaker {
    uint32_t object, type;
};
std::unordered_map<uint32_t, Speaker> g_speakers;  // by voice line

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

void voice_start(PPUContext& c, GuestMemory& m) {
    const uint32_t line = uint32_t(c.gpr[3]);
    g_voice_start(c, m);
    const uint32_t object = rd(m, line + kVoiceSpeaker);
    if (g_speakers.size() >= 64) std::erase_if(g_speakers, [&](const auto& s) { return rd(m, s.first + kVoiceSpeaker) != s.second.object; });
    g_speakers[line] = {object, rd(m, object)};
}

// A voice line keeps the address of its speaker when a new job in the same level replaces the character. The first word of a freed object is not its type any more.
void voice_update(PPUContext& c, GuestMemory& m) {
    const uint32_t line = uint32_t(c.gpr[3]), object = rd(m, line + kVoiceSpeaker);
    const auto known = g_speakers.find(line);
    if (object && known != g_speakers.end() && known->second.object == object && rd(m, object) != known->second.type) {
        SLY4_INFO("fix: the speaker 0x%08X of a voice line is gone", object);
        m.write<uint32_t>(line + kVoiceSpeaker, 0);
    }
    g_voice_update(c, m);
}

// The game takes all objects out of the world first and frees them after that. An object that joins a character between the two steps would keep a freed parent.
void delete_character(PPUContext& c, GuestMemory& m) {
    const uint32_t character = uint32_t(c.gpr[3]), list = rd(m, character + kChildren);
    const uint32_t count = list ? m.read<uint16_t>(list + 8) : 0, first = list ? rd(m, list) : 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t child = rd(m, first + i * kChildSize + kChildObject);
        if (!child || rd(m, child + kParent) != character) continue;
        SLY4_INFO("fix: the object 0x%08X was still on a character that is freed", child);
        m.write<uint32_t>(child + kParent, 0);
    }
    g_delete_character(c, m);
}

// The main thread and the render thread both call this. One would read the matrix of the other and take a picture far behind the end of a list.
// Each gets a copy below its stack, where it stays until the next call. All callers read it before that.
void picture_matrix(PPUContext& c, GuestMemory& m) {
    constexpr uint32_t kSize = 0x40, kBelowStack = 0x100;
    static std::mutex one_at_a_time;
    const std::lock_guard<std::mutex> lock(one_at_a_time);
    g_picture_matrix(c, m);
    const uint32_t copy = (uint32_t(c.gpr[1]) - kBelowStack) & ~15u;
    std::memcpy(m.host(copy), m.host(uint32_t(c.gpr[3])), kSize);
    c.gpr[3] = copy;
}

// The dials of a safe turn by the same angle in each frame. Here the angle is the one of 60 frames per second at any frame rate.
void safe_update(PPUContext& c, GuestMemory& m) {
    const uint32_t values = rd(m, uint32_t(c.gpr[3]) + kSafeValues);
    const double frames = std::clamp(c.f(1) * 60, 0.0, 4.0);
    if (!values) return g_safe_update(c, m);
    float easing[3];
    const float speed = m.read<float>(values + kDialSpeed);
    for (uint32_t i = 0; i < 3; ++i) {
        easing[i] = m.read<float>(values + kDialEasing + i * 4);
        m.write<float>(values + kDialEasing + i * 4, float(1 - std::pow(1 - std::clamp(double(easing[i]), 0.0, 1.0), frames)));
    }
    m.write<float>(values + kDialSpeed, float(speed * frames));
    g_safe_update(c, m);
    for (uint32_t i = 0; i < 3; ++i) m.write<float>(values + kDialEasing + i * 4, easing[i]);
    m.write<float>(values + kDialSpeed, speed);
}

// The game keeps the address of the running timer when a level ends before the timer does, and adds the next bonus time to freed memory.
void delete_timer(PPUContext& c, GuestMemory& m) {
    const uint32_t timer = uint32_t(c.gpr[3]), running = rd(m, kScreenManager) + kRunningTimer;
    if (timer && rd(m, running) == timer) {
        SLY4_INFO("fix: the timer 0x%08X still ran when it was freed", timer);
        m.write<uint32_t>(running, 0);
    }
    g_delete_timer(c, m);
}

rt::GenFn replace(uint32_t function, rt::GenFn with) {
    const rt::GenFn original = rt::replace_function(function, with);
    if (!original) SLY4_ERROR("fix: 0x%x is not in the function table", function);
    return original;
}

}  // namespace

void install_game_fixes() {
    g_strike_effect = replace(kStrikeEffect, strike_effect);
    g_voice_start = replace(kVoiceStart, voice_start);
    g_voice_update = replace(kVoiceUpdate, voice_update);
    g_delete_character = replace(kDeleteCharacter, delete_character);
    g_safe_update = replace(kSafeUpdate, safe_update);
    g_delete_timer = replace(kDeleteTimer, delete_timer);
    if (!rt::has_direct_call(kPictureMatrix)) SLY4_WARN("fix: the game code was translated by an older version, run tools/setup.sh again");
    g_picture_matrix = replace(kPictureMatrix, picture_matrix);
}

}  // namespace sly4
