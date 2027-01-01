// The register analysis of the SPU translator (recomp/emit/spu_flow.h).
#include "check.h"

#include <cstring>
#include <memory>
#include <random>

#include "core/endian.h"
#include "cpu/spu_interpreter.h"
#include "cpu/spu_semantics.h"
#include "emit/spu_flow.h"

using namespace sly4;
using spu::Op;
using spu::RegSet;

namespace {

uint32_t opcode(Op op) {
    for (uint32_t v = 0; v < 2048; ++v)
        if (spu::decode(v << 21).op == op) return v << 21;
    return 0;
}
uint32_t rr(Op op, int t, int a, int b) { return opcode(op) | uint32_t(b) << 14 | uint32_t(a) << 7 | uint32_t(t); }
uint32_t imm(Op op, int t, int value) { return opcode(op) | (uint32_t(value) & 0xFFFF) << 7 | uint32_t(t); }

std::vector<uint8_t> bytes(const std::vector<uint32_t>& words) {
    std::vector<uint8_t> b(4 * words.size());
    for (size_t i = 0; i < words.size(); ++i) store_be<uint32_t>(b.data() + 4 * i, words[i]);
    return b;
}
std::vector<uint8_t> part(const std::vector<uint8_t>& code, size_t first, size_t words) {
    return {code.begin() + ptrdiff_t(4 * first), code.begin() + ptrdiff_t(4 * (first + words))};
}

}  // namespace

// Registers that an instruction does not name as read can have any value, and it changes only the one it names.
TEST(spu_register_use_is_complete) {
    std::mt19937_64 rng(7);
    auto ls_a = std::make_unique<SpuLocalStore>(), ls_b = std::make_unique<SpuLocalStore>();
    for (uint32_t i = 0; i < kSpuLsSize; i += 8) {
        const uint64_t v = rng();
        std::memcpy(ls_a->data + i, &v, 8);
    }
    std::memcpy(ls_b->data, ls_a->data, kSpuLsSize);
    spusem::SpuFloatMode fp;
    size_t wrong = 0;
    for (uint32_t op = 1; op < uint32_t(Op::count); ++op) {
        if (spu::may_leave(Op(op)) || Op(op) == Op::rchcnt || Op(op) == Op::mfspr || Op(op) == Op::mtspr) continue;
        for (int k = 0; k < 40; ++k) {
            const spu::Insn in = spu::decode(opcode(Op(op)) | (uint32_t(rng()) & 0x1FFFFF));
            if (in.op != Op(op)) continue;
            const RegSet reads = spu::reads(in), writes = spu::writes(in);
            SPUContext a{}, b{};
            a.ls = ls_a->data, b.ls = ls_b->data;
            a.pc = b.pc = 0x1000;
            for (int r = 0; r < 128; ++r)
                for (int w = 0; w < 4; ++w) {
                    a.gpr[r].w[w] = uint32_t(rng());
                    b.gpr[r].w[w] = reads[size_t(r)] ? a.gpr[r].w[w] : uint32_t(rng());
                }
            const SPUContext before = b;
            spu_execute(a, in);
            spu_execute(b, in);
            for (int r = 0; r < 128; ++r) {
                const bool same = std::memcmp(&b.gpr[r], writes[size_t(r)] ? &a.gpr[r] : &before.gpr[r], 16) == 0;
                wrong += !same;
                if (!same) std::printf("  %s, $%d\n", spu::disasm(in, 0).c_str(), r);
            }
            wrong += std::memcmp(a.fpscr, b.fpscr, sizeof(a.fpscr)) != 0;
        }
        wrong += std::memcmp(ls_a->data, ls_b->data, kSpuLsSize) != 0;
        std::memcpy(ls_b->data, ls_a->data, kSpuLsSize);
    }
    CHECK_EQ(wrong, size_t(0));
}

TEST(spu_flow_finds_what_is_read_later) {
    const std::vector<uint8_t> code = bytes({
        imm(Op::il, 15, 1),       // 0  read by the function
        imm(Op::il, 20, 2),       // 1  read by nobody
        imm(Op::il, 90, 3),       // 2  kept for the caller, who is not known
        imm(Op::brsl, 0, 5),      // 3  to 8
        rr(Op::a, 7, 3, 21),      // 4  reads results of the function, also an unusual one
        rr(Op::stqd, 7, 1, 0),    // 5
        rr(Op::bi, 0, 0, 0),      // 6
        rr(Op::nop, 127, 0, 0),   // 7
        rr(Op::a, 3, 15, 15),     // 8  the function
        imm(Op::il, 21, 4),       // 9
        imm(Op::il, 22, 5),       // 10 read only if the branch is taken
        imm(Op::il, 23, 5),       // 11 read by nobody
        imm(Op::brz, 3, 2),       // 12 to 14
        rr(Op::bi, 0, 0, 0),      // 13
        rr(Op::a, 21, 22, 22),    // 14
        rr(Op::bi, 0, 0, 0),      // 15
    });
    recomp::SpuFlow flow;
    flow.add(code, {0});
    flow.solve();
    const auto caller = flow.exits(part(code, 0, 4), 4);
    CHECK(caller.known);
    CHECK(caller.leave[3][15] && caller.leave[3][90] && caller.leave[3][0] && caller.leave[3][1]);
    CHECK(!caller.leave[3][20] && !caller.leave[3][22]);
    const auto function = flow.exits(part(code, 8, 6), 6);
    CHECK(function.leave[4][22] && !function.leave[4][21] && !function.leave[4][23]);  // the branch is taken
    CHECK(function.leave[5][3] && function.leave[5][21] && !function.leave[5][22]);    // the return
    CHECK(function.leave[5][90] && !function.leave[5][23]);
    // Cut after its second instruction: the rest of the function follows.
    const auto cut = flow.exits(part(code, 8, 6), 2);
    CHECK(cut.next[3] && cut.next[21] && !cut.next[22] && !cut.next[15]);
    // Code that is in no program keeps all registers.
    const auto other = flow.exits(bytes({imm(Op::il, 5, 77), rr(Op::bi, 0, 0, 0)}), 2);
    CHECK(!other.known && other.leave[1].all());
}

// A jump to an address from a register can read everything. But no caller needs a register only for
// an unknown call that comes long after the return.
TEST(spu_flow_with_unknown_jumps) {
    const std::vector<uint8_t> code = bytes({
        imm(Op::il, 30, 1),       // 0
        rr(Op::bi, 0, 40, 0),     // 1  a jump table
        imm(Op::brsl, 0, 4),      // 2  to 6
        rr(Op::bisl, 0, 50, 0),   // 3
        rr(Op::bi, 0, 0, 0),      // 4
        rr(Op::nop, 127, 0, 0),   // 5
        imm(Op::il, 30, 1),       // 6  the function
        imm(Op::il, 3, 1),        // 7
        rr(Op::bi, 0, 0, 0),      // 8
    });
    recomp::SpuFlow flow;
    flow.add(code, {0, 8});
    flow.solve();
    CHECK(flow.exits(part(code, 0, 2), 2).leave[1].all());
    const auto function = flow.exits(part(code, 6, 3), 3);
    CHECK(function.leave[2][3] && !function.leave[2][30]);
}
