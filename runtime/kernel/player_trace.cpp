#include "kernel/player_trace.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <map>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include "core/log.h"
#include "cpu/ppu_hook.h"
#include "kernel/hle.h"

// File: "S4PC", then records.
// Each record starts with a u32 of its letter.
//   'W' u32 address, u32 bytes, the bytes: memory that is new or has changed since the record before it.
//   'C' u32 function, u8 phase (0 before, 1 after), u8 depth, u16 0, u32 frame, u64 r3 to r10, f64 f1 to f8.
//   'F' u32 frame, u16 pad[6] (digital 1 and 2, right x and y, left x and y): a new frame.
// Numbers are little endian, the bytes of 'W' are as in the PS3's memory.
namespace sly4 {
namespace {

constexpr GuestAddr kGame = 0xF65CA0, kStates = 0xF64780, kStatesEnd = 0xF64940;
constexpr GuestAddr kStatics = 0xF60000, kStaticsEnd = 0x11F0000;
constexpr uint32_t kPlayer = 0x1078, kComponents = 0xF8, kAnimation = 0x190, kChunk = 16;
constexpr size_t kSlots = 96;

FILE* g_file = nullptr;
uint32_t g_random = 0, g_frame = 0, g_player = 0, g_argument = 0;
double g_from = 30, g_to = 1e9;
bool g_on = false;
int g_depth = 0;
PadState g_pad;
std::thread::id g_thread;
// the last two give the contacts of the physics step
constexpr uint32_t kContacts = 0x9D2620, kSurface = 0x9D1BD8;
std::vector<uint32_t> g_functions{0x1305C0, 0x261878, 0x269860, 0x26C920, kContacts, kSurface};
std::set<uint32_t> g_components;
std::map<uint32_t, std::vector<uint8_t>> g_seen;
std::array<rt::GenFn, kSlots> g_original{};
std::array<uint32_t, kSlots> g_address{};

uint32_t rd(GuestMemory& m, uint32_t at) { return at && m.is_committed(at, 4) ? m.read<uint32_t>(at) : 0; }

template <class T>
void put(T v) { std::fwrite(&v, sizeof v, 1, g_file); }

void watch(GuestMemory& m, uint32_t at, uint32_t bytes) {
    if (!at) return;
    while (bytes && !m.is_committed(at, bytes)) bytes /= 2;
    if (!bytes) return;
    const uint8_t* now = m.host(at);
    std::vector<uint8_t>& old = g_seen[at];
    const auto write = [&](uint32_t from, uint32_t to) {
        put(uint32_t('W')), put(at + from), put(to - from);
        std::fwrite(now + from, 1, to - from, g_file);
    };
    if (old.size() != bytes) {
        write(0, bytes);
        old.assign(now, now + bytes);
        return;
    }
    if (!std::memcmp(old.data(), now, bytes)) return;
    for (uint32_t i = 0; i < bytes;) {
        const auto differs = [&](uint32_t k) { return std::memcmp(&old[k], now + k, std::min(kChunk, bytes - k)) != 0; };
        if (!differs(i)) {
            i += kChunk;
            continue;
        }
        uint32_t end = i;
        while (end < bytes && differs(end)) end += kChunk;
        end = std::min(end, bytes);
        write(i, end);
        std::memcpy(&old[i], now + i, end - i);
        i = end;
    }
}

// an animation component: its player, the tracks, and the clip and time of each
void watch_animations(GuestMemory& m, uint32_t player) {
    const uint32_t vector = rd(m, player + 0x5C), list = rd(m, vector), n = vector ? rd(m, vector + 8) >> 16 : 0;
    if (!list || n > 16) return;
    watch(m, player, 0x80);
    watch(m, vector, 16);
    watch(m, list, n * 4);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t track = rd(m, list + i * 4), playing = rd(m, track + 0x20), clip = rd(m, playing + 0x28);
        watch(m, track, 0x40);
        if (!playing) continue;
        watch(m, playing, 0x80);
        watch(m, clip, 0x20);
        watch(m, clip ? rd(m, clip + 0xC) : 0, 0x20);
    }
}

void watch_player(GuestMemory& m) {
    watch(m, g_player, 0x1000);
    for (const uint32_t field : {0xF4u, 0x17Cu, 0x180u, 0x184u, 0x188u}) watch(m, rd(m, g_player + field), 0x300);
    // the states, their times and data, and the definition of the movement
    const uint32_t layers = m.read<uint16_t>(g_player + 4), stride = m.read<uint16_t>(g_player + 6);
    if (layers < 8 && stride < 0x400)
        for (const auto& [field, size] : {std::pair{8u, layers}, {0xCu, layers * 4}, {0x10u, layers * 4}, {0x14u, layers * stride}})
            watch(m, rd(m, g_player + field), size);
    watch(m, rd(m, g_player + 0xD8), 0x620);
    const uint32_t vector = rd(m, g_player + kComponents), list = rd(m, vector);
    const uint32_t n = vector ? m.read<uint16_t>(vector + 8) : 0;
    watch(m, vector, 16);
    watch(m, list, n * 4);
    watch_animations(m, rd(m, rd(m, g_player + kAnimation) + 0x24));
    g_components.clear();
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t component = rd(m, list + i * 4);
        g_components.insert(component);
        watch(m, component, 0x700);
        if (rd(m, component + 0xC) == 3) watch(m, rd(m, component + 0x88), 0x100);  // the running attack
        if (const uint32_t body = rd(m, component + 0x20); rd(m, rd(m, component)) == rd(m, 0xB1C068)) {  // the physics
            g_components.insert(body);
            watch(m, body, 0x40);
            watch(m, rd(m, body + 0x10), 0x280);
        }
    }
}

