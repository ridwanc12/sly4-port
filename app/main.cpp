// sly4.exe: native PC port of Sly Cooper: Thieves in Time (BCES01284).
// Loads the decrypted EBOOT into the PS3 address space and, when the build includes the
// recompiled game code (generated/ppu), starts the game's main thread beside the window.
//
//   sly4.exe --game <PS3_GAME>       loads <PS3_GAME>\USRDIR\EBOOT.elf
//   sly4.exe --eboot <EBOOT.elf>     loads that file
//   sly4.exe ... --no-window         no window: runs the game until it exits (or --seconds)
//   sly4.exe ... --no-run            loads only, does not start the game
//   sly4.exe ... --seconds N         stops the game after N seconds and prints the summary
//   sly4.exe ... --trace             logs every library call and syscall, not just the first
//   sly4.exe ... --firmware <dir>    decrypted firmware modules run as they are (libsre.prx: SPURS)
//   sly4.exe ... --ring N            prints the last N calls (kept in memory) with the summary
//   sly4.exe ... --spu-cache f.bin   records the SPU blocks run in the interpreter (for sly4_recomp spu-emit)
//   sly4.exe ... --spu-native on|off|check[,EVERY[,DIR]]|capture,DIR   SPU loops written for the host (cpu/spu_native.h)
//   sly4.exe ... --freeze-dump dir   with --no-window: ends the run when no picture came for 30 s, and writes the memory there
//   sly4.exe ... --cores N           uses the first N logical processors only (threads interrupt each other: finds races)
//   sly4.exe ... --smoothing gpu|spu|off   who smooths the edges when the game asks for it (kernel/edge_smoothing.h)
//   sly4.exe ... --spu-interp        runs every SPU instruction in the interpreter, even when compiled
//   sly4.exe ... --dump-spu-ls dir   writes each running SPU's local store and registers there at the end
//   sly4.exe ... --spu-ls-watch 0xLSA  logs each SPU block after which that local store word changed (debugging)
//   sly4.exe ... --rsx-timeline      logs the RSX's long waits and flips with absolute times
//   sly4.exe ... --thread-timeline NAME  logs the calls of PPU thread NAME with absolute times
//   sly4.exe ... --call-times        time spent inside each HLE call and syscall, per thread
//   sly4.exe ... --fs-reads          logs every file read with its position and size
//   sly4.exe ... --spu-profile       samples the SPUs' PCs and prints the hottest with the summary
//   sly4.exe ... --ppu-profile NAME[,NAME...]  samples where these threads run (read it with tools/play/prof.py)
//   sly4.exe ... --verify-zlib       checks every block the SPU EDGE zlib task inflates (with --firmware)
//   sly4.exe ... --rsx-capture N,f.txt[,K]  writes the RSX commands of frame N (counted in flips), or of K frames from N
//                                    (one file each: f.N.txt, f.N+1.txt...)
//   sly4.exe ... --render            with --no-window: renders anyway (Vulkan without a window)
//   sly4.exe ... --press start@30,cross@34,lup@60:3  presses controller buttons at those seconds
//                                    (":3" holds for 3 s; lup/ldown/lleft/lright: left stick, rup...: right stick)
//   sly4.exe ... --no-audio          no sound output (the game's audio clock keeps running)
//   sly4.exe ... --dump-audio f.wav  also writes the mixed sound (48 kHz stereo float) to a WAV
//
// In the window the controller is the first gamepad plugged in, and the keyboard (see
// app/pad_input.h); F1 opens the settings.
//   sly4.exe ... --watch 0xADDR       logs every change of the 128-byte guest line at ADDR (debugging)
//   sly4.exe ... --watch-line 0xADDR[,0xADDR...]  logs every atomic/DMA write to those lines, with who and what (debugging)
//   sly4.exe ... --watch-write 0xADDR[,size[,AFTER]]  logs the first 200 writes (plain stores too) to those bytes, from AFTER seconds on (p5 = 5 s after a place began). 0xA>0x10: the address is the word at 0xA plus 0x10. Logs thread, LR, host code (debugging)
//   sly4.exe ... --dump-frames dir[,N[,F]]  writes every Nth displayed frame (default 60) as PNG, from flip F on. "sS" for N: every S seconds of game time at a place
//   sly4.exe ... --data <dir>        where /dev_hdd0 and /dev_hdd1 live (default %LOCALAPPDATA%\sly4-port)
//   sly4.exe ... --dump-imports f.csv  writes module,nid,name,slot of every import
//   sly4.exe ... --dump-mem addr,size,f.bin  writes that guest memory to a file when the game stops
//   sly4.exe --nid-names <file>      NID name candidates (default tools\data\ps3_nid_candidates.txt)
//   sly4.exe --frames 300            presents 300 frames and exits (exit code 0 = ok)
//   sly4.exe --validation            enables VK_LAYER_KHRONOS_validation when installed
//   sly4.exe ... --basic-depth       uses depth in the way that most cards of AMD need (tests)
//   sly4.exe ... --scale 1.5         draws at 1920x1080 (0.5 to 4 times the size of the PS3)
//   sly4.exe ... --fullscreen, --windowed   instead of the choice in settings.ini (settings.h)
//   sly4.exe --no-vsync              MAILBOX/IMMEDIATE present mode when available
//   sly4.exe ... --vblank HZ         display frequency that the game sees (the speed limit, normally 60)
//   sly4.exe ... --warp PLACES       jumps to jobs and goals (kernel/dev_tools.h), --bench AFTER,SECONDS measures there
//   sly4.exe ... --timeline AFTER,SECONDS,FILE   what each thread does (core/timeline.h, tools/play/timeline.py)
//   sly4.exe ... --goal-walk FIRST[:GOAL],LAST[,UPDATES[,SCENES[,STORY[,PARTS]]]] with --goal-trace FILE   goes through the goals of jobs (kernel/goal_trace.h)
//   sly4.exe ... --cover FILE        which blocks of the game's code ran (build option SLY4_GEN_COVER, tools/play/cover.py)
//   sly4.exe ... --goal-log, --goal-events, --player-trace, --player-calls, --boss-trace, --motion-log FILE, --object-log FILE, --rate-scan FILE, --push-log FILE, --probe FILE,0xADDR,...   records for the tests in tools/play
#ifdef _WIN32
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00  // SetProcessInformation
#endif
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "cpu/coverage.h"
#include "cpu/guest_atomic.h"
#include "cpu/ppu_rt.h"
#include "cpu/spu_blocks.h"
#include "cpu/spu_native.h"
#include "gpu/button_pictures.h"
#include "gpu/rsx_vk.h"
#include "gpu/vulkan_context.h"
#include "kernel/boss_trace.h"
#include "kernel/edge_smoothing.h"
#include "kernel/frame_rate.h"
#include "kernel/rate_scan.h"
#include "kernel/game_fixes.h"
#include "kernel/goal_trace.h"
#include "kernel/player_trace.h"
#include "kernel/dev_tools.h"
#include "kernel/hle.h"
#include "kernel/kernel.h"
#include "kernel/message_dialog.h"
#include "kernel/save_list.h"
#include "kernel/spu_thread.h"
#include "kernel/trophies.h"
#include "kernel/vfs.h"
#include "loader/elf_loader.h"
#include "loader/image_report.h"
#include "loader/nid.h"
#include "pad_input.h"
#include "menu.h"
#include "settings.h"
#include "memory/guest_memory.h"
#include "rsx/rsx.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "core/host_sleep.h"
#include "core/log.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifdef SLY4_HAS_GEN
namespace sly4::gen {
void register_functions();           // generated/ppu/table.cpp
void register_firmware_functions();  // gen_firmware.cpp (one call per generated/fw_*)
void register_spu_code();             // gen_firmware.cpp (generated/spu, when present)
}
#endif

