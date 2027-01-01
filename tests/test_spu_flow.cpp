// The register analysis of the SPU translator (recomp/emit/spu_flow.h).
#include "check.h"

#include <bit>
#include <cstring>
#include <memory>
#include <random>
#include <utility>

#include "core/endian.h"
#include "cpu/spu_interpreter.h"
#include "cpu/spu_narrow.h"
#include "emit/spu_flow.h"
#include "spu/spu_demand.h"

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

bool read(const recomp::Words& words, size_t reg) { return recomp::words_of(words, reg) != 0; }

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

// The bytes of the registers that an instruction does not need for some bytes of its result can have
// any value: these bytes of the result stay the same.
TEST(spu_demand_is_complete) {
    std::mt19937_64 rng(11);
    auto ls = std::make_unique<SpuLocalStore>();
    for (uint32_t i = 0; i < kSpuLsSize; i += 8) {
        const uint64_t v = rng();
        std::memcpy(ls->data + i, &v, 8);
    }
    spusem::SpuFloatMode fp;
    size_t wrong = 0, needed = 0, possible = 0;
    for (uint32_t op = 1; op < uint32_t(Op::count); ++op) {
        size_t shown = 0;
        for (int k = 0; k < 400; ++k) {
            spu::Insn in = spu::decode(opcode(Op(op)) | (uint32_t(rng()) & 0x1FFFFF));
            if (in.op != Op(op) || spu::writes(in).none() || spu::may_leave(in.op) || in.op == Op::rchcnt || in.op == Op::mfspr) continue;
            const uint32_t dest = spu::form(in.op) == spu::Form::RRR ? in.rc() : in.rt();
            spu::Bytes need = spu::Bytes(1u << (rng() & 15));
            if (k % 4 == 0) need = spu::kPreferred;
            if (k % 4 == 1) need = spu::Bytes(rng());
            const spu::Demand d = spu::demand(in, need);
            SPUContext a{}, b{};
            a.ls = b.ls = ls->data;
            a.pc = b.pc = 0x1000;
            for (int r = 0; r < 128; ++r)
                for (int i = 0; i < 16; ++i) {
                    const uint8_t v = k & 8 ? uint8_t(rng()) : uint8_t(rng() & 0x1F);
                    const bool kept = (uint32_t(r) == in.ra() && d.a >> i & 1) || (uint32_t(r) == in.rb() && d.b >> i & 1) ||
                                      (uint32_t(r) == in.rt() && d.t >> i & 1);
                    a.gpr[r].u8(i) = v;
                    b.gpr[r].u8(i) = kept ? v : uint8_t(rng());
                }
            spu_execute(a, in);
            spu_execute(b, in);
            for (int i = 0; i < 16; ++i)
                if (need >> i & 1 && a.gpr[dest].u8(i) != b.gpr[dest].u8(i)) {
                    ++wrong;
                    if (!shown++) std::printf("  %s: byte %d for %04X, needs %04X %04X %04X\n", spu::disasm(in, 0).c_str(), i, need, d.a, d.b, d.t);
                }
            needed += size_t(std::popcount(unsigned(d.a)) + std::popcount(unsigned(d.b)) + std::popcount(unsigned(d.t)));
            possible += 16 * spu::reads(in).count();
        }
    }
    CHECK_EQ(wrong, size_t(0));
    CHECK(needed * 2 < possible);
}