// Every contact point of the player's rigid body as the physics library keeps it: the entries of its collidable
// {agent, partner}, the contact manager of the agent, its point ids and its points with their properties.
void watch_raw_contacts(GuestMemory& m, uint32_t physics) {
    const uint32_t body = rd(m, rd(m, physics + 0x20) + 0x10);
    if (!body) return;
    const uint32_t entries = rd(m, body + 0x60), n = rd(m, body + 0x64);
    watch(m, body, 0x280);
    watch(m, rd(m, body + 8), 0x400);  // the world with its step and solver settings
    watch(m, 0xF94550, 0x10);          // the speeds at which contacts push out
    if (!entries || n > 256) return;
    watch(m, entries, n * 8);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t agent = rd(m, entries + i * 8), manager = rd(m, agent + 8);
        watch(m, agent, 0x40);
        if (!manager) continue;
        watch(m, manager, 0x80);
        for (const uint32_t collidable : {rd(m, agent + 0x10), rd(m, agent + 0x14)})
            if (collidable) watch(m, collidable + uint32_t(int32_t(int8_t(m.read<uint8_t>(collidable + 0x10)))), 0x240);
        if (rd(m, manager + 8)) continue;
        const uint32_t points = rd(m, manager + 0x3C);
        watch(m, rd(m, manager + 0x20), rd(m, manager + 0x24));
        if (!points) continue;
        const uint32_t most = m.read<uint16_t>(points + 6), size = m.read<uint8_t>(points + 10);
        if (most < 512) watch(m, points, 0x30 + most * (0x20 + size));
    }
}

void mark(PPUContext& c, GuestMemory& m, uint32_t function, int phase) {
    watch_player(m);
    watch(m, uint32_t(c.gpr[4]), 0x40);
    // before and after the physics step
    if ((function == 0x269860 && phase == 1) || (function == 0x26C920 && phase == 0)) watch_raw_contacts(m, g_argument);
    put(uint32_t('C')), put(function), put(uint8_t(phase)), put(uint8_t(g_depth)), put(uint16_t(0)), put(g_frame);
    std::fwrite(&c.gpr[3], 8, 8, g_file);
    std::fwrite(&c.fpr[1], 8, 8, g_file);
}

// {contacts, count}: 0x40 bytes each, the other body at +0x20
void watch_contacts(GuestMemory& m, uint32_t array) {
    watch(m, array, 16);
    const uint32_t list = rd(m, array), n = rd(m, array + 4);
    if (!list || n > 64) return;
    watch(m, list, n * 0x40);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t body = rd(m, list + i * 0x40 + 0x20);
        watch(m, body, 0x240);
        if (const uint32_t count = rd(m, body + 0x80); count && count < 32) watch(m, rd(m, body + 0x7C), count * 16);
    }
}

