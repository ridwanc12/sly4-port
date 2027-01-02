#include "kernel/rate_scan.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "core/log.h"
#include "cpu/ppu_hook.h"
#include "kernel/dev_tools.h"

#include <windows.h>

namespace sly4 {
namespace {

constexpr uint32_t kFrameTime = 0x011DE098;             // float, seconds: the step of the current frame
constexpr uint32_t kFirst = 0x010C0000, kLast = 0x50000000, kBlock = 0x10000;  // from the data of the program to the end of its heaps
constexpr uint32_t kCodeFirst = 0x00010000, kCodeLast = 0x00AC0000, kTablesFirst = 0x00AE0000, kTablesLast = 0x00F60000;
constexpr double kBegins = 1.0;  // seconds after the start of the measurement at a place
constexpr int kGroups = 6;
constexpr std::array<int, kGroups> kFrames = {24, 24, 37, 37, 24, 31};
constexpr std::array<int, kGroups> kSlower = {0, 12, 0, 12, 0, 25};  // milliseconds more in each frame

struct Block {
    uint32_t at;
    std::vector<uint8_t> bytes;
};
struct Word {
    uint32_t at;
    std::array<uint32_t, kGroups + 1> value;
};

std::FILE* g_file = nullptr;
std::vector<Block> g_before;
std::vector<Word> g_words;
std::array<double, kGroups> g_time;
std::atomic<int> g_group = -1;  // -1: waits for the next place
int g_frame = 0, g_longer = 1;  // the groups take g_longer times as many frames
bool g_done = false;            // this place is over

// Draws of the random generator, whose state changes with each one, by the code that draws.
constexpr uint32_t kRandomState = 0x01164890;
struct Drawer {
    std::atomic<uintptr_t> code;
    std::array<std::atomic<int>, kGroups> draws;
};
std::array<Drawer, 1024> g_drawers;
bool g_watched = false;

void on_draw(GuestAddr, const void* host_code) {
    const int group = g_group;
    if (group < 0) return;
    const uintptr_t code = reinterpret_cast<uintptr_t>(host_code);
    for (Drawer& d : g_drawers) {
        uintptr_t none = 0;
        if (d.code != code && !d.code.compare_exchange_strong(none, code) && none != code) continue;
        ++d.draws[group];
        return;
    }
}

void begin(GuestMemory& m) {
    g_before.clear();
    for (uint32_t at = kFirst; at < kLast; at += kBlock)
        if (m.is_committed(at, kBlock)) m.copy_from(g_before.emplace_back(Block{at, std::vector<uint8_t>(kBlock)}).bytes.data(), at, kBlock);
}

// After the first group only the words that changed are of interest.
void keep_changed(GuestMemory& m) {
    g_words.clear();
    for (const Block& b : g_before) {
        if (!m.is_committed(b.at, kBlock) || !std::memcmp(b.bytes.data(), m.host(b.at), kBlock)) continue;
        for (uint32_t i = 0; i < kBlock; i += 4) {
            uint32_t was;
            std::memcpy(&was, b.bytes.data() + i, 4);
            was = __builtin_bswap32(was);
            if (const uint32_t is = m.read<uint32_t>(b.at + i); is != was) g_words.push_back({b.at + i, {was, is}});
        }
    }
    g_before.clear();
}

bool is_table(GuestMemory& m, uint32_t at) {
    if (at < kTablesFirst || at >= kTablesLast || at % 4 || !m.is_committed(at, 4)) return false;
    const uint32_t function = m.read<uint32_t>(at);
    if (function < kTablesFirst || function >= kTablesLast || function % 4 || !m.is_committed(function, 4)) return false;
    const uint32_t code = m.read<uint32_t>(function);
    return code >= kCodeFirst && code < kCodeLast && code % 4 == 0;
}

// The object with a function table that the word is probably in, as "table+offset".
std::string owner(GuestMemory& m, uint32_t at) {
    char text[40];
    for (uint32_t back = 0; back < 0x3000; back += 4) {
        if (!m.is_committed(at - back, 4)) break;
        if (const uint32_t table = m.read<uint32_t>(at - back); is_table(m, table)) {
            std::snprintf(text, sizeof text, "%x+%x", table, back);
            return text;
        }
    }
    return "-";
}

// The growth in one frame if it is the same in all groups, else 0. width: how much of the word counts, in bits.
int whole_growth(const Word& w, int shift, int width) {
    const auto part = [&](int i) { return (w.value[i] >> shift) << (32 - width); };
    const auto grown = [&](int i) { return int32_t(part(i + 1) - part(i)) >> (32 - width); };
    const int each = grown(0) / (kFrames[0] * g_longer);
    if (!each || std::abs(each) > 64) return 0;
    for (int i = 0; i < kGroups; ++i)
        if (((grown(i) - each * kFrames[i] * g_longer) << (32 - width)) != 0) return 0;
    return each;
}

double real_growth(const Word& w) {
    std::array<double, kGroups> each;
    for (int i = 0; i < kGroups; ++i) {
        float a, b;
        std::memcpy(&a, &w.value[i], 4), std::memcpy(&b, &w.value[i + 1], 4);
        if (!std::isfinite(a) || !std::isfinite(b) || std::abs(b) > 1e7f || std::abs(b) < 1e-7f) return 0;
        each[i] = (double(b) - double(a)) / (kFrames[i] * g_longer);
        if (std::abs(each[i]) < 1e-6 || std::abs(each[i]) < std::abs(double(b)) * 1e-6) return 0;
        if (std::abs(each[i] - each[0]) > std::abs(each[0]) * 0.02) return 0;
    }
    return each[0];
}

void report(GuestMemory& m) {
    int found = 0;
    const auto line = [&](const Word& w, uint32_t at, const char* type, double each, double value) {
        std::fprintf(g_file, "%.2f %x %s %g %g %s\n", dev_place_time(), at, type, each, value, owner(m, w.at).c_str());
        ++found;
    };
    for (const Word& w : g_words) {
        float real;
        std::memcpy(&real, &w.value[kGroups], 4);
        if (const int each = whole_growth(w, 0, 32)) line(w, w.at, "int", each, int32_t(w.value[kGroups]));
        else if (const double real_each = real_growth(w)) line(w, w.at, "float", real_each, double(real));
        else if (const int high = whole_growth(w, 16, 16)) line(w, w.at, "short", high, w.value[kGroups] >> 16);
        else if (const int low = whole_growth(w, 0, 16)) line(w, w.at + 2, "short", low, w.value[kGroups] & 0xFFFF);
    }
    for (Drawer& d : g_drawers) {
        if (!d.code) break;
        std::fprintf(g_file, "draws %llx", static_cast<unsigned long long>(d.code - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))));
        for (std::atomic<int>& n : d.draws) std::fprintf(g_file, " %d", n.exchange(0));
        std::fputc('\n', g_file);
    }
    std::fprintf(g_file, "place: %zu words changed, %d grow with the frames, seconds of the groups", g_words.size(), found);
    for (const double t : g_time) std::fprintf(g_file, " %.3f", t);
    std::fputc('\n', g_file);
    std::fflush(g_file);
}