// The short forms give the same bytes as the instruction itself, as far as these are needed.
namespace {
size_t g_short_wrong = 0, g_short_forms = 0;
void random_registers(SPUContext& x, std::mt19937_64& rng, int k) {
    for (auto& r : x.gpr)
        for (int i = 0; i < 16; ++i) r.u8(i) = k % 3 == 0 ? uint8_t(rng()) : k % 3 == 1 ? uint8_t(rng() & 0x1F) : uint8_t(rng() & 1 ? 0xFF : 0);
}
void compare_short(const spu::Insn& in, const SPUContext& want, const SPUContext& got, uint32_t dest, unsigned need) {
    for (int i = 0; i < 16; ++i)
        if (need >> i & 1 && want.gpr[dest].u8(i) != got.gpr[dest].u8(i)) {
            if (g_short_wrong++ < 20) std::printf("  %s: byte %d\n", spu::disasm(in, 0).c_str(), i);
            return;
        }
}
template <Op O>
void check_short_form(uint8_t* ls) {
    constexpr spu::Narrow kind = spu::narrow(O);
    constexpr bool is_load = O == Op::lqd || O == Op::lqx || O == Op::lqa || O == Op::lqr;
    if constexpr (kind != spu::Narrow::no || is_load) {
        ++g_short_forms;
        std::mt19937_64 rng(uint64_t(O) + 5);
        for (int k = 0; k < 600; ++k) {
            const spu::Insn in = spu::decode(opcode(O) | (uint32_t(rng()) & 0x1FFFFF));
            if (in.op != O) continue;
            SPUContext a{};
            a.ls = ls;
            a.pc = 0x2000;
            random_registers(a, rng, k);
            SPUContext b = a;
            spu_execute(a, in);
            const uint32_t dest = spu::form(O) == spu::Form::RRR ? in.rc() : in.rt();
            if constexpr (is_load) {
                spusem::load_word<O, 0>(b, in);
                compare_short(in, a, b, dest, 0xF);
            } else if constexpr (kind == spu::Narrow::moved) {
                const unsigned need = 1u << (rng() & 3);
                const spu::Bytes from = spu::demand(in, spu::Bytes(need)).a;
                if (!from) continue;
                switch (std::countr_zero(unsigned(from)) / 4) {
                    case 0: spusem::first_moved<0>(b, in); break;
                    case 1: spusem::first_moved<1>(b, in); break;
                    case 2: spusem::first_moved<2>(b, in); break;
                    default: spusem::first_moved<3>(b, in);
                }
                compare_short(in, a, b, dest, need);
            } else {
                spusem::first<O>(b, in);
                compare_short(in, a, b, dest, kind == spu::Narrow::word ? 0xF : spu::by_bytes(O) ? 0x8 : 0xC);
            }
        }
    }
}
template <size_t... I>
void check_short_forms(uint8_t* ls, std::index_sequence<I...>) { (check_short_form<Op(I)>(ls), ...); }

template <Op Control, int Size>
void check_insert(uint8_t* ls, std::mt19937_64& rng) {
    const spu::Insn make{Control, opcode(Control) | 5u << 14 | 4u << 7 | 3u};           // $3 from $4, $5
    const spu::Insn put{Op::shufb, opcode(Op::shufb) | 9u << 21 | 7u << 14 | 6u << 7 | 3u};  // $9 from $6, $7
    for (int k = 0; k < 400; ++k) {
        SPUContext a{};
        a.ls = ls;
        random_registers(a, rng, k);
        SPUContext b = a;
        spu_execute(a, make);
        spu_execute(a, put);
        spusem::insert<Size>(b, put, spusem::place_of<Control>(b, make));
        compare_short(put, a, b, 9, 0xFFFF);
    }
}
template <int Size, bool Vector>
void check_rotated(uint8_t* ls, std::mt19937_64& rng) {
    const spu::Insn load{Op::lqx, opcode(Op::lqx) | 5u << 14 | 4u << 7 | 3u}, turn{Op::rotqby, opcode(Op::rotqby) | 6u << 14 | 3u << 7 | 8u};
    for (int k = 0; k < 400; ++k) {
        SPUContext a{};
        a.ls = ls;
        random_registers(a, rng, k);
        SPUContext b = a;
        spu_execute(a, load);
        spu_execute(a, turn);
        spusem::load_rotated<Size, Vector>(b, turn, spusem::place_of<Op::lqx>(b, load));
        compare_short(turn, a, b, 8, 0xFu & (0xFu << (4 - Size)));
    }
}
}  // namespace

