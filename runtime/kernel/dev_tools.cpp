#include "kernel/goal_trace.h"
#include "kernel/dev_tools.h"

#include "core/log.h"
#include "core/timeline.h"
#include "kernel/hle.h"
#include "kernel/kernel.h"
#include "kernel/spu_thread.h"
#include "rsx/rsx.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <windows.h>

#include <tlhelp32.h>

namespace sly4 {
namespace {

constexpr GuestAddr kEpisodeManager = 0xF64C20;  // pointer
constexpr GuestAddr kGame = 0xF65CA0;            // pointer
constexpr GuestAddr kFrameTime = 0x11DE098;       // float, seconds: the step of the current frame
constexpr GuestAddr kRefreshesPerFrame = 0x010F0E68;  // 2 in film scenes, which the game runs at 30 fps
constexpr GuestAddr kStartJob = 0x2E0930;        // (manager, job, goal, hub, hideout, 0, 0, 0, 1)
constexpr GuestAddr kTeleportToGoal = 0x2E0498;  // (manager, goal, 1, 0)
constexpr GuestAddr kRestart = 0x489718;         // (game, 0)
constexpr GuestAddr kSmoothing = 0x1163F80;  // bytes: the game wants to smooth edges on the SPUs, it does so now
constexpr GuestAddr kJobFilm = 0x10BBF58;    // the film that a job plays
constexpr uint32_t kFilmType = 0xB226D0;     // first word of a film, +0x114 is set when it is over
constexpr GuestAddr kSafesUsable = 0x010682F0;  // a switch of the game: safes open without the bottles
constexpr GuestAddr kSetTransform = 0xD87CC;    // (object, matrix)
constexpr GuestAddr kFindObject = 0xD6A28;      // (hash of the name)
constexpr GuestAddr kToc = 0xF50800;
constexpr uint32_t kJobSize = 536;
constexpr uint32_t kCoins = 0x70;      // in the save slot
constexpr uint32_t kPlayer = 0x1078;
constexpr uint32_t kGoalName = 0xA00;  // hash of the goal's name

struct Warp {
    std::string job;
    int goal = -1;       // by number
    int percent = -1;    // or by its place among the goals of the level
    uint32_t hash = 0;   // or by the hash of its name
    bool restart = false;  // the scene that runs starts again
    bool hub = false, hideout = false;  // the free world or the hideout of the job's episode
    uint32_t object = 0;  // to the object with this name hash in the level that is loaded
    float distance = 1.9f;  // from that object, in metres
    std::vector<float> position;  // to this position, with an angle around the vertical axis in degrees
    int coins = -1;       // or gives the player this many coins
    double at = -1;
    bool after_place = false;  // at counts from the start of the measurement at the place before
    bool from_title = false;   // as soon as the title screen shows: before it the game keeps the edge smoothing off
};
bool g_title_seen = false;
std::deque<Warp> g_warps;  // in order of time
bool g_log = false;

// --bench AFTER,SECONDS and --timeline AFTER,SECONDS,FILE: AFTER counts from the end of the
// level load that follows the last jump: ten short frames after a long one. "jAFTER" counts
// from the jump itself (only --timeline).
struct Capture {
    double after = -1, seconds = 0;
    bool from_jump = false;
    std::string file;
    bool running = false, done = false;
};
std::atomic<bool> g_measuring{false};
Capture g_bench, g_record;
double g_ready_at = -1, g_jump_at = -1;
bool g_loading_seen = false;
int g_short_frames = 0;
std::vector<float> g_frame_ms;
bool g_listed = false;
int g_job_running = -1;
uint32_t g_level = 0;
std::map<uint32_t, uint8_t> g_goal_states;

double now() {
    static const auto t0 = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

uint32_t rd(GuestMemory& m, uint32_t at) { return m.is_committed(at, 4) ? m.read<uint32_t>(at) : 0; }

std::string text(GuestMemory& m, uint32_t at, uint32_t max = 64) {
    std::string s;
    while (at && s.size() < max && m.is_committed(at, 1)) {
        const char ch = char(m.read<uint8_t>(at++));
        if (ch < 32 || ch > 126) break;
        s += ch;
    }
    return s;
}

// The game calls this function only directly, so it has no descriptor: one is made in the
// free stack below the frame call_guest uses.
uint32_t call(PPUContext& c, GuestMemory& m, GuestAddr fn, std::initializer_list<uint64_t> args) {
    const PPUContext saved = c;
    const uint32_t opd = uint32_t(c.gpr[1]) - 0x140;
    m.write<uint32_t>(opd, fn);
    m.write<uint32_t>(opd + 4, kToc);
    c.gpr[1] = (c.gpr[1] - 0x300) & ~uint64_t(0xF);
    m.write<uint64_t>(uint32_t(c.gpr[1]), saved.gpr[1]);
    int r = 3;
    size_t i = 0;
    for (uint64_t v : args) {
        if (i++ < 8) c.gpr[r++] = v;
        else m.write<uint64_t>(uint32_t(((c.gpr[1] - 0x200) & ~uint64_t(0xF))) + 0x70, v);  // the ninth argument
    }
    call_guest(c, m, opd);
    const uint32_t result = uint32_t(c.gpr[3]);
    c = saved;
    return result;
}

uint32_t save_slot(GuestMemory& m, uint32_t game) { return game + m.read<uint8_t>(game + 0x1070) * 0xFD8; }

void place_player(PPUContext& c, GuestMemory& m, uint32_t player, uint32_t matrix) {
    constexpr uint32_t kPlaced = 0x54;
    call(c, m, kSetTransform, {player, matrix});
    call(c, m, rd(m, rd(m, rd(m, player) + kPlaced)), {player, matrix});
}

// Puts the player in front of an object. Safes are usable then.
bool go_to_object(PPUContext& c, GuestMemory& m, uint32_t game, uint32_t name, float distance) {
    constexpr uint32_t kMatrix = 0x60;
    const uint32_t object = call(c, m, kFindObject, {name}), player = rd(m, game + kPlayer);
    if (!object || !player) return false;
    m.write<uint32_t>(kSafesUsable, 1);
    const uint32_t matrix = uint32_t(c.gpr[1]) - 0x1C0;
    for (uint32_t i = 0; i < 64; i += 4) m.write<uint32_t>(matrix + i, rd(m, object + kMatrix + i));
    for (uint32_t i = 0; i < 12; i += 4)
        m.write<float>(matrix + 0x30 + i, m.read<float>(matrix + 0x30 + i) + distance * m.read<float>(matrix + 0x20 + i));
    place_player(c, m, player, matrix);
    return true;
}

bool go_to_position(PPUContext& c, GuestMemory& m, uint32_t game, const std::vector<float>& to) {
    const uint32_t player = rd(m, game + kPlayer);
    if (!player) return false;
    const float angle = to[3] * 0.0174532925f, s = std::sin(angle), k = std::cos(angle);
    const float matrix[16] = {k, 0, -s, 0, 0, 1, 0, 0, s, 0, k, 0, to[0], to[1], to[2], 0};
    const uint32_t at = uint32_t(c.gpr[1]) - 0x1C0;
    for (uint32_t i = 0; i < 16; ++i) m.write<float>(at + i * 4, matrix[i]);
    place_player(c, m, player, at);
    return true;
}

int find_job(GuestMemory& m, uint32_t jobs, uint32_t count, const std::string& want) {
    char* end = nullptr;
    const long n = std::strtol(want.c_str(), &end, 10);
    if (end && !*end) return n >= 0 && uint32_t(n) < count ? int(n) : -1;
    for (uint32_t i = 0; i < count; ++i)
        if (_stricmp(text(m, jobs + i * kJobSize).c_str(), want.c_str()) == 0) return int(i);
    return -1;
}

// Position, physics state (1 ground, 2 air, 3 climb, 4 crawl) and movement of the player, once a second while they change.
void log_player(GuestMemory& m, uint32_t game, double t) {
    static double next = 0;
    static std::string before;
    if (t < next) return;
    next = t + 1;
    const uint32_t player = rd(m, game + kPlayer);
    if (!player || !m.is_committed(player, 0x1A0)) return;
    const uint32_t physics = rd(m, player + 0x18C), layers = rd(m, player + 8);
    if (!physics || !layers || !m.is_committed(physics, 0x1A4) || !m.is_committed(layers, 4)) return;
    char line[120];
    std::snprintf(line, sizeof(line), "player at %.1f/%.1f/%.1f, state %u, movement %08x", double(m.read<float>(player + 0x90)),
                  double(m.read<float>(player + 0x94)), double(m.read<float>(player + 0x98)), rd(m, physics + 0x1A0) >> 28 & 7, rd(m, layers));
    if (before == line) return;
    before = line;
    SLY4_INFO("dev: %.1f s %s", t, line);
}

// Processor time of each host thread since the last call, in percent of one core. Listing
// the threads takes about 40 ms.
void log_threads() {
    static std::mutex lock;
    std::lock_guard<std::mutex> g(lock);
    static double last = 0;
    const double seconds = std::max(now() - last, 0.001);
    last = now();
    static std::map<DWORD, uint64_t> before;
    std::map<DWORD, uint64_t> now_used;
    std::string line;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 e{};
    e.dwSize = sizeof(e);
    for (BOOL ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e)) {
        if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
        const HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, e.th32ThreadID);
        FILETIME created, exited, kernel_time, user;
        if (h && GetThreadTimes(h, &created, &exited, &kernel_time, &user)) {
            const auto ticks = [](const FILETIME& f) { return uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime; };
            const uint64_t used = now_used[e.th32ThreadID] = ticks(kernel_time) + ticks(user);
            const int percent = int(double(used - before[e.th32ThreadID]) / (seconds * 1e5));
            if (percent >= 5) {
                PWSTR name = nullptr;
                GetThreadDescription(h, &name);
                std::string text;
                for (PWSTR p = name; p && *p; ++p) text += char(*p);
                LocalFree(name);
                line += (text.empty() ? "?" : text) + " " + std::to_string(percent) + "%, ";
            }
        }
        if (h) CloseHandle(h);
    }
    CloseHandle(snap);
    before = std::move(now_used);
    SLY4_INFO("dev: threads: %s", line.c_str());
}
void log_threads_aside() { std::thread(log_threads).detach(); }

std::string frame_stats(std::vector<float> v) {
    if (v.empty()) return "0 frames";
    std::sort(v.begin(), v.end());
    double sum = 0;
    for (float f : v) sum += f;
    const auto at = [&](double p) { return double(v[size_t(p * double(v.size() - 1))]); };
    char line[200];
    std::snprintf(line, sizeof(line), "%zu frames, %.2f fps, median %.2f ms, 90%% %.2f ms, 99%% %.2f ms, worst %.2f ms", v.size(),
                  1000 * double(v.size()) / sum, at(0.5), at(0.9), at(0.99), at(1));
    return line;
}

// Processor time that all other programs used so far, in seconds: a measurement that they spoil
// must be recognisable.
double time_of_others() {
    FILETIME idle, kernel_time, user, created, exited, own_kernel, own_user;
    if (!GetSystemTimes(&idle, &kernel_time, &user) ||
        !GetProcessTimes(GetCurrentProcess(), &created, &exited, &own_kernel, &own_user))
        return 0;
    const auto s = [](const FILETIME& f) { return double(uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime) * 1e-7; };
    return s(kernel_time) - s(idle) + s(user) - s(own_kernel) - s(own_user);  // the kernel time includes the idle time
}

// The frames at each place that --warp jumps to, without the first seconds, in which the jump
// itself loads things. A level load (a frame of more than a second) starts it again.
struct Place {
    std::string name;
    double from = 0;
    int short_frames = -1;  // after a load, until there are enough of them
    std::vector<float> ms;
    uint64_t flips = 0;
    int late = 0, half_rate = 0;
    int loads = 0;         // loading screens, for example after the player is caught
    float worst_play = 0;  // longest frame outside them
    double others = 0;  // time_of_others when it began
    double spus = 0;    // processor time of the SPU threads when it began
} g_place;
constexpr double kPlaceSettles = 3;
std::shared_ptr<PpuThread> g_loading;  // only the main thread of the game uses these two
bool g_loading_new = false;
std::atomic<double> g_place_since{-1};
void place_done() {
    g_place_since = -1;
    if (!g_place.name.empty() && g_place.ms.empty()) SLY4_INFO("place %s: no frames", g_place.name.c_str());
    else if (!g_place.name.empty())
        SLY4_INFO("place %s: %s, %d late, %d at 30 fps by the game, %d loading screens, %.2f ms worst outside them, %" PRIu64 " pictures, SPUs %.2f ms for each frame, other programs used %.1f cores",
                  g_place.name.c_str(), frame_stats(g_place.ms).c_str(), g_place.late, g_place.half_rate, g_place.loads, g_place.worst_play, rsx::flip_count() - g_place.flips,
                  (host_threads_time("SPU") - g_place.spus) / double(g_place.ms.size()),
                  (time_of_others() - g_place.others) / std::max(now() - g_place.from, 0.001));
    g_place = {};
}
// True if a loading screen was on during a part of the last frame.
bool frame_loaded() {
    if (!g_loading) return false;
    std::lock_guard<std::mutex> lk(g_loading->m);
    if (g_loading->done) g_loading.reset();
    return true;
}
void place_frame(double t, float ms, uint32_t refreshes) {
    const bool loaded = frame_loaded(), load_begins = std::exchange(g_loading_new, false);
    if (g_place.name.empty()) return;
    if (ms > 1000) {
        g_place_since = -1;
        g_place.short_frames = 0;
        g_place.ms.clear();
        g_place.late = g_place.half_rate = g_place.loads = 0;
        g_place.worst_play = 0;
    } else if (g_place.short_frames >= 0) {
        g_place.short_frames = ms < 300 ? g_place.short_frames + 1 : 0;
        if (g_place.short_frames < 10) return;
        g_place.short_frames = -1;
        g_place.from = t + kPlaceSettles;
    } else if (t > g_place.from) {
        if (g_place.ms.empty()) {
            g_place.flips = rsx::flip_count() - 1;
            g_place_since = g_place.from = t;
            g_place.others = time_of_others();
            g_place.spus = host_threads_time("SPU");
        }
        g_place.ms.push_back(ms);
        const int n = std::max(1, int(refreshes));
        g_place.half_rate += n > 1;
        g_place.loads += load_begins;
        if (loaded) return;
        g_place.late += ms > n * 1000 / 60.0 + 3.3;
        g_place.worst_play = std::max(g_place.worst_play, ms);
    }
}

void captures(double t, float frame_ms) {
    if (g_bench.after < 0 && g_record.after < 0) return;
    if (g_ready_at < 0 && g_warps.empty() && g_jump_at >= 0) {
        g_loading_seen |= frame_ms > 1000;
        g_short_frames = frame_ms < 300 ? g_short_frames + 1 : 0;
        if (g_short_frames >= 10 && (g_loading_seen || t > g_jump_at + 8)) {
            g_ready_at = t;
            SLY4_INFO("dev: %.1f s ready", t);
        }
    }
    if (!g_warps.empty() || g_jump_at < 0) return;
    const auto due = [&](Capture& k) {  // 1 starts, 2 ends
        const double from = k.from_jump ? g_jump_at : g_ready_at;
        if (k.after < 0 || k.done || from < 0 || t < from + k.after) return 0;
        if (!k.running) return k.running = true, 1;
        if (t < from + k.after + k.seconds) return 0;
        return k.done = true, 2;
    };
    if (g_bench.running && !g_bench.done) g_frame_ms.push_back(frame_ms);
    static uint64_t gpu_from = 0;
    const int b = due(g_bench);
    g_measuring = g_bench.running && !g_bench.done;
    if (b == 2) {
        SLY4_INFO("bench: %s", frame_stats(g_frame_ms).c_str());
        log_threads();
        SLY4_INFO("bench: graphics card %.2f ms per frame", double(rsx::gpu_time_ns() - gpu_from) / 1e6 / double(g_frame_ms.size()));
    } else if (b == 1) {
        log_threads_aside();
        gpu_from = rsx::gpu_time_ns();
    }
    const int r = due(g_record);
    if (r == 1) timeline::start();
    if (r == 2) SLY4_INFO("timeline: %s %s", g_record.file.c_str(), timeline::stop(g_record.file) ? "written" : "FAILED");
    if ((g_bench.after < 0 || g_bench.done) && (g_record.after < 0 || g_record.done)) kernel().request_exit(0);
}

}  // namespace

