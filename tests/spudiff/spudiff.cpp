// sly4_spudiff: differential test of the recompiled SPU blocks (sly4_recomp spu-emit)
// against the SPU interpreter (docs/SPU.md).
//
//   sly4_spudiff [--cases 16] [--seed 1] [--part 1/4]
//       Every compiled block runs from random states (all 128 registers and the local
//       store random, the block's code at a random address) once in the interpreter and once
//       compiled; registers, local store, PC, channel state and the instruction count
//       must match, except for registers that the block leaves out. Copies go to a device
//       of the test, which uses the whole local store. Blocks that use the decrementer (which
//       depends on the clock) are set aside, as are cases where a store overwrites the block itself.
//       --part 1/4 takes only a quarter of the blocks, to run several at the same time.
//   sly4_spudiff --oracle --spu-elf <EDGE zlib .elf> --psarc <Sly4.psarc> [--blocks 200]
//       The game's inflate (sly4_recomp spu-oracle) run with the compiled blocks.
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <set>
#include <string>

#include "core/log.h"
#include "cpu/spu_blocks.h"
#include "cpu/spu_channels.h"
#include "cpu/spu_interpreter.h"
#include "spu_oracle.h"

namespace sly4::gen {
void register_spu_blocks();
}

using namespace sly4;

namespace {

// Copies, mailboxes, signals and events. Every read gets the next value of a counter, so the interpreter
// and the compiled block see the same sequence. Each use also reads the whole local store and changes all
// of it except the code: a store that comes too late or a value that was kept too long makes a difference.
struct StubIo : SpuIo {
    uint32_t next = 0x1000;
    uint32_t code_first = 0, code_end = 0;
    uint64_t seen = 0;