#ifdef SLY4_PROFILE_RECORD
extern "C" int __llvm_profile_write_file(void);  // of the compiler's library, see tools/tune.sh
#endif

namespace {

constexpr const char* kTitle = "Sly Cooper: Thieves in Time";
constexpr const char* kDefaultNidNames = "tools/data/ps3_nid_candidates.txt";

struct Args {
    long frames = 0;  // 0 = until the window is closed
    long seconds = 0;  // 0 = no limit for the game
    long ring = 0;     // last calls printed with the summary
    std::string dump_mem;  // "addr,size,file[;...]" written at the end
    std::string cover;        // --cover: file for the blocks that ran
    std::string rsx_capture;  // "frame,file"
    std::string watch;        // guest address of a 128-byte line whose changes are logged
    std::string ppu_profile;  // PPU thread name sampled by --ppu-profile
    std::string press;        // --press: scripted controller buttons
    std::string thread_timeline;  // --thread-timeline NAME
    std::string watch_line;   // guest addresses (comma-separated) of 128-byte lines whose every write is logged
    std::string watch_write;  // --watch-write addr[,size[,after]]
    std::string spu_ls_watch;  // --spu-ls-watch lsa
    std::string dump_spu_ls;   // --dump-spu-ls dir
    std::string freeze_dir;    // --freeze-dump dir
    std::string game_dir, eboot, nid_names, dump_imports, data_dir, firmware_dir, spu_cache;
    bool window = true, run = true, trace = false, spu_interp = false, spu_profile = false, verify_zlib = false, call_times = false;
    bool render = false;      // render without a window (Vulkan headless)
    bool basic_depth = false;
    double scale = 0;         // size of the picture, in PS3 pictures (0: from the settings, 1 without a window)
    int fullscreen = -1;      // -1: from the settings
    std::string dump_frames;  // "dir[,every]": PNG of every Nth flip
    bool audio = true;        // sound output (--no-audio)
    std::string dump_audio;   // --dump-audio: the mixed output as a WAV
    sly4::VulkanOptions vulkan;
};

bool parse_args(int argc, char** argv, Args& out) {
    for (int i = 1; i < argc; ++i) {
        auto value = [&](std::string& dst) {
            if (i + 1 >= argc) return false;
            dst = argv[++i];
            return true;
        };
        bool ok = true;
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            out.frames = std::strtol(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--game") == 0) {
            ok = value(out.game_dir);
        } else if (std::strcmp(argv[i], "--eboot") == 0) {
            ok = value(out.eboot);
        } else if (std::strcmp(argv[i], "--nid-names") == 0) {
            ok = value(out.nid_names);
        } else if (std::strcmp(argv[i], "--dump-imports") == 0) {
            ok = value(out.dump_imports);
        } else if (std::strcmp(argv[i], "--dump-mem") == 0) {
            ok = value(out.dump_mem);
        } else if (std::strcmp(argv[i], "--cover") == 0) {
            ok = value(out.cover);
        } else if (std::strcmp(argv[i], "--rsx-capture") == 0) {
            ok = value(out.rsx_capture);
        } else if (std::strcmp(argv[i], "--watch") == 0) {
            ok = value(out.watch);
        } else if (std::strcmp(argv[i], "--watch-write") == 0) {
            ok = value(out.watch_write);
        } else if (std::strcmp(argv[i], "--watch-line") == 0) {
            ok = value(out.watch_line);
        } else if (std::strcmp(argv[i], "--warp") == 0) {
            std::string spec;
            ok = value(spec) && sly4::dev_warp(spec);
        } else if (std::strcmp(argv[i], "--boss-trace") == 0) {  // FILE,STEP,REFILL (0 or 1),END[,BOT (0 or 1)]
            std::string spec;
            ok = value(spec);
            const size_t comma = spec.find(',');
            sly4::BossTraceOptions o;
            int refill = 0, bot = 0;
            if (ok && (ok = comma != std::string::npos && std::sscanf(spec.c_str() + comma, ",%f,%d,%f,%d", &o.step, &refill, &o.end, &bot) >= 3)) {
                o.file = spec.substr(0, comma);
                o.refill = refill != 0;
                o.bot = bot != 0;
                sly4::boss_trace(o);
            }
        } else if (std::strcmp(argv[i], "--bench") == 0) {  // AFTER,SECONDS
            std::string spec;
            ok = value(spec) && sly4::dev_bench(spec);
        } else if (std::strcmp(argv[i], "--vblank") == 0) {  // display frequency in Hz
            std::string spec;
            ok = value(spec) && std::atof(spec.c_str()) >= 30;
            if (ok) sly4::set_vblank_hz(std::atof(spec.c_str()));
        } else if (std::strcmp(argv[i], "--scale") == 0) {
            std::string spec;
            ok = value(spec) && (out.scale = std::atof(spec.c_str())) >= 0.5 && out.scale <= 4;
        } else if (std::strcmp(argv[i], "--timeline") == 0) {  // AFTER,SECONDS,FILE
            std::string spec;
            ok = value(spec) && sly4::dev_timeline(spec);
        } else if (std::strcmp(argv[i], "--goal-walk") == 0) {  // FIRST[:GOAL],LAST[,UPDATES[,SCENES[,STORY[,PARTS]]]]
            std::string spec;
            ok = value(spec) && sly4::goal_walk(spec);
        } else if (std::strcmp(argv[i], "--player-calls") == 0) {
            std::string list;
            ok = value(list) && sly4::player_calls(list);
        } else if (std::strcmp(argv[i], "--player-trace") == 0) {  // FILE[,SEED[,AFTER]]
            std::string spec;
            ok = value(spec) && sly4::player_trace(spec);
        } else if (std::strcmp(argv[i], "--goal-trace") == 0) {  // FILE
            std::string file;
            ok = value(file);
            if (ok) sly4::goal_trace(file);
        } else if (std::strcmp(argv[i], "--goal-events") == 0) {  // FRAMES[,STEP]
            std::string spec;
            int frames = 0;
            float step = 0;
            ok = value(spec) && std::sscanf(spec.c_str(), "%d,%f", &frames, &step) >= 1;
            if (ok) sly4::goal_events(frames, step);
        } else if (std::strcmp(argv[i], "--motion-log") == 0) {
            std::string file;
            ok = value(file) && sly4::dev_motion_log(file);
        } else if (std::strcmp(argv[i], "--probe") == 0) {
            std::string spec;
            ok = value(spec) && sly4::dev_probe(spec);
        } else if (std::strcmp(argv[i], "--push-log") == 0) {
            std::string file;
            ok = value(file) && sly4::push_log(file);
        } else if (std::strcmp(argv[i], "--object-log") == 0) {
            std::string file;
            ok = value(file) && sly4::dev_object_log(file);
        } else if (std::strcmp(argv[i], "--rate-scan") == 0) {
            std::string file;
            ok = value(file) && sly4::rate_scan(file);
        } else if (std::strcmp(argv[i], "--goal-log") == 0) {
            sly4::dev_goal_log(true);
        } else if (std::strcmp(argv[i], "--no-window") == 0) {
            out.window = false;
        } else if (std::strcmp(argv[i], "--no-run") == 0) {
            out.run = false;
        } else if (std::strcmp(argv[i], "--data") == 0) {
            ok = value(out.data_dir);
        } else if (std::strcmp(argv[i], "--firmware") == 0) {
            ok = value(out.firmware_dir);
        } else if (std::strcmp(argv[i], "--spu-cache") == 0) {
            ok = value(out.spu_cache);
        } else if (std::strcmp(argv[i], "--spu-interp") == 0) {
            out.spu_interp = true;
        } else if (std::strcmp(argv[i], "--spu-native") == 0) {
            std::string mode;
            ok = value(mode) && sly4::spu_native_mode(mode);
        } else if (std::strcmp(argv[i], "--cores") == 0) {
            std::string n;
            ok = value(n) && std::atoi(n.c_str()) > 0 && std::atoi(n.c_str()) < 64 &&
                 SetProcessAffinityMask(GetCurrentProcess(), (1ull << std::atoi(n.c_str())) - 1);
        } else if (std::strcmp(argv[i], "--smoothing") == 0) {
            std::string mode;
            ok = value(mode) && sly4::edge_smoothing_mode(mode);
        } else if (std::strcmp(argv[i], "--dump-spu-ls") == 0) {
            ok = value(out.dump_spu_ls);
        } else if (std::strcmp(argv[i], "--freeze-dump") == 0) {
            ok = value(out.freeze_dir);
        } else if (std::strcmp(argv[i], "--spu-ls-watch") == 0) {
            ok = value(out.spu_ls_watch);
        } else if (std::strcmp(argv[i], "--press") == 0) {
            ok = value(out.press);
        } else if (std::strcmp(argv[i], "--ppu-profile") == 0) {
            ok = value(out.ppu_profile);
        } else if (std::strcmp(argv[i], "--rsx-timeline") == 0) {
            sly4::rsx::set_timeline(true);
            sly4::spu_timeline(true);
        } else if (std::strcmp(argv[i], "--thread-timeline") == 0) {
            ok = value(out.thread_timeline);
        } else if (std::strcmp(argv[i], "--fs-reads") == 0) {
            sly4::fs_log_reads(true);
        } else if (std::strcmp(argv[i], "--call-times") == 0) {
            out.call_times = true;
        } else if (std::strcmp(argv[i], "--spu-profile") == 0) {
            out.spu_profile = true;
        } else if (std::strcmp(argv[i], "--verify-zlib") == 0) {
            out.verify_zlib = true;
        } else if (std::strcmp(argv[i], "--no-audio") == 0) {
            out.audio = false;
        } else if (std::strcmp(argv[i], "--dump-audio") == 0) {
            ok = value(out.dump_audio);
        } else if (std::strcmp(argv[i], "--render") == 0) {
            out.render = true;
        } else if (std::strcmp(argv[i], "--dump-frames") == 0) {
            ok = value(out.dump_frames);
        } else if (std::strcmp(argv[i], "--trace") == 0) {
            out.trace = true;
        } else if (std::strcmp(argv[i], "--ring") == 0 && i + 1 < argc) {
            out.ring = std::strtol(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            out.seconds = std::strtol(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--basic-depth") == 0) {
            out.basic_depth = true;
        } else if (std::strcmp(argv[i], "--validation") == 0) {
            out.vulkan.validation = true;
        } else if (std::strcmp(argv[i], "--fullscreen") == 0) {
            out.fullscreen = 1;
        } else if (std::strcmp(argv[i], "--windowed") == 0) {
            out.fullscreen = 0;
        } else if (std::strcmp(argv[i], "--no-vsync") == 0) {
            out.vulkan.vsync = false;
        } else {
            ok = false;
        }
        if (!ok) {
            SLY4_ERROR("unknown option, or its value is missing: %s", argv[i]);
            return false;
        }
    }
    if (out.eboot.empty() && !out.game_dir.empty())
        out.eboot = (std::filesystem::path(out.game_dir) / "USRDIR" / "EBOOT.elf").string();
    return true;
}

const char* present_mode_name(VkPresentModeKHR m) {
    switch (m) {
        case VK_PRESENT_MODE_FIFO_KHR: return "FIFO (vsync)";
        case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
        case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
        default: return "other";
    }
}

// Phase 1: PS3 address space + executable. Returns false if loading failed.
bool load_executable(const Args& args, sly4::GuestMemory& mem, sly4::LoadedImage& img, sly4::NidNames& names) {
    if (!mem.reserve()) return false;
    sly4::install_guest_fault_handler(mem);

    const std::string nid_file = args.nid_names.empty() ? kDefaultNidNames : args.nid_names;
    if (names.load_file(nid_file))
        SLY4_INFO("%zu NID names loaded from %s", names.size(), nid_file.c_str());
    else if (!args.nid_names.empty())
        SLY4_WARN("NID list not found: %s", nid_file.c_str());

    std::string error;
    const auto t0 = std::chrono::steady_clock::now();
    if (!sly4::load_elf(args.eboot, mem, img, error)) {
        SLY4_ERROR("cannot load %s: %s", args.eboot.c_str(), error.c_str());
        return false;
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    SLY4_INFO("%s loaded in %.1f ms; %.1f MiB committed in PS3 memory", args.eboot.c_str(), ms,
              mem.committed_bytes() / 1048576.0);
    sly4::log_image_summary(img, names);
    if (!args.dump_imports.empty()) {
        if (sly4::write_imports_csv(img, names, args.dump_imports))
            SLY4_INFO("imports written to %s", args.dump_imports.c_str());
        else
            SLY4_ERROR("cannot write %s", args.dump_imports.c_str());
    }
    return true;
}

// ---------------------------------------------------------------- phase 3: the game
sly4::Kernel* g_kernel = nullptr;
std::unique_ptr<sly4::rsx::VulkanRenderer> g_renderer;
sly4::GuestMemory* g_mem = nullptr;
std::string g_dump_mem;
std::string g_cover;  // --cover: the list of blocks that ran
// The game is over once any guest thread calls sys_process_exit (or main returns).
bool game_over() { return g_kernel && g_kernel->exited(); }
int game_status() { return g_kernel ? g_kernel->exit_status() : 0; }

// --dump-mem addr,size,file[;addr,size,file...] (numbers in hex or decimal).
void dump_range(const std::string& spec) {
    char* end = nullptr;
    const unsigned long addr = std::strtoul(spec.c_str(), &end, 0);
    const unsigned long size = *end == ',' ? std::strtoul(end + 1, &end, 0) : 0;
    if (*end != ',' || !size) {
        SLY4_ERROR("--dump-mem: use addr,size,file");
        return;
    }
    FILE* f = std::fopen(end + 1, "wb");
    if (!f) {
        SLY4_ERROR("--dump-mem: cannot write %s", end + 1);
        return;
    }
    // Page by page: pages that are not committed read as zeros (fwrite would stop at them).
    static const uint8_t zeros[4096] = {};
    for (unsigned long at = addr; at < addr + size; at = (at | 0xFFF) + 1) {
        const unsigned long n = std::min((at | 0xFFF) + 1, addr + size) - at;
        std::fwrite(g_mem->is_committed(uint32_t(at), uint32_t(n)) ? g_mem->host(uint32_t(at)) : zeros, 1, n, f);
    }
    std::fclose(f);
    SLY4_INFO("memory 0x%08lX (+0x%lX) written to %s", addr, size, end + 1);
}

// --watch: a host thread compares the line with its last copy every ~250 us.
void start_watch(sly4::GuestMemory& mem, const std::string& spec) {
    const uint32_t line = uint32_t(std::strtoul(spec.c_str(), nullptr, 0)) & ~127u;
    std::thread([&mem, line] {
        while (!game_over() && !mem.is_committed(line, 128)) sly4::host_sleep_us(1000);  // not allocated yet
        uint32_t last[32];
        std::memcpy(last, mem.host(line), 128);
        const auto t0 = std::chrono::steady_clock::now();
        while (!game_over()) {
            sly4::host_sleep_us(250);
            uint32_t now[32];
            std::memcpy(now, mem.host(line), 128);
            for (int i = 0; i < 32; ++i)
                if (now[i] != last[i]) {
                    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                    SLY4_INFO("watch %9.3f ms: 0x%08X = %08X (was %08X)", ms, line + 4 * i, __builtin_bswap32(now[i]),
                              __builtin_bswap32(last[i]));
                }
            std::memcpy(last, now, 128);
        }
    }).detach();
}

// --watch-write: arms the write watchpoint once the page exists; each write is logged with
// the guest thread, its LR, the calls that led there and the host instruction (resolve with nm:
// generated functions are named after their guest address).
std::atomic<double> g_watch_after{0};  // in ms
std::atomic<bool> g_watch_at_place{false};

void on_watched_write(uint32_t at, const void* host_pc) {
    static std::atomic<int> shown{0};
    static const auto t0 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if ((g_watch_at_place ? sly4::dev_place_time() * 1000 : ms) < g_watch_after || shown++ >= 200) return;
    const sly4::PpuThread* t = sly4::current_thread();
    HMODULE exe = GetModuleHandleW(nullptr);
    char calls[96] = "";
    uint32_t frame = t ? uint32_t(t->ctx.gpr[1]) : 0;
    for (int i = 0, n = 0; i < 8 && frame && g_mem->is_committed(frame, 8); ++i) {  // a frame of the stack begins with the address of the one before
        frame = uint32_t(g_mem->read<uint64_t>(frame));
        if (!frame || !g_mem->is_committed(frame, 24)) break;
        n += std::snprintf(calls + n, sizeof(calls) - n, " %X", uint32_t(g_mem->read<uint64_t>(frame + 16)));
    }
    SLY4_INFO("watch-write %9.3f ms: 0x%08X (was %g) by %s, LR 0x%08llX, calls%s, host RVA 0x%llX", ms, at, double(g_mem->read<float>(at & ~3u)),
              t ? t->name.c_str() : "(host thread)", t ? static_cast<unsigned long long>(t->ctx.lr) : 0ull, calls,
              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(host_pc) - reinterpret_cast<uintptr_t>(exe)));
}

void start_watch_write(sly4::GuestMemory& mem, const std::string& spec) {
    char* end = nullptr;
    std::vector<uint32_t> way = {uint32_t(std::strtoul(spec.c_str(), &end, 0))};
    while (*end == '>') way.push_back(uint32_t(std::strtoul(end + 1, &end, 0)));
    const uint32_t size = *end == ',' ? uint32_t(std::strtoul(end + 1, &end, 0)) : 4;
    if (*end == ',') {
        g_watch_at_place = end[1] == 'p';
        g_watch_after = std::atof(end + 1 + g_watch_at_place) * 1000;
    }
    std::thread([&mem, way, size] {
        uint32_t addr = way[0];
        if (way.size() > 1)
            while (!game_over() && (g_watch_at_place ? sly4::dev_place_time() * 1000 : 0) < g_watch_after) sly4::host_sleep_us(500);
        for (size_t i = 1; i < way.size(); ++i) addr = (mem.is_committed(addr, 4) ? mem.read<uint32_t>(addr) : 0) + way[i];
        while (!game_over() && !mem.is_committed(addr, 1)) sly4::host_sleep_us(1000);
        if (!game_over() && sly4::watch_writes(addr, size, on_watched_write))
            SLY4_INFO("watch-write: 0x%08X +0x%X is set", addr, size);
    }).detach();
}

// --press start@30,cross@34,lup@60:3: presses controller buttons at those seconds of the
// run, for 250 ms or the given duration, to get through menus and move in scripted runs;
// presses that overlap are held together, and it adds to the window's controller.
// lup/ldown/lleft/lright push the left stick all the way, rup... the right one. "cross@p1" presses it 1 s after the
// measurement began, at each place that --warp jumps to.
bool start_presses(const std::string& spec) {
    struct Button {
        const char* name;
        uint16_t digital1, digital2;
        int pressure;    // index in PadState::pressure, -1 for none
        int stick_axis;  // 0 left x, 1 left y, 2 right x, 3 right y, -1 none
        uint16_t stick;  // its value when pushed
    };
    static constexpr Button kButtons[] = {
        {"select", 0x01, 0, -1, -1, 0},  {"l3", 0x02, 0, -1, -1, 0},     {"r3", 0x04, 0, -1, -1, 0},
        {"start", 0x08, 0, -1, -1, 0},   {"up", 0x10, 0, 2, -1, 0},      {"right", 0x20, 0, 0, -1, 0},
        {"down", 0x40, 0, 3, -1, 0},     {"left", 0x80, 0, 1, -1, 0},    {"l2", 0, 0x01, 10, -1, 0},
        {"r2", 0, 0x02, 11, -1, 0},      {"l1", 0, 0x04, 8, -1, 0},      {"r1", 0, 0x08, 9, -1, 0},
        {"triangle", 0, 0x10, 4, -1, 0}, {"circle", 0, 0x20, 5, -1, 0},  {"cross", 0, 0x40, 6, -1, 0},
        {"square", 0, 0x80, 7, -1, 0},   {"lleft", 0, 0, -1, 0, 0x00},   {"lright", 0, 0, -1, 0, 0xFF},
        {"lup", 0, 0, -1, 1, 0x00},      {"ldown", 0, 0, -1, 1, 0xFF},     {"rleft", 0, 0, -1, 2, 0x00},
        {"rright", 0, 0, -1, 2, 0xFF},   {"rup", 0, 0, -1, 3, 0x00},      {"rdown", 0, 0, -1, 3, 0xFF},
    };
    struct Press {
        const Button* button;
        double at, until;
        bool at_place;  // counts from the start of the measurement at each place of --warp
    };
    std::vector<Press> presses;
    for (size_t i = 0; i < spec.size();) {
        const size_t end = std::min(spec.find(',', i), spec.size());
        const std::string item = spec.substr(i, end - i);
        i = end + 1;
        const size_t at = item.find('@');
        const Button* b = nullptr;
        for (const Button& k : kButtons)
            if (at != std::string::npos && item.compare(0, at, k.name) == 0 && std::strlen(k.name) == at) b = &k;
        if (!b) {
            SLY4_ERROR("--press: invalid button in '%s' (use name@seconds or name@seconds:length)", item.c_str());
            return false;
        }
        char* rest = nullptr;
        const bool at_place = item[at + 1] == 'p';
        const double t = std::strtod(item.c_str() + at + (at_place ? 2 : 1), &rest);
        const double held = *rest == ':' ? std::strtod(rest + 1, nullptr) : 0.25;
        presses.push_back({b, t, t + held, at_place});
    }
    std::thread([presses] {
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<bool> down(presses.size(), false);
        size_t finished = 0;
        while (!game_over() && finished < presses.size()) {
            const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            bool changed = false;
            finished = 0;
            for (size_t i = 0; i < presses.size(); ++i) {
                const double time = presses[i].at_place ? sly4::dev_place_time() : now;
                const bool d = time >= presses[i].at && time < presses[i].until;
                finished += !presses[i].at_place && time >= presses[i].until;
                if (d == down[i]) continue;
                down[i] = d;
                changed = true;
                if (d && !presses[i].at_place) SLY4_INFO("controller: %s (%.1f s)", presses[i].button->name, presses[i].at);
            }
            if (changed) {
                sly4::PadState s;
                for (size_t i = 0; i < presses.size(); ++i) {
                    if (!down[i]) continue;
                    const Button& b = *presses[i].button;
                    s.digital1 |= b.digital1;
                    s.digital2 |= b.digital2;
                    if (b.pressure >= 0) s.pressure[b.pressure] = 255;
                    if (b.stick_axis == 0) s.left_x = b.stick;
                    if (b.stick_axis == 1) s.left_y = b.stick;
                    if (b.stick_axis == 2) s.right_x = b.stick;
                    if (b.stick_axis == 3) s.right_y = b.stick;
                }
                sly4::set_pad_state(s, sly4::PadSource::Script);
            }
            sly4::host_sleep_us(5000);
        }
        sly4::set_pad_state(sly4::PadState{}, sly4::PadSource::Script);
    }).detach();
    return true;
}

std::string g_log_file;  // empty when the output goes to a console or another program

// Started with a double click the program has no output, so the log goes into the data folder. The one of the run before stays too.
void log_to_file(const std::string& folder) {
#ifdef _WIN32
    if (GetFileType(GetStdHandle(STD_ERROR_HANDLE)) != FILE_TYPE_UNKNOWN) return;
    const std::filesystem::path file = std::filesystem::path(folder) / "log.txt";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    std::filesystem::rename(file, std::filesystem::path(folder) / "log_before.txt", ec);
    if (std::freopen(file.string().c_str(), "w", stderr)) g_log_file = file.string();
#endif
}

void tell_failure() {
#ifdef _WIN32
    if (g_log_file.empty()) return;
    const std::string text = "The game stopped because of an error. The report is in\n\n" + g_log_file + "\n\nPlease add this file when you open an issue.";
    MessageBoxA(nullptr, text.c_str(), kTitle, MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
#endif
}

std::string g_freeze_dir;  // gets a copy of the log at the end

// The summary at the end then also writes what shows why the game stands still. It holds parts of the game, so it is only for this PC.
void keep_freeze(const std::string& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    g_dump_mem = "0xF00000,0x400000," + dir + "/low.bin;0x30000000,0x10000000," + dir + "/heap.bin";
    g_kernel->set_dump_spu_ls(dir);
    g_freeze_dir = dir;
}

[[noreturn]] void stop_with_summary(int code) {
    if (g_kernel) g_kernel->print_summary();
    sly4::spu_native_summary();
    if (g_renderer) g_renderer->summary();
    if (!g_cover.empty() && !sly4::write_coverage(g_cover)) SLY4_ERROR("--cover: nothing written, it needs a build with SLY4_GEN_COVER");
    if (g_mem && !g_dump_mem.empty())
        for (size_t at = 0, end; at <= g_dump_mem.size(); at = end + 1) {
            end = std::min(g_dump_mem.find(';', at), g_dump_mem.size());
            dump_range(g_dump_mem.substr(at, end - at));
        }
    std::fflush(stderr);
    std::error_code ec;
    if (!g_freeze_dir.empty() && !g_log_file.empty())
        std::filesystem::copy_file(g_log_file, g_freeze_dir + "/log.txt", std::filesystem::copy_options::overwrite_existing, ec);
    if (code) tell_failure();
#ifdef SLY4_PROFILE_RECORD
    __llvm_profile_write_file();
#endif
    std::_Exit(code);
}

#ifdef SLY4_HAS_GEN
void on_guest_fault(sly4::PPUContext& c, sly4::GuestMemory&, const char* what) {
    SLY4_ERROR("PPU: %s at 0x%08X (LR 0x%08llX)", what, c.cia, static_cast<unsigned long long>(c.lr));
    stop_with_summary(4);
}

LONG WINAPI on_unhandled(EXCEPTION_POINTERS* e) {
    const sly4::PpuThread* t = sly4::current_thread();
    SLY4_ERROR("exception 0x%08lX on the host%s; guest LR 0x%08llX", e->ExceptionRecord->ExceptionCode,
               t ? (" in thread " + t->name).c_str() : "", t ? static_cast<unsigned long long>(t->ctx.lr) : 0ull);
    for (int i = 0; t && i < 32; i += 8) {
        char line[160];
        for (int k = 0, at = 0; k < 8; ++k) at += std::snprintf(line + at, sizeof(line) - at, " %08X", uint32_t(t->ctx.gpr[i + k]));
        SLY4_ERROR("r%-2d%s", i, line);
    }
    stop_with_summary(5);
}

DWORD WINAPI game_thread(void*) {
    g_kernel->run_main();
    return 0;
}
#endif

// Starts the game's main thread on a host thread with a large stack (recompiled guest
// calls nest as host calls). Returns false if the game cannot run in this build.
// Saves, caches and shaders.
std::string data_dir_of(const Args& args) {
    if (!args.data_dir.empty()) return std::filesystem::absolute(args.data_dir).string();
    const char* local = std::getenv("LOCALAPPDATA");
    return (std::filesystem::path(local ? local : ".") / "sly4-port").string();
}

bool start_game(const Args& args, sly4::GuestMemory& mem, const sly4::LoadedImage& img, const sly4::NidNames& names) {
#ifdef SLY4_HAS_GEN
    sly4::gen::register_functions();
    sly4::gen::register_firmware_functions();
    if (!args.spu_interp) sly4::gen::register_spu_code();
    if (!args.spu_ls_watch.empty()) sly4::spu_ls_watch(uint32_t(std::strtoul(args.spu_ls_watch.c_str(), nullptr, 0)));
    static sly4::Kernel kernel(mem, img);
    g_kernel = &kernel;
    g_mem = &mem;
    g_dump_mem = args.dump_mem;
    g_cover = args.cover;
    sly4::KernelOptions opt;
    opt.trace = args.trace;
    opt.firmware_dir = args.firmware_dir;
    opt.ring = size_t(args.ring);
    opt.spu_cache = args.spu_cache;
    opt.dump_spu_ls = args.dump_spu_ls;
    opt.spu_profile = args.spu_profile;
    opt.call_times = args.call_times;
    opt.thread_timeline = args.thread_timeline;
    opt.ppu_profile = args.ppu_profile;
    opt.verify_zlib = args.verify_zlib;
    if (!args.rsx_capture.empty()) {
        const size_t comma = args.rsx_capture.find(',');
        std::string file = comma == std::string::npos ? "rsx_frame.txt" : args.rsx_capture.substr(comma + 1);
        uint32_t count = 1;
        if (const size_t c2 = file.find(','); c2 != std::string::npos) {
            count = uint32_t(std::strtoul(file.c_str() + c2 + 1, nullptr, 10));
            file.resize(c2);
        }
        sly4::rsx::set_capture(uint32_t(std::strtoul(args.rsx_capture.c_str(), nullptr, 10)), file, count);
    }
    // PS3_GAME is the folder above USRDIR\EBOOT.elf; saves and caches go to %LOCALAPPDATA%.
    const std::filesystem::path eboot = std::filesystem::absolute(args.eboot);
    opt.game_dir = args.game_dir.empty() ? eboot.parent_path().parent_path().string()
                                         : std::filesystem::absolute(args.game_dir).string();
    opt.data_dir = data_dir_of(args);
    if (!kernel.init(names, opt)) return false;
    if (!args.spu_interp) sly4::spu_native_start(mem);
    sly4::edge_smoothing_start(mem);
    sly4::rt::hooks().fault = on_guest_fault;
    sly4::install_game_fixes();
    sly4::install_frame_rate();
    SetUnhandledExceptionFilter(on_unhandled);
    HANDLE h = CreateThread(nullptr, 256u << 20, game_thread, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!h) return false;
    CloseHandle(h);
    return true;
#else
    SLY4_WARN("this build does not have the game's code: make it with \"sly4_recomp emit\" and build again");
    return false;
#endif
}

}  // namespace

#ifdef _WIN32
// All game threads work on each frame, so a browser that takes the cores for 4 ms makes it late.
void ask_for_the_processor() {
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    // Windows 11 slows down and gives coarse timers to a program whose window is covered.
    PROCESS_POWER_THROTTLING_STATE p{};
    p.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    p.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &p, sizeof(p));
}
#endif

int run(int argc, char** argv) {
    Args args;
    if (!parse_args(argc, argv, args)) return 2;
    if (args.window) log_to_file(data_dir_of(args));
    SLY4_INFO("sly4 %s, native port", "0.0.7");

    sly4::GuestMemory mem;
    sly4::LoadedImage image;
    sly4::NidNames names;
    if (!args.eboot.empty() && !load_executable(args, mem, image, names)) return 3;
    // The GPU comes first: the RSX renderer must exist before the game reaches cellGcmInit.
    SDL_Window* window = nullptr;
    static sly4::VulkanContext gpu;
    bool gpu_ok = false;
    // Sound goes out through SDL (WASAPI on Windows); the game's cellAudio opens the device.
    if (args.audio && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        SLY4_WARN("audio: SDL_Init: %s (no sound)", SDL_GetError());
        args.audio = false;
    }
    const std::string settings_file = data_dir_of(args) + "/settings.ini";
    sly4::Settings settings = args.window ? sly4::load_settings(settings_file) : sly4::Settings{};
    bool fullscreen = args.fullscreen < 0 ? settings.fullscreen : args.fullscreen;
    if (args.window && !settings.vsync) args.vulkan.vsync = false;
    if (args.scale == 0) args.scale = args.window ? settings.scale : 1;
    sly4::audio_configure({args.audio, args.dump_audio, float(settings.volume) / 100});
    if (args.window) {
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
            SLY4_ERROR("SDL_Init: %s", SDL_GetError());
            return 1;
        }
        if (args.scale == 0) {
            const SDL_DisplayMode* screen = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
            args.scale = screen ? sly4::scale_for_screen(int(screen->w * screen->pixel_density), int(screen->h * screen->pixel_density)) : 1;
        }
        window = SDL_CreateWindow(kTitle, 1280, 720,
                                  SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (fullscreen ? SDL_WINDOW_FULLSCREEN : 0));
        if (fullscreen) SDL_HideCursor();
        if (!window) {
            SLY4_ERROR("SDL_CreateWindow: %s", SDL_GetError());
            SDL_Quit();
            return 1;
        }
        if (!gpu.init(window, args.vulkan)) {
            gpu.shutdown();
            SDL_DestroyWindow(window);
            SDL_Quit();
            return 1;
        }
        gpu_ok = true;
    } else if (args.render || !args.dump_frames.empty()) {
        gpu_ok = gpu.init_headless(args.vulkan);
    }
    if (gpu_ok && args.run && !args.eboot.empty()) {
        sly4::rsx::VulkanRendererOptions ro;
        if (!args.dump_frames.empty()) {
            const size_t comma = args.dump_frames.find(',');
            ro.dump_dir = args.dump_frames.substr(0, comma);
            ro.dump_every = 60;
            if (comma != std::string::npos && args.dump_frames[comma + 1] == 's') {
                ro.dump_every = 0;
                sly4::dev_pictures(std::atof(args.dump_frames.c_str() + comma + 2));
            } else if (comma != std::string::npos) {
                char* end = nullptr;
                ro.dump_every = uint32_t(std::strtoul(args.dump_frames.c_str() + comma + 1, &end, 10));
                if (*end == ',') ro.dump_first = uint32_t(std::strtoul(end + 1, nullptr, 10));
            }
        }
        ro.scale = args.scale;
        ro.basic_depth = args.basic_depth;
        if (sly4::edge_smoothing() != sly4::EdgeSmoothing::kSpu) ro.smoothing_picture = sly4::edge_smoothing_picture;
        ro.smooth = sly4::edge_smoothing() == sly4::EdgeSmoothing::kCard;
        ro.store_dir = data_dir_of(args) + "/shaders";
        g_renderer = sly4::rsx::create_vulkan_renderer(gpu, ro);
        if (g_renderer) sly4::rsx::set_backend(g_renderer.get());
    }
    const bool game = !args.eboot.empty() && args.run && start_game(args, mem, image, names);
    if (game && !args.watch.empty()) start_watch(mem, args.watch);
    if (game && !args.watch_write.empty()) start_watch_write(mem, args.watch_write);
    if (game && !args.press.empty() && !start_presses(args.press)) return 1;
    for (const char* p = args.watch_line.c_str(); *p;) {  // a comma-separated list
        char* end = nullptr;
        const uint32_t line = uint32_t(std::strtoul(p, &end, 0));
        if (end == p) break;
        sly4::add_debug_line(line);
        p = *end == ',' ? end + 1 : end;
    }
    const auto game_start = std::chrono::steady_clock::now();
    auto game_timed_out = [&] {
        return args.seconds > 0 && std::chrono::steady_clock::now() - game_start >= std::chrono::seconds(args.seconds);
    };
    if (!args.window) {
        if (!game) return 0;
        uint64_t flips = 0;
        auto last_flip = game_start;
        while (!game_over() && !game_timed_out()) {
            Sleep(10);
            if (const auto message = sly4::open_message()) sly4::answer_message(message->number, !message->starts_at_no);
            if (args.freeze_dir.empty()) continue;
            const auto time = std::chrono::steady_clock::now();
            if (const uint64_t n = sly4::rsx::flip_count(); n != flips) flips = n, last_flip = time;
            if (time - last_flip < std::chrono::seconds(30)) continue;
            SLY4_ERROR("frozen: no picture for 30 s, memory goes to %s", args.freeze_dir.c_str());
            keep_freeze(args.freeze_dir);
            stop_with_summary(3);
        }
        if (!game_over()) SLY4_INFO("time is up (%ld s): the game still runs; stopping", args.seconds);
        stop_with_summary(game_over() ? game_status() : 0);
    }

    VkExtent2D ext = gpu.swapchain_extent();
    SLY4_INFO("swapchain %ux%u, format %d, %s", ext.width, ext.height, static_cast<int>(gpu.swapchain_format()),
              present_mode_name(gpu.present_mode()));

    // Sly's blue, until the game shows something.
    const std::array<float, 4> clear = {0.02f, 0.09f, 0.35f, 1.0f};
    const auto start = std::chrono::steady_clock::now();
    long presented = 0;
    bool running = true, ok = true;
    sly4::PadInput pad;
    pad.set_vibration(settings.vibration);
    settings.fullscreen = fullscreen;
    sly4::Menu menu;
    sly4::set_save_list_window(menu.init(window, gpu));
    const auto show_menu = [&](bool open) {
        open ? menu.open() : menu.close();
        pad.set_menu(menu.takes_input());
        sly4::send_system_event(open ? sly4::SystemEvent::MenuOpen : sly4::SystemEvent::MenuClose);
        open || !settings.fullscreen ? SDL_ShowCursor() : SDL_HideCursor();
    };
    const auto set_fullscreen = [&](bool on) {
        settings.fullscreen = SDL_SetWindowFullscreen(window, on) ? on : !on;
        settings.fullscreen && !menu.is_open() ? SDL_HideCursor() : SDL_ShowCursor();
    };
    // The game's frame rate (its flips, not the window's presents) in the title, every
    // half second, and in the log every 10 s.
    auto fps_at = start;
    uint64_t fps_flips = 0;
    double fps_logged = 0;
    uint64_t shown_flips = ~0ull;
    auto shown_at = start;
    // In the log: the average over the 10 s (the title shows the last half second).
    uint64_t log_flips = 0;
    uint64_t still_flips = 0;
    double still = 0;  // seconds without a new picture of the game, without the time the PC slept
    auto still_at = start;
    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            pad.handle(ev);
            menu.handle(ev);
            if (pad.wants_menu(ev)) show_menu(!menu.is_open());
            switch (ev.type) {
                case SDL_EVENT_QUIT:
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED: running = false; break;
                case SDL_EVENT_KEY_DOWN:
                    if (ev.key.repeat || !(ev.key.key == SDLK_F11 || (ev.key.key == SDLK_RETURN && (ev.key.mod & SDL_KMOD_ALT)))) break;
                    set_fullscreen(!settings.fullscreen);
                    sly4::store_setting(settings_file, "fullscreen", sly4::setting_value(settings, "fullscreen"));
                    break;
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: gpu.notify_resized(); break;
                default: break;
            }
        }
        if (!running) break;
        const bool took_input = menu.takes_input();
        menu.show(sly4::open_message());
        menu.show(sly4::open_save_list());
        if (menu.takes_input() != took_input) pad.set_menu(menu.takes_input());
        pad.update((SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0);
        sly4::rsx::set_button_pictures(settings.buttons == sly4::ButtonNames::Auto ? pad.has_xbox_names() : settings.buttons == sly4::ButtonNames::Xbox, !pad.has_motion());
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) {
            SDL_Delay(16);
            continue;
        }
        // Presented when the game shows a new frame (and now and then for a resized window),
        // not at the monitor's rate: each present is GPU work on the queue the game uses.
        if (game) {
            const uint64_t flips = sly4::rsx::flip_count();
            const auto now = std::chrono::steady_clock::now();
            still = flips == still_flips ? still + std::min(std::chrono::duration<double>(now - still_at).count(), 0.5) : 0;
            still_flips = flips;
            still_at = now;
            if (flips == shown_flips && now - shown_at < std::chrono::milliseconds(menu.takes_input() ? 16 : 100)) {
                sly4::host_sleep_us(1000);
                continue;
            }
            shown_flips = flips;
            shown_at = now;
        }
        for (const sly4::Trophy& t : sly4::new_trophies()) {
            constexpr const char* kTitles[] = {"Trophy", "Platinum trophy", "Gold trophy", "Silver trophy", "Bronze trophy"};
            menu.tell(kTitles[int(t.grade)], t.name);
        }
        const sly4::Menu::Change change = menu.update(settings);
        if (change.key == "fullscreen") set_fullscreen(settings.fullscreen);
        if (change.key == "vsync") gpu.set_vsync(settings.vsync);
        if (change.key == "vibration") pad.set_vibration(settings.vibration);
        if (change.key == "volume") sly4::audio_set_volume(float(settings.volume) / 100);
        if (change.store) sly4::store_setting(settings_file, change.key, sly4::setting_value(settings, change.key));
        if (change.closed) show_menu(false);
        if (change.quit) break;
        if (!gpu.draw_frame(clear, g_renderer ? g_renderer->front() : sly4::VulkanContext::Source{})) {
            ok = false;
            break;
        }
        ++presented;
        if (const auto now = std::chrono::steady_clock::now(); game && now - fps_at >= std::chrono::milliseconds(500)) {
            const uint64_t flips = sly4::rsx::flip_count();
            const double dt = std::chrono::duration<double>(now - fps_at).count();
            const double fps = double(flips - fps_flips) / dt;
            char title[160];
            std::snprintf(title, sizeof(title), "%s  |  %.0f fps", kTitle, fps);
            SDL_SetWindowTitle(window, title);
            const double t = std::chrono::duration<double>(now - start).count();
            if (t - fps_logged >= 10.0) {
                SLY4_INFO("fps: %.1f on average in the last %.0f s (%.0f s, %" PRIu64 " flips)",
                          double(flips - log_flips) / (t - fps_logged), t - fps_logged, t, flips);
                fps_logged = t;
                log_flips = flips;
            }
            fps_at = now;
            fps_flips = flips;
        }
        if (args.frames > 0 && presented >= args.frames) break;
        if (game && (game_over() || game_timed_out())) break;
    }

    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    SLY4_INFO("%ld pictures in %.2f s (%.1f fps) on %s", presented, secs, secs > 0 ? presented / secs : 0.0,
              gpu.device_name().c_str());

    // Guest threads (and the RSX thread drawing with the device) cannot be interrupted:
    // leave without waiting for them.
    constexpr double kFrozen = 6;
    if (game && still > kFrozen) {
        SLY4_ERROR("frozen: closed after %.0f s without a picture, memory goes to %s/freeze", still, data_dir_of(args).c_str());
        keep_freeze(data_dir_of(args) + "/freeze");
    }
    if (game) stop_with_summary(ok ? game_status() : 1);
    menu.shutdown();
    gpu.shutdown();
    SDL_DestroyWindow(window);
    SDL_Quit();
    return ok ? 0 : 1;
}

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    ask_for_the_processor();
#endif
    const int code = run(argc, argv);
    if (code) tell_failure();
    return code;
}