bool dev_warp(const std::string& spec) {
    for (size_t first = 0; first <= spec.size();) {
        const size_t end = std::min(spec.find(',', first), spec.size());
        const std::string item = spec.substr(first, end - first);
        const size_t at = item.find('@'), colon = item.find(':');
        if (at == std::string::npos) return false;
        Warp w;
        w.job = item.substr(0, std::min(at, colon));
        if (colon < at && item.compare(colon + 1, 2, "h_") == 0) w.hash = uint32_t(std::strtoul(item.c_str() + colon + 3, nullptr, 16));
        else if (colon < at && item.compare(colon + 1, at - colon - 1, "restart") == 0) w.restart = true;
        else if (colon < at && item.compare(colon + 1, at - colon - 1, "hub") == 0) w.hub = true;
        else if (colon < at && item.compare(colon + 1, 3, "at_") == 0) {
            char* rest = nullptr;
            w.object = uint32_t(std::strtoul(item.c_str() + colon + 4, &rest, 16));
            if (*rest == '/') w.distance = std::strtof(rest + 1, nullptr);
        } else if (colon < at && item.compare(colon + 1, 4, "pos_") == 0) {
            w.position.assign(4, 0.0f);
            if (std::sscanf(item.c_str() + colon + 5, "%f/%f/%f/%f", &w.position[0], &w.position[1], &w.position[2], &w.position[3]) < 3) return false;
        }
        else if (colon < at && item.compare(colon + 1, 6, "coins_") == 0) w.coins = std::atoi(item.c_str() + colon + 7);
        else if (colon < at && item.compare(colon + 1, at - colon - 1, "hideout") == 0) w.hideout = true;
        else if (colon < at) (item[at - 1] == '%' ? w.percent : w.goal) = std::atoi(item.c_str() + colon + 1);
        w.after_place = item[at + 1] == '+';
        w.from_title = item.compare(at + 1, std::string::npos, "title") == 0;
        w.at = w.from_title ? 0 : std::strtod(item.c_str() + at + 1, nullptr);
        if (w.at < 0 || (!w.after_place && !g_warps.empty() && w.at < g_warps.back().at)) return false;
        g_warps.push_back(w);
        first = end + 1;
    }
    return !g_warps.empty();
}