// Changes of the speed of bodies, by the code that asks for them. The physics engine has no step for them.
constexpr std::array<uint32_t, 4> kChanges = {0x00922CF0, 0x0092453C, 0x009229A0, 0x00922BFC};  // push, push at a point, set the speed, set the turn
struct Changer {
    uint32_t calls = 0, row = 0, longest = 0, last_frame = 0;
};
std::string g_push_file;
std::mutex g_push_lock;
std::map<std::array<uint32_t, 5>, Changer> g_changers;  // function, code that calls it, its caller and the one before, body
std::array<rt::GenFn, kChanges.size()> g_change{};
std::atomic<uint32_t> g_push_frame = 0;

template <size_t I>
void change(PPUContext& c, GuestMemory& m) {
    {
        // Each frame of the stack begins with the address of the one before, which holds the way back of its function at 16.
        const uint32_t frame_1 = uint32_t(m.read<uint64_t>(uint32_t(c.gpr[1]))), frame_2 = uint32_t(m.read<uint64_t>(frame_1));
        const uint32_t from_1 = uint32_t(m.read<uint64_t>(frame_1 + 16)) - 4, from_2 = uint32_t(m.read<uint64_t>(frame_2 + 16)) - 4;
        std::lock_guard<std::mutex> lk(g_push_lock);
        Changer& one = g_changers[{kChanges[I], uint32_t(c.lr) - 4, from_1, from_2, uint32_t(c.gpr[3])}];
        const uint32_t frame = g_push_frame;
        if (one.calls++ == 0 || frame != one.last_frame) one.row = one.calls > 1 && frame == one.last_frame + 1 ? one.row + 1 : 1;
        one.longest = std::max(one.longest, one.row);
        one.last_frame = frame;
    }
    g_change[I](c, m);
}

void push_log_tick() {
    if (g_push_frame++ == 0) {
        g_change = {rt::replace_function(kChanges[0], change<0>), rt::replace_function(kChanges[1], change<1>), rt::replace_function(kChanges[2], change<2>), rt::replace_function(kChanges[3], change<3>)};
        return;
    }
    if (g_push_frame % 500) return;
    struct Sum {
        uint32_t bodies = 0, calls = 0, longest = 0;
    };
    std::map<std::array<uint32_t, 4>, Sum> sums;
    std::lock_guard<std::mutex> lk(g_push_lock);
    for (const auto& [key, one] : g_changers) {
        Sum& s = sums[{key[0], key[1], key[2], key[3]}];
        ++s.bodies, s.calls += one.calls, s.longest = std::max(s.longest, one.longest);
    }
    if (std::FILE* f = std::fopen(g_push_file.c_str(), "w")) {
        for (const auto& [key, s] : sums) std::fprintf(f, "%x %x %x %x bodies %u calls %u frames in a row %u\n", key[0], key[1], key[2], key[3], s.bodies, s.calls, s.longest);
        std::fclose(f);
    }
}

}  // namespace

bool push_log(const std::string& file) { return !(g_push_file = file).empty(); }

bool rate_scan(const std::string& spec) {
    const size_t comma = spec.find(',');
    if (comma != std::string::npos) g_longer = std::max(1, std::atoi(spec.c_str() + comma + 1));
    return (g_file = std::fopen(spec.substr(0, comma).c_str(), "w")) != nullptr;
}

void rate_scan_tick(GuestMemory& m) {
    if (!g_push_file.empty()) push_log_tick();
    if (!g_file) return;
    const double t = dev_place_time();
    if (t < 0) g_group = -1, g_done = false;
    if (t < kBegins || g_done) return;
    if (g_group < 0) {
        begin(m);
        if (!g_watched) g_watched = watch_writes(kRandomState, 4, on_draw);
        g_group = g_frame = 0;
        g_time = {};
        return;
    }
    g_time[g_group] += double(m.read<float>(kFrameTime));
    if (++g_frame < kFrames[g_group] * g_longer) return std::this_thread::sleep_for(std::chrono::milliseconds(kSlower[g_group]));
    if (g_group == 0) keep_changed(m);
    else
        for (Word& w : g_words) w.value[g_group + 1] = m.is_committed(w.at, 4) ? m.read<uint32_t>(w.at) : 0;
    g_frame = 0;
    if (++g_group < kGroups) return;
    report(m);
    g_group = -1, g_done = true;
}

}  // namespace sly4
