#include "kernel/goal_trace.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "core/log.h"
#include "cpu/ppu_hook.h"
#include "kernel/dev_tools.h"

// Lines: FRAME KIND PATH ... with PATH = place in the goal tree, "3.0.1". The first line of a goal names it.
//   N path hash table state flags       a goal of the job
//   E path player w0..w7                an event for a top goal
//   U path seconds                      its update of each frame
//   S path old new caller               its set-state function
//   s path old new                      a state that changed by another way
//   C path count                        completions so far
//   L path list word                    a script list: next script and done bit
//   V path value                        the value of a score goal
//   Q count                             cutscenes in the queue
//   T seconds                           game time, with each frame that has other lines
//   W path                              a jump of --warp to that goal
//   J job level                         another job or level
namespace sly4 {
namespace {

constexpr GuestAddr kEpisodeManager = 0xF64C20, kGame = 0xF65CA0, kFrameTime = 0x11DE098;
constexpr uint32_t kUpdate = 0x10, kSetState = 0x68, kSetUpdate = 0x326A58, kEachFrame = 6;
constexpr GuestAddr kSendEvent = 0x482D34, kScoreTypes = 0xF65BF8;  // (game, player, event); 32 hashes
constexpr GuestAddr kTimers = 0x1164AA0;
constexpr uint32_t kScoreTable = 0xB1F168;
constexpr size_t kSlots = 64;

std::string g_path;
FILE* g_file = nullptr;
int g_frame = 0, g_told = -1, g_every = 0;
uint32_t g_random = 0x2545F491;
float g_step = 0;
rt::GenFn g_timer = nullptr;
double g_time = 0;
uint32_t g_job = 0, g_level = 0, g_queue = 0;

struct Seen {
    std::string path;
    uint32_t hash = 0;
    uint8_t state = 0, count = 0;
    float value = 0;
    std::array<uint32_t, 5> lists{};
};
std::map<uint32_t, Seen> g_goals;

uint32_t rd(GuestMemory& m, uint32_t at) { return m.is_committed(at, 4) ? m.read<uint32_t>(at) : 0; }
uint8_t rb(GuestMemory& m, uint32_t at) { return m.is_committed(at, 1) ? m.read<uint8_t>(at) : 0; }

FILE* line(char kind) {
    if (g_told != g_frame) {
        g_told = g_frame;
        std::fprintf(g_file, "%d T %.4f\n", g_frame, g_time);
    }
    std::fprintf(g_file, "%d %c ", g_frame, kind);
    return g_file;
}

struct Hooks {
    std::set<uint32_t> done;
    std::array<rt::GenFn, kSlots> original{};
    size_t used = 0;
};
Hooks g_update, g_set;

template <size_t N>
void update(PPUContext& c, GuestMemory& m) {
    const uint32_t goal = uint32_t(c.gpr[3]), event = uint32_t(c.gpr[5]);
    if (const auto it = g_goals.find(goal); it != g_goals.end() && it->second.path.find('.') == std::string::npos) {
        if (rd(m, event) == kEachFrame) {
            std::fprintf(line('U'), "%s %.6f\n", it->second.path.c_str(), double(std::bit_cast<float>(rd(m, kFrameTime))));
        } else {
            std::fprintf(line('E'), "%s %u", it->second.path.c_str(), uint32_t(c.gpr[4]));
            for (uint32_t i = 0; i < 8; ++i) std::fprintf(g_file, " %08x", rd(m, event + i * 4));
            std::fprintf(g_file, "\n");
        }
    }
    g_update.original[N](c, m);
}

template <size_t N>
void set_state(PPUContext& c, GuestMemory& m) {
    const uint32_t goal = uint32_t(c.gpr[3]), wanted = uint32_t(c.gpr[4]), caller = uint32_t(c.lr);
    const auto it = g_goals.find(goal);
    if (it != g_goals.end()) {
        std::fprintf(line('S'), "%s %u %u %x\n", it->second.path.c_str(), rb(m, goal + 0x12), wanted, caller);
        it->second.state = uint8_t(wanted);
    }
    g_set.original[N](c, m);
}

template <size_t... I>
constexpr std::array<rt::GenFn, kSlots> updates(std::index_sequence<I...>) { return {update<I>...}; }
template <size_t... I>
constexpr std::array<rt::GenFn, kSlots> set_states(std::index_sequence<I...>) { return {set_state<I>...}; }
constexpr auto kUpdates = updates(std::make_index_sequence<kSlots>());
constexpr auto kSetStates = set_states(std::make_index_sequence<kSlots>());

void hook(Hooks& h, const std::array<rt::GenFn, kSlots>& with, uint32_t fn) {
    if (!fn || h.used == kSlots || !h.done.insert(fn).second) return;
    if (const rt::GenFn original = rt::replace_function(fn, with[h.used])) h.original[h.used++] = original;
    else SLY4_ERROR("goals: 0x%x is not in the function table", fn);
}

void look(GuestMemory& m, uint32_t goal, const std::string& path, std::set<uint32_t>& alive, int depth) {
    if (!goal || !m.is_committed(goal, 0xA20) || depth > 12) return;
    alive.insert(goal);
    const uint32_t table = rd(m, goal), update_fn = rd(m, rd(m, table + kUpdate));
    hook(g_update, kUpdates, update_fn);
    hook(g_set, kSetStates, rd(m, rd(m, table + kSetState)));
    Seen now{path, rd(m, goal + 0xA00), rb(m, goal + 0x12), rb(m, goal + 0x11), table == kScoreTable ? std::bit_cast<float>(rd(m, goal + 0xA64)) : 0};
    for (uint32_t i = 0; i < 5; ++i) now.lists[i] = rd(m, goal + 0x8B8 + i * 8 + 4);
    const char* p = path.c_str();
    auto [it, fresh] = g_goals.try_emplace(goal, now);
    if (fresh || it->second.hash != now.hash || it->second.path != path) {
        std::fprintf(line('N'), "%s %08x %x %u %x\n", p, now.hash, table, now.state, rd(m, goal + 0x14));
        for (uint32_t i = 0; i < 5; ++i)
            if (now.lists[i]) std::fprintf(line('L'), "%s %u %08x\n", p, i, now.lists[i]);
        if (now.count) std::fprintf(line('C'), "%s %u\n", p, now.count);
        if (now.value != 0) std::fprintf(line('V'), "%s %g\n", p, double(now.value));
    } else {
        const Seen& old = it->second;
        if (old.state != now.state) std::fprintf(line('s'), "%s %u %u\n", p, old.state, now.state);
        if (old.count != now.count) std::fprintf(line('C'), "%s %u\n", p, now.count);
        if (old.value != now.value) std::fprintf(line('V'), "%s %g\n", p, double(now.value));
        for (uint32_t i = 0; i < 5; ++i)
            if (old.lists[i] != now.lists[i]) std::fprintf(line('L'), "%s %u %08x\n", p, i, now.lists[i]);
    }
    it->second = now;
    if (update_fn != kSetUpdate) return;
    int n = 0;
    for (uint32_t child = rd(m, goal + 0xA10); child && n < 200; child = rd(m, child + 0xA04))
        look(m, child, path + "." + std::to_string(n++), alive, depth + 1);
}

void timer(PPUContext& c, GuestMemory& m) {
    g_timer(c, m);
    if (!g_goals.empty()) m.write<uint32_t>(kFrameTime, std::bit_cast<uint32_t>(g_step));
}

uint32_t next_random(uint32_t below) {
    g_random ^= g_random << 13;
    g_random ^= g_random >> 17;
    g_random ^= g_random << 5;
    return below ? g_random % below : 0;
}

uint32_t rh(GuestMemory& m, uint32_t at) { return m.is_committed(at, 2) ? m.read<uint16_t>(at) : 0; }

// The numbers 7 to 10 and 26 need an entity in the record, so they are not sent.
void send_event(PPUContext& c, GuestMemory& m, uint32_t game) {
    std::vector<uint32_t> open;
    for (const auto& [goal, seen] : g_goals) {
        if (seen.state != 4 || rd(m, goal) != kScoreTable) continue;
        bool active = true;
        for (uint32_t up = rd(m, goal + 0xA08); up; up = rd(m, up + 0xA08)) active &= rb(m, up + 0x12) == 4;
        if (active) open.push_back(goal);
    }
    if (open.empty()) return;
    std::sort(open.begin(), open.end(), [](uint32_t a, uint32_t b) { return g_goals[a].path < g_goals[b].path; });
    const uint32_t goal = open[next_random(uint32_t(open.size()))], wrong = next_random(10);
    uint32_t number = 0, event[8]{};
    while (number < 32 && rd(m, kScoreTypes + number * 4) != rd(m, goal + 0xA48)) ++number;
    if (wrong == 0) number = 1 + next_random(31);
    if (!number || number > 31 || (number >= 7 && number <= 10) || number == 26) return;
    event[0] = number;
    const uint32_t types = rh(m, goal + 0xA3C), entities = rh(m, goal + 0xA28);
    const uint32_t pick = next_random(types + entities);
    if (types && pick < types) event[2] = rd(m, rd(m, goal + 0xA34) + pick * 8);
    if (entities && pick >= types) {
        const uint32_t entry = rd(m, goal + 0xA20) + (pick - types) * 0x30;
        event[3] = rd(m, entry + 0x10);
        event[4] = rd(m, entry + 0x14);
        event[6] = number == 23 ? rd(m, entry + 0x18) : 0;
    }
    if (number == 28) event[6] = rd(m, goal + 0xA4C);
    if (wrong == 1) (event[2] ? event[2] : event[3]) ^= 0x5A5A5A5A;
    const uint32_t at = uint32_t(c.gpr[1]) - 0x1C0;  // free stack, above the frame of the call
    for (uint32_t i = 0; i < 8; ++i) m.write<uint32_t>(at + i * 4, event[i]);
    dev_call(c, m, kSendEvent, {game, 0, at});
}

}  // namespace

void goal_events(int frames, float step) {
    g_every = frames;
    g_step = step;
}

void goal_trace(const std::string& file) { g_path = file; }

void goal_trace_jump(uint32_t goal) {
    if (const auto it = g_goals.find(goal); g_file && it != g_goals.end()) std::fprintf(line('W'), "%s\n", it->second.path.c_str());
}

void goal_trace_tick(PPUContext& c, GuestMemory& m) {
    if (g_path.empty()) return;
    if (!g_file && !(g_file = std::fopen(g_path.c_str(), "w"))) {
        SLY4_ERROR("goals: cannot write %s", g_path.c_str());
        g_path.clear();
        return;
    }
    if (const uint32_t timers = rd(m, kTimers); g_step > 0 && !g_timer && timers)
        for (uint32_t node = rd(m, timers + 4); node && !g_timer; node = rd(m, node))
            g_timer = rt::replace_function(rd(m, rd(m, rd(m, node + 0x10) + 0x10)), timer);
    ++g_frame;
    g_time += std::bit_cast<float>(rd(m, kFrameTime));
    const uint32_t manager = rd(m, kEpisodeManager), game = rd(m, kGame);
    if (!manager || !game) return;
    const uint32_t job = rd(m, manager + 0x28), level = rd(m, game + 0x128114);
    if (job != g_job || level != g_level) {
        g_job = job;
        g_level = level;
        g_goals.clear();  // a new goal can have the address of an old one
        std::fprintf(line('J'), "%x %08x\n", job, level);
    }
    const uint32_t queue = m.is_committed(game + 0x128214, 2) ? m.read<uint16_t>(game + 0x128214) : 0;
    if (queue != g_queue) std::fprintf(line('Q'), "%u\n", g_queue = queue);
    const uint32_t list = rd(m, game + 0x10C0), n = m.is_committed(game + 0x10C8, 2) ? m.read<uint16_t>(game + 0x10C8) : 0;
    std::set<uint32_t> alive;
    for (uint32_t i = 0; list && i < n && n <= 400; ++i) look(m, rd(m, list + i * 4), std::to_string(i), alive, 0);
    std::erase_if(g_goals, [&](const auto& g) { return !alive.contains(g.first); });
    if (g_every > 0 && g_frame % g_every == 0) send_event(c, m, game);
    std::fflush(g_file);
}

}  // namespace sly4