uint32_t dev_call(PPUContext& c, GuestMemory& m, uint32_t fn, std::initializer_list<uint64_t> args) { return call(c, m, fn, args); }

bool dev_start_job(PPUContext& c, GuestMemory& m, int job, uint32_t goal) {
    const uint32_t mgr = rd(m, kEpisodeManager), jobs = mgr ? rd(m, mgr + 28) : 0, count = mgr ? rd(m, mgr + 32) : 0;
    if (!jobs || job < 0 || uint32_t(job) >= count) return false;
    call(c, m, kStartJob, {mgr, jobs + uint32_t(job) * kJobSize, goal, 0, 0, 0, 0, 0, 1});
    return true;
}

void dev_go_to_goal(PPUContext& c, GuestMemory& m, uint32_t goal) {
    call(c, m, kTeleportToGoal, {rd(m, kEpisodeManager), goal, 1, 0});
}

bool dev_title_seen() { return g_title_seen; }

bool dev_can_jump(GuestMemory& m) {
    constexpr double kGivesUp = 60;
    static double since = -1;
    const uint32_t game = rd(m, kGame);
    if (!g_title_seen || !game || m.read<uint8_t>(kSmoothing)) {
        since = -1;
        return true;
    }
    const double t = now();
    if (since < 0) since = t;
    const uint32_t scene = rd(m, game + 0x14);
    for (uint32_t at : {uint32_t(kJobFilm), scene, scene + m.read<uint16_t>(game + 6)})
        if (const uint32_t film = rd(m, at); film && rd(m, film) == kFilmType) m.write<uint32_t>(film + 0x114, 1);
    if (t < since + kGivesUp) return false;
    SLY4_WARN("dev: a film did not end, the edge smoothing stays off");
    since = -1;
    return true;
}