    void use_local_store(SPUContext& c, uint32_t ch, uint32_t value) {
        seen = (seen ^ ch ^ uint64_t(value) << 8) * 0x9E3779B97F4A7C15ull;
        const uint64_t change = 0x0101010101010101ull * (1 + next % 200);
        uint64_t sum = 0;
        for (uint32_t a = 0; a < kSpuLsSize; a += 8) {
            uint64_t v;
            std::memcpy(&v, c.ls + a, 8);
            sum += v * (2 * uint64_t(a) + 1);
            if (a + 8 > code_first && a < code_end) continue;
            v ^= change;
            std::memcpy(c.ls + a, &v, 8);
        }
        seen += sum;
        ++next;
    }
    SpuChannelResult read(SPUContext& c, uint32_t ch, uint32_t& v) override {
        v = next;
        use_local_store(c, ch, 0);
        return SpuChannelResult::Ok;
    }
    SpuChannelResult write(SPUContext& c, uint32_t ch, uint32_t v) override {
        use_local_store(c, ch, v);
        if (ch == spu_ch::MFC_Cmd) c.atomic_stat = next & 7;
        return SpuChannelResult::Ok;
    }
    uint32_t count(SPUContext& c, uint32_t ch) override {
        use_local_store(c, ch, 0);
        return 1;
    }
};

// The decrementer reads the host clock.
bool comparable(const SpuBlockEntry& e) {
    for (uint32_t i = 0; i < e.size; i += 4) {
        const spu::Insn in = spu::decode(load_be<uint32_t>(e.code + i));
        if (in.op == spu::Op::wrch && in.ra() == spu_ch::WrDec) return false;
        if (in.op == spu::Op::rdch && in.ra() == spu_ch::RdDec) return false;
    }
    return true;
}

struct Run {
    std::unique_ptr<SpuLocalStore> ls = std::make_unique<SpuLocalStore>();
    SPUContext c{};
    StubIo io;
    SpuStep st = SpuStep::Ok;
    uint64_t n = 0;
};

void copy_state(const Run& from, Run& to) {
    std::memcpy(to.ls->data, from.ls->data, kSpuLsSize);
    to.c = from.c;
    to.c.ls = to.ls->data;
    to.c.io = &to.io;
    to.io = from.io;
}

// The interpreter for as many instructions as the compiled block ran, loops included,
// counting as spu_run_blocks does.
void interpret(Run& r, const Run& gen) {
    while (r.n < gen.n) {
        r.st = spu_step(r.c);
        if (r.st != SpuStep::Ok && r.st != SpuStep::Branch && r.st != SpuStep::Stop && r.st != SpuStep::Halt) return;
        ++r.n;
        if (r.st == SpuStep::Stop || r.st == SpuStep::Halt) return;
    }
    if (gen.st == SpuStep::Wait || gen.st == SpuStep::Invalid) r.st = spu_step(r.c);  // these are not counted
    else if (r.st == SpuStep::Ok) r.st = SpuStep::Branch;  // what a cut block returns
}

// A block leaves out words of registers that nothing reads after it: those keep the value from before. That it leaves
// out none too many is the work of a build with SLY4_GEN_POISON.
size_t g_left_out = 0;
bool same_registers(const Run& start, const Run& ref, const Run& gen) {
    for (int r = 0; r < 128; ++r)
        for (int w = 0; w < 4; ++w) {
            const uint32_t now = gen.c.gpr[r].u32(w);
            if (now == ref.c.gpr[r].u32(w)) continue;
            if (now != start.c.gpr[r].u32(w)) return false;
            ++g_left_out;
        }
    return true;
}

const char* diff(const Run& start, const Run& a, const Run& b) {
    if (a.st != b.st) return "result";
    if (a.n != b.n) return "instruction count";
    if (a.c.pc != b.c.pc) return "pc";
    if (!same_registers(start, a, b)) return "registers";
    if (std::memcmp(a.ls->data, b.ls->data, kSpuLsSize) != 0) return "local store";
    if (a.c.stop_code != b.c.stop_code || a.c.srr0 != b.c.srr0) return "stop/srr0";
    if (std::memcmp(a.c.fpscr, b.c.fpscr, sizeof(a.c.fpscr)) != 0) return "fpscr";
    if (std::memcmp(&a.c.mfc, &b.c.mfc, sizeof(a.c.mfc)) != 0 || a.c.tag_mask != b.c.tag_mask ||
        a.c.tag_update != b.c.tag_update || a.c.atomic_stat != b.c.atomic_stat)
        return "MFC";
    if (a.c.event_mask != b.c.event_mask || a.c.event_stat != b.c.event_stat || a.c.irq != b.c.irq) return "events";
    if (a.io.next != b.io.next || a.io.seen != b.io.seen) return "local store at a channel instruction";
    return nullptr;
}

int blocks(int argc, char** argv) {
    int cases = 16;
    uint64_t seed = 1;
    size_t part = 1, parts = 1;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--cases")) cases = std::atoi(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--seed")) seed = std::strtoull(argv[i + 1], nullptr, 0);
        else if (!std::strcmp(argv[i], "--part") && (std::sscanf(argv[i + 1], "%zu/%zu", &part, &parts) != 2 || !part || part > parts)) return 2;
    }
    size_t count = 0;
    const SpuBlockEntry* table = spu_block_table(count);
    std::mt19937_64 rng(seed * 1000 + part);
    Run start, ref, gen;
    size_t compared = 0, equal = 0, different = 0, skipped_blocks = 0, skipped_cases = 0, shown = 0;
    std::set<size_t> shown_blocks;
    for (size_t b = 0; b < count; ++b) {
        const SpuBlockEntry& e = table[b];
        if (b % parts != part - 1) continue;
        if (!comparable(e)) {
            ++skipped_blocks;
            continue;
        }
        for (int k = 0; k < cases; ++k) {
            for (uint32_t i = 0; i < kSpuLsSize; i += 8) {
                const uint64_t v = rng();
                std::memcpy(start.ls->data + i, &v, 8);
            }
            const uint32_t pc = uint32_t(rng() % ((kSpuLsSize - e.size) / 4 + 1)) * 4;
            std::memcpy(start.ls->data + pc, e.code, e.size);
            start.io.code_first = pc;
            start.io.code_end = pc + e.size;
            start.c = SPUContext{};
            for (SpuReg& r : start.c.gpr) r.d[0] = rng(), r.d[1] = rng();
            // Half the cases with small register values, so compares and branches go both ways.
            if (k & 1)
                for (SpuReg& r : start.c.gpr)
                    for (int w = 0; w < 4; ++w) r.w[w] &= 0x3F;
            start.c.pc = pc;
            start.c.event_mask = uint32_t(rng());
            start.c.srr0 = uint32_t(rng()) & kSpuLsMask & ~3u;
            start.io.next = uint32_t(rng());
            copy_state(start, ref);
            copy_state(start, gen);
            ref.n = gen.n = 0;
            gen.c.ls_has_code(pc, e.size);  // as spu_find_block does
            gen.st = e.fn(gen.c.ls, gen.c, gen.n, pc);  // run_limit 0: one block
            gen.n = gen.c.ran;
            interpret(ref, gen);
            if (std::memcmp(ref.ls->data + pc, e.code, e.size) != 0) {  // the block rewrote itself
                ++skipped_cases;
                continue;
            }
            ++compared;
            if (const char* what = diff(start, ref, gen)) {
                ++different;
                if (shown_blocks.insert(b).second && shown++ < 40) {  // the first case of each block
                    SLY4_ERROR("block %zu at 0x%05X (%u bytes), case %d: %s different (interpreter: pc 0x%05X, %" PRIu64
                               " instructions; compiled: pc 0x%05X, %" PRIu64 ")",
                               b, pc, e.size, k, what, ref.c.pc, ref.n, gen.c.pc, gen.n);
                    for (int r = 0; r < 128; ++r) {
                        if (std::memcmp(&ref.c.gpr[r], &gen.c.gpr[r], 16) == 0) continue;
                        // The last instruction of the block that writes it.
                        std::string writer = "?";
                        for (uint32_t i = 0; i < e.size; i += 4) {
                            const spu::Insn in = spu::decode(load_be<uint32_t>(e.code + i));
                            const bool rrr = spu::form(in.op) == spu::Form::RRR;
                            if ((rrr ? in.rc() : in.rt()) == uint32_t(r)) writer = spu::disasm(in, pc + i);
                        }
                        std::fprintf(stderr, "    $%d: %08X %08X %08X %08X  x  %08X %08X %08X %08X   (%s)\n", r,
                                     ref.c.gpr[r].u32(0), ref.c.gpr[r].u32(1), ref.c.gpr[r].u32(2),
                                     ref.c.gpr[r].u32(3), gen.c.gpr[r].u32(0), gen.c.gpr[r].u32(1),
                                     gen.c.gpr[r].u32(2), gen.c.gpr[r].u32(3), writer.c_str());
                    }
                }
            } else {
                ++equal;
            }
        }
    }
    SLY4_INFO("%zu compiled blocks; %zu left out (decrementer)", count, skipped_blocks);
    SLY4_INFO("%zu cases compared: %zu equal, %zu different; %zu cases where the block rewrote itself", compared,
              equal, different, skipped_cases);
    SLY4_INFO("%.1f words of registers left out in each case", double(g_left_out) / double(std::max<size_t>(compared, 1)));
    return different ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    gen::register_spu_blocks();
    spusem::SpuFloatMode fp;  // as SPU code runs (spu_run_blocks)
    if (argc > 1 && !std::strcmp(argv[1], "--oracle")) return spu_oracle::cmd(argc, argv);  // parses from argv[2]
    return blocks(argc, argv);
}
