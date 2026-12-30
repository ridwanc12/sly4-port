// sceNpTrophy for one game and one player, without the network.
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <mutex>

#include "core/log.h"
#include "kernel/hle.h"
#include "kernel/kernel.h"
#include "kernel/trophies.h"
#include "kernel/vfs.h"

namespace sly4 {
namespace {

uint32_t a32(const PPUContext& c, int n) { return uint32_t(c.gpr[n]); }

constexpr uint32_t kInvalidArgument = 0x80022906, kInvalidId = 0x8002290E, kHidden = 0x80022913, kNoPlatinumByHand = 0x80022914,
                   kAlreadyUnlocked = 0x80022915;
constexpr uint32_t kTheOnlyOne = 1;  // number of the context and of the handle

struct State {
    std::mutex lock;
    TrophySet set;
    std::filesystem::path file;
    std::vector<Trophy> news;
};
State g;

std::string read_file(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

void done(PPUContext& c, GuestMemory&) { c.gpr[3] = CELL_OK; }

// (context*, SceNpCommunicationId*, signature*, options). The id is nine letters and digits, a zero and a number.
void create_context(PPUContext& c, GuestMemory& m) {
    const uint32_t id = a32(c, 4);
    if (!a32(c, 3) || !id) {
        c.gpr[3] = kInvalidArgument;
        return;
    }
    char folder[16];
    std::snprintf(folder, sizeof(folder), "%.9s_%02u", reinterpret_cast<const char*>(m.host(id)), m.read<uint8_t>(id + 10));
    std::filesystem::path trp;
    const std::lock_guard<std::mutex> lock(g.lock);
    if (!vfs().resolve(std::string("/dev_bdvd/PS3_GAME/TROPDIR/") + folder + "/TROPHY.TRP", trp) || !g.set.load(read_file(trp), kSystemLanguage))
        SLY4_WARN("trophies: no list for %s", folder);
    if (vfs().resolve(std::string("/dev_hdd0/home/00000001/trophy/") + folder + ".txt", g.file)) g.set.read_unlocked(read_file(g.file));
    SLY4_INFO("trophies: %zu in %s", g.set.all.size(), folder);
    m.write<uint32_t>(a32(c, 3), kTheOnlyOne);
    c.gpr[3] = CELL_OK;
}

void create_handle(PPUContext& c, GuestMemory& m) {
    if (a32(c, 3)) m.write<uint32_t>(a32(c, 3), kTheOnlyOne);
    c.gpr[3] = a32(c, 3) ? CELL_OK : kInvalidArgument;
}

void required_disk_space(PPUContext& c, GuestMemory& m) {
    if (a32(c, 5)) m.write<uint64_t>(a32(c, 5), 0);
    c.gpr[3] = CELL_OK;
}

// Numbers of all, platinum, gold, silver and bronze.
void write_counts(GuestMemory& m, uint32_t at, bool unlocked_only) {
    uint32_t counts[5] = {};
    for (const Trophy& t : g.set.all)
        if (t.unlocked || !unlocked_only) ++counts[0], ++counts[uint32_t(t.grade)];
    for (uint32_t i = 0; i < 5; ++i) m.write<uint32_t>(at + i * 4, counts[i]);
}

void write_text(GuestMemory& m, uint32_t at, const std::string& s, uint32_t size) {
    std::memset(m.host(at), 0, size);
    std::memcpy(m.host(at), s.data(), std::min<size_t>(s.size(), size - 1));
}

// (context, handle, details*, data*)
void game_info(PPUContext& c, GuestMemory& m) {
    const uint32_t details = a32(c, 5), data = a32(c, 6);
    const std::lock_guard<std::mutex> lock(g.lock);
    if (details) {
        write_counts(m, details, false);
        write_text(m, details + 20, g.set.title, 128);
        write_text(m, details + 148, g.set.detail, 1024);
        m.write<uint32_t>(details + 1172, 0);
    }
    if (data) write_counts(m, data, true);
    c.gpr[3] = CELL_OK;
}

// (context, handle, id, details*, data*)
void trophy_info(PPUContext& c, GuestMemory& m) {
    constexpr uint64_t kSecondsToUnixTime = 62135596800;  // since the year 1
    const uint32_t details = a32(c, 6), data = a32(c, 7);
    const std::lock_guard<std::mutex> lock(g.lock);
    const Trophy* t = g.set.find(int32_t(a32(c, 5)));
    if (!t || (t->hidden && !t->unlocked)) {
        c.gpr[3] = t ? kHidden : kInvalidId;
        return;
    }
    if (details) {
        m.write<uint32_t>(details, uint32_t(t->id));
        m.write<uint32_t>(details + 4, uint32_t(t->grade));
        write_text(m, details + 8, t->name, 128);
        write_text(m, details + 136, t->detail, 1024);
        m.write<uint32_t>(details + 1160, t->hidden ? 0x01000000 : 0);
    }
    if (data) {
        m.write<uint64_t>(data, t->unlocked ? (uint64_t(t->unlocked) + kSecondsToUnixTime) * 1000000 : 0);
        m.write<uint32_t>(data + 8, uint32_t(t->id));
        m.write<uint32_t>(data + 12, t->unlocked ? 0x01000000 : 0);
    }
    c.gpr[3] = CELL_OK;
}

// (context, handle, u32 bits[4], u32* number of trophies)
void unlock_state(PPUContext& c, GuestMemory& m) {
    const std::lock_guard<std::mutex> lock(g.lock);
    uint32_t bits[4] = {};
    for (const Trophy& t : g.set.all)
        if (t.unlocked && t.id >= 0 && t.id < 128) bits[t.id / 32] |= 1u << t.id % 32;
    if (a32(c, 5))
        for (uint32_t i = 0; i < 4; ++i) m.write<uint32_t>(a32(c, 5) + i * 4, bits[i]);
    if (a32(c, 6)) m.write<uint32_t>(a32(c, 6), uint32_t(g.set.all.size()));
    c.gpr[3] = CELL_OK;
}

// (context, handle, id, s32* id of the platinum trophy that came with it, or -1)
void unlock_trophy(PPUContext& c, GuestMemory& m) {
    const std::lock_guard<std::mutex> lock(g.lock);
    if (a32(c, 6)) m.write<uint32_t>(a32(c, 6), 0xFFFFFFFF);
    Trophy* t = g.set.find(int32_t(a32(c, 5)));
    if (!t || t->unlocked || t->grade == TrophyGrade::Platinum) {
        c.gpr[3] = !t ? kInvalidId : t->unlocked ? kAlreadyUnlocked : kNoPlatinumByHand;
        return;
    }
    const Trophy* platinum = g.set.unlock(*t, std::time(nullptr));
    g.news.push_back(*t);
    SLY4_INFO("trophies: %d unlocked", t->id);
    if (platinum) {
        g.news.push_back(*platinum);
        if (a32(c, 6)) m.write<uint32_t>(a32(c, 6), uint32_t(platinum->id));
    }
    std::error_code ec;
    std::filesystem::create_directories(g.file.parent_path(), ec);
    std::ofstream f(g.file, std::ios::binary);
    f << g.set.unlocked_text();
    if (!f.flush()) SLY4_WARN("trophies: cannot write %s", path_to_utf8(g.file).c_str());
    c.gpr[3] = CELL_OK;
}

void game_progress(PPUContext& c, GuestMemory& m) {
    const std::lock_guard<std::mutex> lock(g.lock);
    size_t unlocked = 0;
    for (const Trophy& t : g.set.all) unlocked += t.unlocked != 0;
    if (a32(c, 5)) m.write<uint32_t>(a32(c, 5), g.set.all.empty() ? 0 : uint32_t(unlocked * 100 / g.set.all.size()));
    c.gpr[3] = CELL_OK;
}

}  // namespace

std::vector<Trophy> new_trophies() {
    const std::lock_guard<std::mutex> lock(g.lock);
    return std::exchange(g.news, {});
}

HleModule hle_np_trophy() {
    return {"sceNpTrophy",
            {
                {"sceNpTrophyInit", done},
                {"sceNpTrophyTerm", done},
                {"sceNpTrophyCreateContext", create_context},
                {"sceNpTrophyDestroyContext", done},
                {"sceNpTrophyCreateHandle", create_handle},
                {"sceNpTrophyDestroyHandle", done},
                {"sceNpTrophyAbortHandle", done},
                {"sceNpTrophyRegisterContext", done},
                {"sceNpTrophyGetRequiredDiskSpace", required_disk_space},
                {"sceNpTrophyGetGameInfo", game_info},
                {"sceNpTrophyGetTrophyInfo", trophy_info},
                {"sceNpTrophyGetTrophyUnlockState", unlock_state},
                {"sceNpTrophyUnlockTrophy", unlock_trophy},
                {"sceNpTrophyGetGameProgress", game_progress},
            }};
}

}  // namespace sly4