void dev_place(const std::string& name, double settles) {
    place_done();
    g_place.name = name;
    g_place.from = now() + settles;
}

void dev_goal_log(bool on) { g_log = on; }

void dev_loading_screen(std::shared_ptr<PpuThread> t) {
    g_loading = std::move(t);
    g_loading_new = true;
}

bool dev_bench(const std::string& spec) {
    return std::sscanf(spec.c_str(), "%lf,%lf", &g_bench.after, &g_bench.seconds) == 2;
}

double dev_place_time() {
    const double since = g_place_since;
    return since < 0 ? -1 : now() - since;
}

bool dev_profile_now() { return g_bench.after < 0 || g_measuring; }

bool dev_timeline(const std::string& spec) {
    int used = 0;
    g_record.from_jump = spec[0] == 'j';
    const char* p = spec.c_str() + (g_record.from_jump ? 1 : 0);
    if (std::sscanf(p, "%lf,%lf,%n", &g_record.after, &g_record.seconds, &used) != 2 || !used) return false;
    g_record.file = p + used;
    return !g_record.file.empty();
}

// Every frame at a place: seconds since its start, the step of the frame, position, physics state and movement of the player, direction and position of the camera.
std::FILE* g_motion = nullptr;
void log_motion(GuestMemory& m, uint32_t game, double t) {
    const uint32_t player = rd(m, game + kPlayer);
    if (g_place_since < 0 || !player || !m.is_committed(player, 0x1A0)) return;
    const uint32_t physics = rd(m, player + 0x18C), layers = rd(m, player + 8);
    if (!physics || !layers || !m.is_committed(physics, 0x1A4)) return;
    std::fprintf(g_motion, "%s,%.5f,%.6f", g_place.name.c_str(), t - g_place_since, double(m.read<float>(kFrameTime)));
    for (const uint32_t at : {0x90u, 0x94u, 0x98u}) std::fprintf(g_motion, ",%.4f", double(m.read<float>(player + at)));
    std::fprintf(g_motion, ",%u,%08x", rd(m, physics + 0x1A0) >> 28 & 7, rd(m, layers));
    constexpr uint32_t kCamera = 0x1281E0;  // pointer to the camera manager, with the matrix of the picture: three directions, then the position
    const uint32_t camera = rd(m, game + kCamera) + 0x60;
    for (const uint32_t at : {0x20u, 0x24u, 0x28u, 0x30u, 0x34u, 0x38u}) std::fprintf(g_motion, ",%.4f", m.is_committed(camera, 0x40) ? double(m.read<float>(camera + at)) : 0.0);
    std::fputc('\n', g_motion);
}