// The whole memory, for callfn. "S4SN", u32 r1, r2, r13, r3; then for each page: u32 address, u32 kind (0: zeros, 1: 4096 bytes follow).
void save_memory(PPUContext& c, GuestMemory& m, const std::string& path, uint32_t self) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::setvbuf(f, nullptr, _IOFBF, 1 << 22);
    const uint32_t head[] = {0x4E533453, uint32_t(c.gpr[1]), uint32_t(c.gpr[2]), uint32_t(c.gpr[13]), self};
    std::fwrite(head, 4, 5, f);
    static const std::array<uint8_t, 4096> zeros{};
    size_t pages = 0;
    for (uint64_t page = 0; page < GuestMemory::kSize; page += 4096) {
        if (page == 0xC0000000) page = 0xD0000000;   // the video memory
        if (!m.is_committed(GuestAddr(page), 4096)) continue;
        const uint8_t* bytes = m.host(GuestAddr(page));
        const uint32_t record[] = {uint32_t(page), std::memcmp(bytes, zeros.data(), 4096) ? 1u : 0u};
        std::fwrite(record, 4, 2, f);
        if (record[1]) std::fwrite(bytes, 1, 4096, f), ++pages;
    }
    std::fclose(f);
    SLY4_INFO("snapshot: %zu pages in frame %u", pages, g_frame);
}

// SLY4_SNAPSHOT=FILE,FUNCTION,COUNT: the memory after the COUNTth call of one of the recorded functions.
void snapshot(PPUContext& c, GuestMemory& m, uint32_t function, uint32_t self) {
    static const char* wanted = std::getenv("SLY4_SNAPSHOT");
    if (!wanted) return;
    static const std::string spec = wanted;
    static const size_t comma = spec.find(',');
    static uint32_t at = 0, count = 0;
    static const int read = std::sscanf(spec.c_str() + comma + 1, "%x,%u", &at, &count);
    if (read != 2 || function != at || !count || --count) return;
    save_memory(c, m, spec.substr(0, comma), self);
}

template <size_t N>
void call(PPUContext& c, GuestMemory& m) {
    const uint32_t self = uint32_t(c.gpr[3]), event = uint32_t(c.gpr[4]), contacts = uint32_t(c.gpr[5]), surface = uint32_t(c.gpr[6]);
    const bool ours = g_on && std::this_thread::get_id() == g_thread && (self == g_player || g_components.contains(self));
    if (!ours) return g_original[N](c, m);
    g_argument = self;
    mark(c, m, g_address[N], 0);
    ++g_depth;
    g_original[N](c, m);
    --g_depth;
    watch(m, event, 0x40);
    if (g_address[N] == kContacts) watch(m, event, 0x60), watch_contacts(m, contacts);
    if (g_address[N] == kSurface) watch(m, surface, 0x40);
    g_argument = self;
    mark(c, m, g_address[N], 1);
    snapshot(c, m, g_address[N], self);
}

template <size_t... I>
constexpr std::array<rt::GenFn, kSlots> calls(std::index_sequence<I...>) { return {call<I>...}; }
constexpr auto kCalls = calls(std::make_index_sequence<kSlots>());

void hook_all(GuestMemory& m) {
    std::set<uint32_t> all(g_functions.begin(), g_functions.end());
    for (uint32_t at = kStates; at < kStatesEnd; at += 8) all.insert(rd(m, rd(m, at)));
    size_t n = 0;
    for (const uint32_t function : all) {
        if (!function || n == kSlots) continue;
        g_address[n] = function;
        g_original[n] = rt::replace_function(function, kCalls[n]);
        if (g_original[n]) ++n;
        else SLY4_ERROR("player: 0x%x is not in the function table", function);
    }
    SLY4_INFO("player: %zu functions", n);
}

// SLY4_IMPACTS=PREFIX,FUNCTION,EVENT,FIRST,EVERY,COUNT: lists each call of FUNCTION (an impact in the physics step, the event is the
// argument number EVENT) in PREFIX.txt; for the player's body also saves the memory before every EVERYth call from FIRST on, COUNT times.
struct Impacts {
    std::string prefix;
    uint32_t function = 0, event = 0, first = 0, every = 1, count = 0, mine = 0, saved = 0;
    FILE* list = nullptr;
    rt::GenFn original = nullptr;
} g_impacts;

