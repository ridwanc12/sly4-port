// The register flow and the C++ emitter on small programs.
#include "check.h"

#include <filesystem>
#include <fstream>
#include <sstream>

#include "emit/ppu_emitter.h"
#include "emit/register_flow.h"

using namespace sly4;
using namespace sly4::recomp;

namespace {

constexpr uint32_t kCaller = 0x100, kCallee = 0x200;

RegSet gprs(std::initializer_list<int> list) {
    RegSet r;
    for (int i : list) r.gpr |= 1u << i;
    return r;
}

// A caller that writes r5, r11 and r31, calls, and returns r3 plus the registers of `after`.
std::vector<BlockSteps> caller(Step::Other other, RegSet after) {
    BlockSteps b{.start = kCaller};
    b.steps.push_back({.writes = gprs({5, 11, 31})});
    b.steps.push_back({.kind = Step::Barrier, .other = other, .target = kCallee});
    b.steps.push_back({.reads = after | gprs({3})});
    b.steps.push_back({.kind = Step::Leaves, .other = Step::Caller});
    return {b};
}

std::vector<BlockSteps> callee(RegSet reads) {
    BlockSteps b{.start = kCallee};
    b.steps.push_back({.reads = reads, .writes = gprs({3})});
    b.steps.push_back({.kind = Step::Leaves, .other = Step::Caller});
    return {b};
}

Step placed_call(Step::Other other, RegSet after, RegSet callee_reads) {
    RegisterFlow flow;
    std::vector<BlockSteps> blocks = caller(other, after);
    flow.add(kCaller, blocks);
    flow.add(kCallee, callee(callee_reads));
    flow.solve();
    flow.place(kCaller, blocks);
    return blocks[0].steps[1];
}

}  // namespace

TEST(register_flow_stores_what_the_callee_reads) {
    const Step s = placed_call(Step::Function, {}, gprs({5}));
    CHECK((s.store.gpr >> 5 & 1) == 1);
    CHECK((s.dead.gpr >> 11 & 1) == 1);
    CHECK((s.store.gpr >> 11 & 1) == 0);
    CHECK((s.store.gpr >> 31 & 1) == 1);  // a caller that is not known keeps values there
    CHECK((s.load.gpr >> 3 & 1) == 1);
}

TEST(register_flow_follows_code_outside_the_abi) {
    CHECK((placed_call(Step::Function, {}, gprs({11})).store.gpr >> 11 & 1) == 1);
    const Step s = placed_call(Step::Function, gprs({11}), {});  // read after the call
    CHECK((s.store.gpr >> 11 & 1) == 1);
    CHECK((s.load.gpr >> 11 & 1) == 1);
}

// A value that passes one call and is only read by the function called after it.
TEST(register_flow_follows_a_value_past_a_call) {
    constexpr uint32_t kNext = 0x300;
    RegisterFlow flow;
    std::vector<BlockSteps> blocks = caller(Step::Function, {});
    blocks[0].steps.insert(blocks[0].steps.begin() + 2, {.kind = Step::Barrier, .other = Step::Function, .target = kNext});
    std::vector<BlockSteps> next = callee(gprs({11}));
    next[0].start = kNext;
    flow.add(kCaller, blocks);
    flow.add(kCallee, callee({}));
    flow.add(kNext, next);
    flow.solve();
    flow.place(kCaller, blocks);
    CHECK((blocks[0].steps[1].store.gpr >> 11 & 1) == 1);
    CHECK((blocks[0].steps[1].dead.gpr >> 5 & 1) == 1);
}

TEST(register_flow_unknown_function_reads_its_arguments) {
    const Step s = placed_call(Step::Unknown, {}, {});
    CHECK((s.store.gpr >> 5 & 1) == 1);
    CHECK((s.dead.gpr >> 11 & 1) == 1);
}

// lbz r0,0(r3); cmpwi cr7,r0,2; bne cr7,-8; blr: ends when another thread writes the byte.
TEST(emitter_reads_memory_again_in_each_turn_of_a_loop) {
    constexpr uint32_t kCode = 0x10000, kData = 0x20000;
    GuestMemory mem;
    mem.reserve();
    mem.commit(kCode, 0x1000, Protection::ReadWrite);
    mem.commit(kData, 0x1000, Protection::ReadWrite);
    const uint32_t code[] = {0x88030000, 0x2F800002, 0x409EFFF8, 0x4E800020};
    for (uint32_t i = 0; i < 4; ++i) mem.write<uint32_t>(kCode + 4 * i, code[i]);
    mem.write<uint32_t>(kData, kCode);
    mem.write<uint32_t>(kData + 4, kData);
    LoadedImage img;
    img.toc = kData;
    img.entry_function = kCode;
    img.opd_start = kData;
    img.opd_end = kData + 8;
    img.sections.push_back({kCode, 0x10, 1, 6});
    img.sections.push_back({kData, 0x100, 1, 3});

    const Program prog = analyze(mem, img);
    EmitOptions opt;
    opt.out_dir = std::filesystem::temp_directory_path() / "sly4_test_emitter";
    EmitStats stats;
    std::string error;
    CHECK(emit_program(prog, mem, opt, stats, error));
    std::ostringstream text;
    text << std::ifstream(opt.out_dir / "ppu_0000.cpp").rdbuf();
    CHECK(text.str().find("SLY4_LOOP goto L_00010000;") != std::string::npos);
    std::filesystem::remove_all(opt.out_dir);
}
