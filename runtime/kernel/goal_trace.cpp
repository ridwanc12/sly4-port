#include "kernel/goal_trace.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "core/log.h"
#include "cpu/ppu_hook.h"
#include "kernel/dev_tools.h"
#include "kernel/hle.h"
#include "kernel/kernel.h"

// Lines: FRAME KIND PATH ... with PATH = place in the goal tree, "3.0.1". The first line of a goal names it.
//   N path hash table state flags       a goal of the job
//   E path player w0..w7                an event for a top goal
//   R path player w0..w7                the same for an event that comes while a goal handles another one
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
//   X path                              the walk completes this goal, which is a call of its set-state function
//   D path                              the walk destroys the targets of this goal
namespace sly4 {
namespace {

constexpr GuestAddr kEpisodeManager = 0xF64C20, kGame = 0xF65CA0, kFrameTime = 0x11DE098, kRefreshesPerFrame = 0x10F0E68;
constexpr uint32_t kUpdate = 0x10, kSetState = 0x68, kSetUpdate = 0x326A58, kEachFrame = 6;
constexpr GuestAddr kMarkerStartsJob = 0x2E1E98;  // (manager, marker, job, goal, hub, hideout)
constexpr GuestAddr kSendEvent = 0x482D34, kScoreTypes = 0xF65BF8;  // (game, player, event); 32 hashes
constexpr GuestAddr kTimers = 0x1164AA0;
constexpr uint32_t kScoreTable = 0xB1F168, kGoalSet = 0xB1E410;
constexpr uint32_t kParent = 0xA08, kNext = 0xA04, kFirstPart = 0xA10, kOp = 0xA0C, kNand = 2, kNor = 4;
constexpr uint32_t kDestroy = 0x879F2BDA, kFindEntity = 0xD6A28, kDies = 0x60;  // (name), (entity, 1)
constexpr size_t kSlots = 64;
constexpr uint32_t kJobSize = 536;

std::string g_path;
FILE* g_file = nullptr;
int g_frame = 0, g_told = -1, g_every = 0;
int g_tick = 0, g_new_ticks = 1, g_last_tick = 0;  // ticks of 1/60 s: the same as frames up to 60 fps
int g_updated = -1;  // the frame of the last update of a top goal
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

// The cutscene queue after a call: a cutscene can start and end between two frames.
void queue_after_call(GuestMemory& m) {
    static uint32_t told = 0;
    const uint32_t game = rd(m, kGame), at = game + 0x128214;
    const uint32_t queue = game && m.is_committed(at, 2) ? m.read<uint16_t>(at) : 0;
    if (queue != told) std::fprintf(line('q'), "%u\n", told = queue);
}

struct Hooks {
    std::set<uint32_t> done;
    std::array<rt::GenFn, kSlots> original{};
    size_t used = 0;
};
Hooks g_update, g_set;
int g_starting = 0;  // the state changes that run now

// SLY4_GOAL_STACK=1: the return addresses of the callers of an event (back chain at 0(r1), LR at 16(r1))
void callers(PPUContext& c, GuestMemory& m, const char* path) {
    static const bool wanted = std::getenv("SLY4_GOAL_STACK") != nullptr;
    if (!wanted) return;
    std::fprintf(line('K'), "%s %x", path, uint32_t(c.lr));
    uint32_t sp = rd(m, uint32_t(c.gpr[1]) + 4);
    for (int i = 0; i < 24 && sp; ++i, sp = rd(m, sp + 4)) std::fprintf(g_file, " %x", rd(m, sp + 20));
    std::fprintf(g_file, "\n");
}

template <size_t N>
void update(PPUContext& c, GuestMemory& m) {
    const uint32_t goal = uint32_t(c.gpr[3]), event = uint32_t(c.gpr[5]);
    static int depth = 0;
    bool top = false;
    if (const auto it = g_goals.find(goal); it != g_goals.end() && it->second.path.find('.') == std::string::npos) {
        top = true;
        if (rd(m, event) == kEachFrame) {
            g_updated = g_frame;
            std::fprintf(line('U'), "%s %.6f\n", it->second.path.c_str(), double(std::bit_cast<float>(rd(m, event + 0x18))));
        } else {
            callers(c, m, it->second.path.c_str());
            std::fprintf(line(depth || g_starting ? 'R' : 'E'), "%s %u", it->second.path.c_str(), uint32_t(c.gpr[4]));
            for (uint32_t i = 0; i < 8; ++i) std::fprintf(g_file, " %08x", rd(m, event + i * 4));
            std::fprintf(g_file, "\n");
        }
    }
    depth += top;
    g_update.original[N](c, m);
    depth -= top;
    if (top && !depth) queue_after_call(m);
}

template <size_t N>
void set_state(PPUContext& c, GuestMemory& m) {
    const uint32_t goal = uint32_t(c.gpr[3]), wanted = uint32_t(c.gpr[4]), caller = uint32_t(c.lr);
    const auto it = g_goals.find(goal);
    if (it != g_goals.end()) {
        std::fprintf(line('S'), "%s %u %u %x\n", it->second.path.c_str(), rb(m, goal + 0x12), wanted, caller);
        it->second.state = uint8_t(wanted);
    }
    ++g_starting;
    g_set.original[N](c, m);
    --g_starting;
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
    for (uint32_t child = rd(m, goal + kFirstPart); child && n < 200; child = rd(m, child + kNext))
        look(m, child, path + "." + std::to_string(n++), alive, depth + 1);
}

void timer(PPUContext& c, GuestMemory& m) {
    g_timer(c, m);
    if (!g_goals.empty()) m.write<uint32_t>(kFrameTime, std::bit_cast<uint32_t>(g_step));
}

constexpr uint32_t kButtonScene = 0x3D75A8, kSceneClock = 0x1B4;  // (scene, message)
constexpr uint32_t kRightButtons = 0x0108545C;                    // a switch of the game: button scenes get the right button in time
constexpr int kLongestButtonScene = 60 * 180;
rt::GenFn g_button_scene = nullptr;
int g_button_scene_at = -100;  // the last frame in which the clock of such a scene moved

void button_scene(PPUContext& c, GuestMemory& m) {
    const uint32_t clock = uint32_t(c.gpr[3]) + kSceneClock, before = rd(m, clock);
    g_button_scene(c, m);
    if (rd(m, clock) != before) g_button_scene_at = g_tick;
}

struct Walk {
    int job = -1, last = -1, updates = 90, first_goal = 0, scenes = 0;
    bool started = false;
    int active = -1, busy = 0, completed = 0, reached = -1;
    double since = 0, begun = 0, queued = 0;  // queued: since when the cutscene queue has not changed
    std::map<int, int> failures;
    uint32_t before = 0;  // the job that was there when the next one was started
    bool story = false, parts = false;
    int parts_done = 0;  // of the active goal
    uint32_t tried = 0;  // the part whose targets were destroyed
    int buttons = 0;     // frames of button scenes in the active goal
    uint32_t wanted = 0;  // the job that a marker starts now
};
Walk g_walk;
int g_queue_since = 0;  // the tick of the last change of the cutscene queue
constexpr int kCutsceneFrames = 20, kSceneFrames = 60 * 420;
constexpr double kFilmSeconds = 90;

double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Marks the state of a cutscene's script and of its child scripts as over, so that the queue (FUN_0048b830) ends it.
void end_script(GuestMemory& m, uint32_t script, int depth = 0) {
    if (!script || depth > 8 || !m.is_committed(script, 0x8C)) return;
    if (const uint32_t state = rd(m, script + 4); state && m.is_committed(state, 0x34)) {
        m.write<uint8_t>(state + 0x30, 0);  // loops
        m.write<uint8_t>(state + 0x31, 0);  // holds
        m.write<uint8_t>(state + 0x32, 1);  // its time is over
    }
    const uint32_t list = rd(m, script + 0x70), n = m.read<uint16_t>(script + 0x78);
    for (uint32_t i = 0; list && i < n && n <= 64; ++i) end_script(m, rd(m, list + i * 4), depth + 1);
}

void end_cutscenes(GuestMemory& m, uint32_t game) {
    const uint32_t list = rd(m, game + 0x12820C);
    for (uint32_t i = 0; list && i < g_queue && g_queue <= 16; ++i) {
        const uint32_t entry = rd(m, list + i * 4);
        if (!entry || !m.is_committed(entry, 0x34)) continue;
        m.write<uint32_t>(entry + 0x28, 0);  // the sequence that it waits for
        end_script(m, rd(m, entry + 0x1C));
    }
}

// The jobs of the story in the save that is in use, one digit for each: 1 = open, 2 = done. Empty without a save.
std::string jobs_of_save(GuestMemory& m, uint32_t game, uint32_t jobs) {
    constexpr uint32_t kSlot = 0x1070, kSlotSize = 0xFD8, kJobStates = 0x220, kStoryJobs = 42, kNoSlot = 0xFF;
    const uint32_t slot = rb(m, game + kSlot), at = game + slot * kSlotSize + kJobStates;
    std::string states;
    for (uint32_t i = 0; slot != kNoSlot && i < kStoryJobs; ++i) states += char('0' + std::min<int>(rb(m, at + rb(m, jobs + i * kJobSize + 0x1F6)), 9));
    static std::string told;
    if (states != told) SLY4_INFO("story: %d jobs done, %s", int(std::count(states.begin(), states.end(), '2')), states.c_str());
    return told = states;
}

// The first active goal without parts of its own. The parts of NAND and NOR are ways to fail.
uint32_t active_part(GuestMemory& m, uint32_t goal) {
    if (rb(m, goal + 0x12) != 4) return 0;
    if (rd(m, goal) != kGoalSet) return goal;
    if (const uint32_t op = rd(m, goal + kOp); op == kNand || op == kNor) return 0;
    for (uint32_t part = rd(m, goal + kFirstPart); part; part = rd(m, part + kNext))
        if (const uint32_t found = active_part(m, part)) return found;
    return 0;
}

// Ends the targets of a goal like a fight does, so that they are gone when the next goal begins.
bool destroy_targets(PPUContext& c, GuestMemory& m, uint32_t goal) {
    if (rd(m, goal) != kScoreTable || rd(m, goal + 0xA48) != kDestroy) return false;
    bool any = false;
    const uint32_t first = rd(m, goal + 0xA20), n = rd(m, goal + 0xA28) >> 16;
    for (uint32_t i = 0; first && i < n; ++i) {
        const uint32_t entity = dev_call(c, m, kFindEntity, {rd(m, first + i * 0x30 + 0x10)});
        if (!entity) continue;
        dev_call(c, m, rd(m, rd(m, rd(m, entity) + kDies)), {entity, 1});
        any = true;
    }
    return any;
}

void walk(PPUContext& c, GuestMemory& m, uint32_t game) {
    constexpr double kStuck = 12, kLoading = 60, kAfterJob = 8, kJobEnds = 90;
    constexpr int kMostParts = 40;
    // A level load is one long frame. It counts little, or the walk would jump into a level that is not ready.
    constexpr double kLongestFrame = 0.1;
    static const double start = seconds();
    static double last = start, t = start;
    const double real = seconds();
    t += std::min(real - std::exchange(last, real), kLongestFrame);
    if (g_walk.job < 0) return;
    if (g_walk.started && g_queue && g_tick - g_queue_since > (g_walk.scenes ? kSceneFrames : kCutsceneFrames)) end_cutscenes(m, game);
    const uint32_t manager = rd(m, kEpisodeManager), jobs = rd(m, manager + 28);
    const auto start_job = [&](bool first) {
        if (!g_walk.story) return dev_start_job(c, m, g_walk.job);
        if (first) return true;
        g_walk.wanted = jobs + uint32_t(g_walk.job) * kJobSize;
        dev_call(c, m, kMarkerStartsJob, {manager, 0, g_walk.wanted, 0, 0, 0});
        return true;
    };
    const std::string saved = g_walk.story ? jobs_of_save(m, game, jobs) : "";
    const auto next_job = [&](bool first) {
        if (g_walk.story ? !first && g_queue != 0 : !dev_can_jump(m)) return;
        dev_place("", 0);
        g_walk.started = true;
        if (!first) ++g_walk.job;
        if (g_walk.job > g_walk.last || !start_job(first)) {
            g_walk.job = -1;
            SLY4_INFO("walk: over");
            return kernel().request_exit(0);
        }
        SLY4_INFO("walk: %.1f s job %d", t - start, g_walk.job);
        g_walk.before = g_walk.story ? 0 : g_job;
        g_walk.failures.clear();
        g_walk.queued = t;
        g_walk.active = g_walk.reached = -1, g_walk.busy = g_walk.completed = 0, g_walk.since = g_walk.begun = t;
    };
    if (!g_walk.started) {
        if (g_walk.parts && !g_button_scene) {
            if (!(g_button_scene = rt::replace_function(kButtonScene, button_scene))) SLY4_ERROR("goals: button scenes are not watched");
            m.write<uint8_t>(kRightButtons, 1);
        }
        if (!g_walk.story) {
            if (dev_title_seen()) next_job(true);
        } else if (g_job) {
            g_walk.job = int((g_job - jobs) / kJobSize);
            next_job(true);
        } else if (static double loaded = -1; saved.find_first_of("12") != std::string::npos) {  // a loaded game stands in the hideout or in the free world
            constexpr double kSettles = 25;
            if (loaded < 0 || g_queue) loaded = t;
            if (t - loaded < kSettles) return;
            g_walk.job = int(std::min({saved.find('1'), saved.find('0'), saved.size()})) - 1;
            next_job(false);
        }
        return;
    }
    if (g_walk.wanted) {
        if (g_job != g_walk.wanted && t - g_walk.begun < kLoading) return;
        if (g_job != g_walk.wanted) SLY4_ERROR("story: %.1f s the marker of job %d does nothing", t - start, g_walk.job);
        g_walk.wanted = 0, g_walk.since = t;
    }
    if (g_walk.before && g_job == g_walk.before && t - g_walk.begun < 20) return;
    g_walk.before = 0;
    const uint32_t list = rd(m, game + 0x10C0), n = m.is_committed(game + 0x10C8, 2) ? m.read<uint16_t>(game + 0x10C8) : 0;
    int active = -1, failed = -1, complete = 0;
    for (uint32_t i = 0; list && i < n; ++i) {
        const uint8_t state = rb(m, rd(m, list + i * 4) + 0x12);
        if (state == 4 && active < 0) active = int(i);
        if (state == 6 && failed < 0) failed = int(i);
        complete += state == 5;
    }
    if (active != g_walk.active) {
        if (g_walk.active >= 0)
            SLY4_INFO("walk: goal %d:%d %s after %d updates", g_walk.job, g_walk.active, g_walk.completed ? "completed" : failed == g_walk.active ? "failed" : "ended", g_walk.busy);
        dev_place(active < 0 ? "" : std::to_string(g_walk.job) + ":" + std::to_string(active), 0);
        g_walk.active = active, g_walk.busy = g_walk.completed = g_walk.parts_done = g_walk.buttons = 0, g_walk.since = t;
    }
    if (active >= 0) g_walk.reached = std::max(g_walk.reached, active);
    // Films run at 30 frames per second, but so does some play, and that would never end by itself.
    static double slow = 0;
    slow = !g_queue && rd(m, kRefreshesPerFrame) > 1 ? slow + double(std::bit_cast<float>(rd(m, kFrameTime))) : 0;
    const bool scene = g_walk.scenes && (g_queue || (slow > 0 && slow < kFilmSeconds));
    const bool buttons = g_walk.parts && g_tick - g_button_scene_at < 10 && g_walk.buttons < kLongestButtonScene;
    g_walk.buttons += buttons ? g_new_ticks : 0;
    if (g_updated == g_frame - 1) g_walk.busy += scene || buttons ? 0 : g_new_ticks, g_walk.since = t;
    if (g_walk.scenes && g_queue) g_walk.since = t;
    if (g_walk.first_goal > 0 && active >= 0 && active < g_walk.first_goal && uint32_t(g_walk.first_goal) < n && g_walk.busy >= 60) {
        SLY4_INFO("walk: %.1f s begins at goal %d", t - start, g_walk.first_goal);
        dev_go_to_goal(c, m, rd(m, list + uint32_t(std::exchange(g_walk.first_goal, 0)) * 4));
        return;
    }
    // The fail screen: Cross tries again.
    static int held = 0, wait = 0;
    static uint32_t queue_before = 0;
    const auto push = [&](uint16_t first, uint16_t second, int pause) {
        PadState pad;
        pad.digital1 = first, pad.digital2 = second;
        if (second & 0x40) pad.pressure[6] = 255;
        set_pad_state(pad, PadSource::Script);
        held = 5, wait = pause;
    };
    if (g_queue != queue_before) queue_before = g_queue, g_walk.queued = t;
    static int failed_before = -1;
    if (failed >= 0 && failed != failed_before) ++g_walk.failures[failed];
    failed_before = failed;
    if (held > 0 && (held = std::max(held - g_new_ticks, 0)) == 0) set_pad_state(PadState{}, PadSource::Script);
    static bool shaken = false;
    if (held == 0 && (buttons || shaken)) {
        PadState pad;
        pad.has_motion = buttons;
        pad.gravity[1] = g_tick % 30 < 6 ? 4.5f : 1.0f;  // g
        set_pad_state(pad, PadSource::Script);
        shaken = buttons;
    }
    if (failed >= 0 && active < 0 && (wait -= g_new_ticks) <= 0) {
        push(0, 0x40, 30);
    }
    // A message box holds the game until Cross, a movie until Start.
    static int paused = 0;
    paused = rb(m, game + 0x1F) ? paused + g_new_ticks : 0;
    if (paused > 20 && (wait -= g_new_ticks) <= 0) {
        if (paused > 200 && paused / 40 % 2) push(0x08, 0, 40);
        else push(0, 0x40, 20);
    } else if (g_queue && t - g_walk.queued > 4 && (wait -= g_new_ticks) <= 0) {
        const uint32_t entry = rd(m, rd(m, game + 0x12820C)), script = rd(m, entry + 0x1C);
        SLY4_INFO("walk: %.1f s cutscene stays: game %08x %08x entry %08x script %x flags %08x state %x", t - start, rd(m, game + 0x1C),
                  rd(m, game + 0x20), rd(m, entry + 0x30), script, rd(m, script + 0x88), rd(m, script + 4));
        wait = 60;
    }
    const int updates = g_walk.failures[active] >= 2 ? 5 : g_walk.updates;
    if (n && complete == int(n)) {
        if (t - g_walk.since < (g_walk.story ? kJobEnds : 1)) return;
        if (g_walk.story) SLY4_ERROR("story: %.1f s job %d does not end by itself", t - start, g_walk.job);
        return next_job(false);
    }
    if (active >= 0 && g_walk.busy >= updates && !g_walk.completed && !g_queue) {
        const uint32_t goal = rd(m, list + uint32_t(active) * 4), part = g_walk.parts && g_walk.parts_done < kMostParts ? active_part(m, goal) : 0;
        if (part && part != goal) {
            const bool destroys = part != std::exchange(g_walk.tried, part) && destroy_targets(c, m, part);
            std::fprintf(line(destroys ? 'D' : 'X'), "%s\n", g_goals[part].path.c_str());
            if (!destroys) dev_call(c, m, rd(m, rd(m, rd(m, part) + kSetState)), {part, 5, 0});
            ++g_walk.parts_done, g_walk.busy = 0;
            return;
        }
        std::fprintf(line('X'), "%d\n", active);
        dev_call(c, m, rd(m, rd(m, rd(m, goal) + kSetState)), {goal, 5, 0});
        g_walk.completed = 1;
        return;
    }
    const double limit = scene ? kLoading : n ? kStuck : g_job ? kLoading : kAfterJob;
    const bool stays = g_walk.completed && g_walk.busy >= g_walk.updates * 3;
    if (t - g_walk.since < limit && !stays) return;
    const uint32_t to = uint32_t(g_walk.reached + 1);
    if (!n || to >= n) return next_job(false);
    const uint32_t goal = rd(m, list + to * 4);
    SLY4_INFO("walk: %.1f s job %d jumps to goal %u of %u", t - start, g_walk.job, to, n);
    goal_trace_jump(goal);
    g_walk.reached = int(to), g_walk.since = t, g_walk.busy = g_walk.completed = 0;
    // The jump does not work from the fail screen, or while an earlier jump waits.
    const uint32_t name = rd(m, goal + 0xA00);
    if (name && (failed >= 0 || active < 0)) dev_start_job(c, m, g_walk.job, name);
    else dev_go_to_goal(c, m, goal);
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
        for (uint32_t up = rd(m, goal + kParent); up; up = rd(m, up + kParent)) active &= rb(m, up + 0x12) == 4;
        if (active) open.push_back(goal);
    }
    if (open.empty()) return;
    std::sort(open.begin(), open.end(), [](uint32_t a, uint32_t b) { return g_goals[a].path < g_goals[b].path; });
    // An event that makes the job fail is seldom.
    const auto fails = [&](uint32_t goal) {
        for (uint32_t up = rd(m, goal + kParent); up; up = rd(m, up + kParent))
            if (rd(m, up) == kGoalSet && rd(m, up + kOp) == kNor) return true;
        return false;
    };
    if (g_walk.started && next_random(40)) std::erase_if(open, fails);
    if (open.empty()) return;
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

bool goal_walk(const std::string& spec) {
    const size_t comma = spec.find(',');
    if (comma == std::string::npos) return false;
    std::sscanf(spec.c_str(), "%d:%d", &g_walk.job, &g_walk.first_goal);
    int story = 0, parts = 0;
    const bool ok = std::sscanf(spec.c_str() + comma + 1, "%d,%d,%d,%d,%d", &g_walk.last, &g_walk.updates, &g_walk.scenes, &story, &parts) >= 1;
    g_walk.story = story, g_walk.parts = parts;
    return ok;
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
    if (vblank_hz() > 60) g_new_ticks = std::min(int(g_time * 60) - std::exchange(g_last_tick, int(g_time * 60)), 6);
    g_tick += g_new_ticks;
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
    if (queue != g_queue) std::fprintf(line('Q'), "%u\n", g_queue = queue), g_queue_since = g_tick;
    const uint32_t list = rd(m, game + 0x10C0), n = m.is_committed(game + 0x10C8, 2) ? m.read<uint16_t>(game + 0x10C8) : 0;
    std::set<uint32_t> alive;
    for (uint32_t i = 0; list && i < n && n <= 400; ++i) look(m, rd(m, list + i * 4), std::to_string(i), alive, 0);
    std::erase_if(g_goals, [&](const auto& g) { return !alive.contains(g.first); });
    if (g_every > 0 && g_frame % g_every == 0) send_event(c, m, game);
    walk(c, m, game);
    std::fflush(g_file);
}

}  // namespace sly4