TEST(spu_short_forms_match) {
    std::mt19937_64 rng(13);
    auto ls = std::make_unique<SpuLocalStore>();
    for (uint32_t i = 0; i < kSpuLsSize; i += 8) {
        const uint64_t v = rng();
        std::memcpy(ls->data + i, &v, 8);
    }
    check_short_forms(ls->data, std::make_index_sequence<size_t(Op::count)>{});
    check_insert<Op::cbx, 1>(ls->data, rng);
    check_insert<Op::chx, 2>(ls->data, rng);
    check_insert<Op::cwx, 4>(ls->data, rng);
    check_insert<Op::cdx, 8>(ls->data, rng);
    check_insert<Op::cbd, 1>(ls->data, rng);
    check_insert<Op::cwd, 4>(ls->data, rng);
    check_rotated<1, false>(ls->data, rng);
    check_rotated<2, false>(ls->data, rng);
    check_rotated<4, false>(ls->data, rng);
    check_rotated<4, true>(ls->data, rng);
    CHECK_EQ(g_short_wrong, size_t(0));
    CHECK(g_short_forms > 60);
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
    CHECK(read(caller.leave[3], 15) && read(caller.leave[3], 90) && read(caller.leave[3], 0) && read(caller.leave[3], 1));
    CHECK(!read(caller.leave[3], 20) && !read(caller.leave[3], 22));
    const auto function = flow.exits(part(code, 8, 6), 6);
    CHECK(read(function.leave[4], 22) && !read(function.leave[4], 21) && !read(function.leave[4], 23));  // the branch is taken
    CHECK(read(function.leave[5], 3) && read(function.leave[5], 21) && !read(function.leave[5], 22));    // the return
    CHECK(read(function.leave[5], 90) && !read(function.leave[5], 23));
    // Cut after its second instruction: the rest of the function follows.
    const auto cut = flow.exits(part(code, 8, 6), 2);
    CHECK(read(cut.next, 3) && read(cut.next, 21) && !read(cut.next, 22) && !read(cut.next, 15));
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
    CHECK(read(function.leave[2], 3) && !read(function.leave[2], 30));
}

// Of a word result only the word that is used counts, and the element that a shufb inserts.
TEST(spu_flow_follows_words) {
    const std::vector<uint8_t> code = bytes({
        imm(Op::il, 20, 1),                                        // 0
        imm(Op::il, 21, 2),                                        // 1
        rr(Op::cwx, 22, 1, 23),                                    // 2
        imm(Op::brz, 23, 3),                                       // 3  to 6
        rr(Op::a, 3, 20, 21),                                      // 4
        rr(Op::bi, 0, 0, 0),                                       // 5
        rr(Op::cwx, 22, 1, 23),                                    // 6
        rr(Op::shufb, 22, 20, 21) | 24u << 21,                     // 7  $20 into $21
        rr(Op::stqx, 24, 1, 23),                                   // 8
        rr(Op::stqx, 25, 1, 20),                                   // 9
        rr(Op::bi, 0, 0, 0),                                       // 10
    });
    recomp::SpuFlow flow;
    flow.add(code, {0});
    flow.solve();
    const auto block = flow.exits(part(code, 0, 6), 6);
    CHECK_EQ(recomp::words_of(block.leave[3], 20), 1u);
    CHECK_EQ(recomp::words_of(block.leave[3], 21), 15u);
    CHECK_EQ(recomp::words_of(block.leave[3], 22), 0u);
    CHECK_EQ(recomp::words_of(block.leave[3], 23), 1u);
}

// A function with variable arguments stores all registers that could hold one. What the function called
// before it left there is not an argument, and an abort in front of a function does not come back to it.
TEST(spu_flow_variable_arguments) {
    const auto store = [](int t, int slot) { return opcode(Op::stqd) | uint32_t(slot) << 14 | 1u << 7 | uint32_t(t); };
    const std::vector<uint8_t> code = bytes({
        imm(Op::brsl, 0, 5),      // 0  to 5
        imm(Op::il, 12, 1),       // 1  an argument
        imm(Op::brsl, 0, 8),      // 2  to 10
        rr(Op::bisl, 0, 50, 0),   // 3  the abort
        rr(Op::nop, 127, 0, 0),   // 4
        imm(Op::il, 11, 1),       // 5  the function before
        imm(Op::il, 13, 1),       // 6
        imm(Op::il, 14, 1),       // 7
        rr(Op::bi, 0, 0, 0),      // 8
        rr(Op::nop, 127, 0, 0),   // 9
        store(11, 4),             // 10
        store(12, 5),             // 11
        store(13, 6),             // 12
        store(14, 7),             // 13
        rr(Op::bi, 0, 0, 0),      // 14
    });
    recomp::SpuFlow flow;
    flow.add(code, {0});
    flow.solve();
    CHECK(read(flow.exits(part(code, 1, 2), 2).leave[1], 12));
    const auto function = flow.exits(part(code, 5, 4), 4);
    CHECK(!read(function.leave[3], 11) && !read(function.leave[3], 13) && !read(function.leave[3], 14));
    CHECK(read(function.leave[3], 3) && read(function.leave[3], 0) && read(function.leave[3], 90));
}