bool dev_motion_log(const std::string& file) { return (g_motion = std::fopen(file.c_str(), "w")) != nullptr; }

// Every frame at a place: chosen words of the memory. "0xA>0x10*3" are three words from the address in 0xA plus 0x10.
struct Probe {
    std::vector<uint32_t> way;
    uint32_t count = 1;
};
std::FILE* g_probe = nullptr;
std::vector<Probe> g_probes;
void log_probes(GuestMemory& m, double t) {
    if (g_place_since < 0) return;
    std::fprintf(g_probe, "%s,%.5f", g_place.name.c_str(), t - g_place_since);
    for (const Probe& p : g_probes) {
        uint32_t at = p.way[0];
        for (size_t i = 1; i < p.way.size(); ++i) at = (m.is_committed(at, 4) ? rd(m, at) : 0) + p.way[i];
        for (uint32_t i = 0; i < p.count; ++i) {
            const uint32_t word = m.is_committed(at + i * 4, 4) ? rd(m, at + i * 4) : 0;
            const float value = std::bit_cast<float>(word);
            const bool decimal = word == 0 || (std::abs(value) > 1e-6f && std::abs(value) < 1e7f);
            decimal ? std::fprintf(g_probe, ",%.5g", double(value)) : std::fprintf(g_probe, ",x%08x", word);
        }
    }
    std::fputc('\n', g_probe);
}