void impact(PPUContext& c, GuestMemory& m) {
    Impacts& i = g_impacts;
    const uint32_t event = uint32_t(c.gpr[i.event]);
    const uint32_t a = rd(m, event + 0xC), b = rd(m, event + 0x10);
    const uint32_t layer_a = rd(m, a + 0x2C) & 31, layer_b = rd(m, b + 0x2C) & 31;
    const bool player = layer_a == 8 || layer_b == 8;
    std::fprintf(i.list, "%u %s %08x:%u.%u %08x:%u.%u time %g speed %g kind %u normal %g %g %g %g\n", g_frame, player ? "P" : "-", a, layer_a,
                 a ? m.read<uint8_t>(a + 0xE8) : 0, b, layer_b, b ? m.read<uint8_t>(b + 0xE8) : 0, m.read<float>(event), m.read<float>(event + 4),
                 m.read<uint8_t>(event + 8), m.read<float>(event + 0x30), m.read<float>(event + 0x34), m.read<float>(event + 0x38), m.read<float>(event + 0x3C));
    if (player && ++i.mine >= i.first && (i.mine - i.first) % i.every == 0 && i.saved < i.count)
        save_memory(c, m, i.prefix + std::to_string(++i.saved) + ".snap", uint32_t(c.gpr[3]));
    std::fflush(i.list);
    i.original(c, m);
}

void hook_impacts() {
    const char* wanted = std::getenv("SLY4_IMPACTS");
    if (!wanted) return;
    Impacts& i = g_impacts;
    const std::string spec = wanted;
    const size_t comma = spec.find(',');
    i.prefix = spec.substr(0, comma);
    if (comma == std::string::npos || std::sscanf(spec.c_str() + comma + 1, "%x,%u,%u,%u,%u", &i.function, &i.event, &i.first, &i.every, &i.count) != 5) return;
    i.list = std::fopen((i.prefix + ".txt").c_str(), "w");
    if (i.list) i.original = rt::replace_function(i.function, impact);
}

uint32_t next_random(uint32_t below) {
    g_random ^= g_random << 13;
    g_random ^= g_random >> 17;
    g_random ^= g_random << 5;
    return g_random % below;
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
        g_pad.digital2 = kButtons[next_random(uint32_t(std::size(kButtons)))];
        constexpr int kSlot[] = {10, 11, 8, 9, 4, 5, 6, 7};  // L2, R2, L1, R1, triangle, circle, cross, square
        for (int i = 0; i < 12; ++i) g_pad.pressure[i] = 0;
        for (int bit = 0; bit < 8; ++bit)
            if (g_pad.digital2 >> bit & 1) g_pad.pressure[kSlot[bit]] = 255;
    }
    set_pad_state(g_pad, PadSource::Script);
}

}  // namespace

bool player_trace(const std::string& spec) {
    const size_t comma = spec.find(',');
    if (comma != std::string::npos) std::sscanf(spec.c_str() + comma + 1, "%u,%lf,%lf", &g_random, &g_from, &g_to);
    g_file = std::fopen(spec.substr(0, comma).c_str(), "wb");
    if (!g_file) return false;
    std::setvbuf(g_file, nullptr, _IOFBF, 1 << 22);
    std::fwrite("S4PC", 1, 4, g_file);
    return true;
}

bool player_calls(const std::string& list) {
    for (size_t at = 0; at < list.size(); at = std::min(list.find(',', at), list.size()) + 1)
        g_functions.push_back(uint32_t(std::stoul(list.substr(at), nullptr, 16)));
    return true;
}

void player_trace_tick(PPUContext&, GuestMemory& m) {
    if (!g_file) return;
    static const auto start = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    ++g_frame;
    if (t < g_from || t > g_to) {
        if (std::exchange(g_on, false)) {
            std::fflush(g_file);
            SLY4_INFO("player: recorded up to frame %u", g_frame);
        }
        return;
    }
    const uint32_t game = rd(m, kGame);
    g_player = game ? rd(m, game + kPlayer) : 0;
    if (!g_player) return;
    if (!std::exchange(g_on, true) && !g_original[0]) hook_all(m), hook_impacts(), g_thread = std::this_thread::get_id();
    put(uint32_t('F')), put(g_frame);
    const uint16_t pad[6]{g_pad.digital1, g_pad.digital2, g_pad.right_x, g_pad.right_y, g_pad.left_x, g_pad.left_y};
    std::fwrite(pad, 2, 6, g_file);
    watch(m, kStatics, kStaticsEnd - kStatics);
    watch(m, game, 0x12A000);
    watch_player(m);
    if (g_random) random_pad();
}

}  // namespace sly4