bool dev_probe(const std::string& spec) {  // FILE,WAY[*WORDS],...
    size_t comma = spec.find(',');
    if (comma == std::string::npos) return false;
    const std::string file = spec.substr(0, comma);
    while (comma != std::string::npos) {
        const char* text = spec.c_str() + comma + 1;
        char* end = nullptr;
        Probe p;
        p.way.push_back(uint32_t(std::strtoul(text, &end, 0)));
        while (*end == '>') p.way.push_back(uint32_t(std::strtoul(end + 1, &end, 0)));
        if (*end == '*') p.count = uint32_t(std::strtoul(end + 1, &end, 0));
        if (end == text || (*end != ',' && *end != 0)) return false;
        g_probes.push_back(std::move(p));
        comma = spec.find(',', comma + 1);
    }
    return (g_probe = std::fopen(file.c_str(), "w")) != nullptr;
}

// Game time since the measurement at a place began, or -1. Once for each frame.
std::string g_place_of_clock;
double place_clock(GuestMemory& m) {
    static double time = 0;
    if (g_place_since < 0) return -1;
    if (g_place_of_clock != g_place.name) g_place_of_clock = g_place.name, time = 0;
    return time += double(m.read<float>(kFrameTime));
}

// Ten times in a second of game time, or as often as the option says: each object of the level that moved since its last line.
std::FILE* g_objects = nullptr;
double g_objects_hz = 10;
void log_objects(GuestMemory& m, double time) {
    constexpr uint32_t kObjects = 0x01013B34, kName = 0xA8, kFlags = 0xAC, kInUse = 1u << 18, kPosition = 0x90;
    static std::string place;
    static int sample = 0;
    static std::unordered_map<uint32_t, std::array<float, 3>> last;
    if (place != g_place_of_clock) place = g_place_of_clock, sample = 0, last.clear();
    if (time * g_objects_hz < sample) return;
    sample = int(time * g_objects_hz) + 1;
    const uint32_t list = rd(m, kObjects), count = m.read<uint16_t>(kObjects + 8);
    if (!list || !count || !m.is_committed(list, count * 4)) return;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t object = rd(m, list + i * 4);
        if (!object || !m.is_committed(object, 0xB0) || !(rd(m, object + kFlags) & kInUse)) continue;
        const std::array<float, 3> at{m.read<float>(object + kPosition), m.read<float>(object + kPosition + 4), m.read<float>(object + kPosition + 8)};
        const auto [was, is_new] = last.try_emplace(object, at);
        if (!is_new && std::hypot(at[0] - was->second[0], at[1] - was->second[1], at[2] - was->second[2]) < 0.005f) continue;
        was->second = at;
        std::fprintf(g_objects, "%s,%.4f,%08x,%08x,%.3f,%.3f,%.3f\n", place.c_str(), time, object, rd(m, object + kName), double(at[0]), double(at[1]), double(at[2]));
    }
}

// A picture each time these seconds of game time have passed at a place, with the place and the number in its name.
double g_picture_every = 0;
void ask_for_pictures(double time) {
    static std::string place;
    static int taken = 0;
    if (place != g_place_of_clock) place = g_place_of_clock, taken = 0;
    if (time < (taken + 1) * g_picture_every) return;
    char number[16];
    std::snprintf(number, sizeof(number), "_%03d", ++taken);
    std::string name = place + number;
    for (char& ch : name)
        if (ch == ' ' || ch == ':') ch = '_';
    rsx::ask_for_picture(name);
}

void dev_pictures(double seconds) { g_picture_every = seconds; }
bool dev_object_log(const std::string& spec) {  // FILE[,TIMES]
    const size_t comma = spec.find(',');
    if (comma != std::string::npos) g_objects_hz = std::atof(spec.c_str() + comma + 1);
    return g_objects_hz > 0 && (g_objects = std::fopen(spec.substr(0, comma).c_str(), "w"));
}

void dev_tick(PPUContext& c, GuestMemory& m) {
    if (!g_log && !g_motion && !g_objects && g_picture_every <= 0 && g_warps.empty() && g_bench.after < 0 && g_record.after < 0) return;
    const double t = now();
    static double fps_from = t, worst = 0, last = t, game_time = 0;
    static int frames = 0;
    ++frames;
    timeline::event(timeline::Kind::Frame, uint32_t(frames));
    captures(t, float((t - last) * 1000));
    place_frame(t, float((t - last) * 1000), rd(m, kRefreshesPerFrame));
    worst = std::max(worst, t - last);
    last = t;
    game_time += std::bit_cast<float>(rd(m, kFrameTime));
    if (g_log && t - fps_from >= 5) {
        SLY4_INFO("dev: %.1f s %.1f fps, slowest frame %.0f ms, game clock %.3f x real time", t, frames / (t - fps_from),
                  worst * 1000, game_time / (t - fps_from));
        log_threads_aside();
        if (game_time < 0.9 * (t - fps_from)) spu_profile_reset();  // loading: keep the play that follows
        game_time = 0;
        fps_from = t;
        frames = 0;
        worst = 0;
    }
    const uint32_t mgr = rd(m, kEpisodeManager), game = rd(m, kGame);
    if (!mgr || !game) return;
    const uint32_t jobs = rd(m, mgr + 28), count = rd(m, mgr + 32);
    if (!jobs || !count || count > 500) return;
    if (g_log) log_player(m, game, t);
    if (g_motion) log_motion(m, game, t);
    if (g_probe) log_probes(m, t);
    if (const double time = g_objects || g_picture_every > 0 ? place_clock(m) : -1; time >= 0) {
        if (g_objects) log_objects(m, time);
        if (g_picture_every > 0) ask_for_pictures(time);
    }
    if (g_log && !g_listed) {
        g_listed = true;
        for (uint32_t i = 0; i < count; ++i)
            SLY4_INFO("dev: job %u = %s", i, text(m, jobs + i * kJobSize).c_str());
    }
    const uint32_t cur = rd(m, mgr + 0x28);
    const int job = cur >= jobs && cur < jobs + count * kJobSize ? int((cur - jobs) / kJobSize) : -1;
    if (job != g_job_running) {
        g_job_running = job;
        g_goal_states.clear();
        SLY4_INFO("dev: %.1f s job %d %s", t, job, job >= 0 ? text(m, cur).c_str() : "-");
    }
    if (const uint32_t level = rd(m, game + 0x128114); g_log && level != g_level) {
        g_level = level;
        SLY4_INFO("dev: %.1f s level h_%08x", t, level);
    }
    // The game turns the smoothing on when it starts, off for the films before the title screen, and on again.
    static int smoothing = -1;
    if (const int s = m.read<uint16_t>(kSmoothing); s != smoothing) {
        if (g_log) SLY4_INFO("dev: %.1f s edge smoothing: wanted %d, on %d", t, s >> 8, s & 0xFF);
        if (smoothing == 0 && s) g_title_seen = true;
        smoothing = s;
    }
    const uint32_t list = rd(m, game + 0x10C0);
    const uint32_t n = m.is_committed(game + 0x10C8, 2) ? m.read<uint16_t>(game + 0x10C8) : 0;
    for (uint32_t i = 0; list && i < n && n <= 400; ++i) {
        const uint32_t goal = rd(m, list + i * 4);
        if (!goal || !m.is_committed(goal, 32)) continue;
        const uint8_t state = m.read<uint8_t>(goal + 18);
        auto [it, fresh] = g_goal_states.emplace(i, state);
        if (!fresh && it->second == state) continue;
        // 1 is the state of a goal that has not started: only the count is logged for it.
        if (g_log && (!fresh || state > 1))
            SLY4_INFO("dev: %.1f s goal %u/%u h_%08x state %u", t, i, n, rd(m, goal + kGoalName), state);
        it->second = state;
    }
    if (g_warps.empty()) return;
    static bool due = false;  // the jump waits only for the end of a film
    if (due) {
    } else if (g_warps.front().from_title) {
        constexpr double kGivesUp = 60;
        if (!g_title_seen && t < kGivesUp) return;
    } else if (g_warps.front().after_place) {
        constexpr double kGivesUp = 40;
        if ((g_place_since < 0 || t < g_place_since + g_warps.front().at) && t < g_jump_at + g_warps.front().at + kGivesUp) return;
    } else if (t < g_warps.front().at) {
        return;
    }
    Warp w = g_warps.front();
    place_done();
    if (w.job == "end") return kernel().request_exit(0);
    due = !dev_can_jump(m);
    if (due) return;
    if (!g_title_seen) SLY4_WARN("dev: this jump comes before the title screen, so the game does not smooth edges");
    if (w.percent >= 0) w.goal = int(n) * w.percent / 100;
    if (w.job.empty() && w.goal >= 0) g_place.name = std::to_string(g_job_running) + ":" + std::to_string(w.goal);
    if (w.restart) g_place.name = std::to_string(g_job_running) + ":restart";
    if (!w.job.empty()) g_place.name = w.job + (w.hub ? " hub" : w.hideout ? " hideout" : " start");
    if (w.object) g_place.name = w.job.empty() ? "object" : w.job;
    if (!w.position.empty()) g_place.name = "position";
    if (w.coins >= 0) g_place.name = "coins";
    g_place.from = t + (w.object || w.coins >= 0 || !w.position.empty() ? 0.5 : kPlaceSettles);
    g_ready_at = -1;
    g_jump_at = t;
    g_loading_seen = false;
    g_short_frames = 0;
    g_warps.pop_front();
    if (w.restart) {
        SLY4_INFO("dev: %.1f s restart", t);
        call(c, m, kRestart, {rd(m, kGame), 0});
        return;
    }
    if (w.object) {
        SLY4_INFO("dev: %.1f s to the object h_%08x: %s", t, w.object, go_to_object(c, m, game, w.object, w.distance) ? "called" : "not found");
        return;
    }
    if (!w.position.empty()) {
        SLY4_INFO("dev: %.1f s to the position: %s", t, go_to_position(c, m, game, w.position) ? "called" : "no player");
        return;
    }
    if (w.coins >= 0) {
        const uint32_t purse = save_slot(m, game) + kCoins;
        SLY4_INFO("dev: %.1f s coins %u -> %d", t, rd(m, purse), w.coins);
        m.write<uint32_t>(purse, uint32_t(w.coins));
        return;
    }
    if (w.job.empty()) {  // ":GOAL" acts on the job that runs
        uint32_t goal = 0;
        for (uint32_t i = 0; list && i < n && n <= 400; ++i) {
            const uint32_t g = rd(m, list + i * 4);
            if (w.hash ? rd(m, g + kGoalName) == w.hash : int(i) == w.goal) goal = g;
        }
        goal_trace_jump(goal);
        const uint32_t ok = goal ? call(c, m, kTeleportToGoal, {mgr, goal, 1, 0}) : 0;
        SLY4_INFO("dev: %.1f s teleport to goal %d h_%08x of %u: %s %u", t, w.goal, w.hash, n, goal ? "called" : "not found", ok);
        return;
    }
    const int i = find_job(m, jobs, count, w.job);
    if (i < 0) {
        SLY4_ERROR("dev: no such job: %s", w.job.c_str());
        return;
    }
    if (w.hideout) {  // the film of the episode counts as seen, or it plays first
        const uint32_t episode = rd(m, mgr + 0x14) + m.read<uint8_t>(jobs + uint32_t(i) * kJobSize + 500) * 0x35C;
        const uint32_t seen = save_slot(m, game) + m.read<uint8_t>(episode + 0x336) * 4 + 0x1F0;
        m.write<uint16_t>(seen, m.read<uint16_t>(seen) | 0x80);
    }
    const uint32_t ok = call(c, m, kStartJob, {mgr, jobs + uint32_t(i) * kJobSize, w.hash, w.hub, w.hideout, 0, 0, 0, 1});
    SLY4_INFO("dev: %.1f s start %s %d %s -> %u", t, w.hub ? "free world of job" : w.hideout ? "hideout of job" : "job", i, text(m, jobs + uint32_t(i) * kJobSize).c_str(), ok);
}

}  // namespace sly4
