#include "emit/spu_emitter.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>

#include "core/endian.h"
#include "spu/spu_decoder.h"

namespace sly4::recomp {

using spu::Insn;
using spu::Op;

namespace {

constexpr size_t kBlocksPerFile = 400;
constexpr size_t kCutAfterBytes = 32 * 4, kCutMatchBytes = 32;

std::string block_name(uint32_t pc, size_t index) {
    char b[32];
    std::snprintf(b, sizeof(b), "b_%05X_%zu", pc, index);
    return b;
}

// Instructions that read c.pc besides the ones that may leave the block.
bool reads_pc(Op op) { return op == Op::lqr || op == Op::stqr; }

using RegSet = std::bitset<128>;

// The registers an instruction names (some may be bits of an immediate: loading one too many
// costs nothing, the compiler drops it).
RegSet named(const Insn& in) {
    RegSet s;
    s.set(in.rt()).set(in.ra()).set(in.rb());
    if (spu::form(in.op) == spu::Form::RRR) s.set(in.rc());
    return s;
}
// The register an instruction may write.
RegSet written(const Insn& in) {
    RegSet s;
    switch (in.op) {
        case Op::stqd: case Op::stqx: case Op::stqa: case Op::stqr:
        case Op::br: case Op::bra: case Op::brz: case Op::brnz: case Op::brhz: case Op::brhnz:
        case Op::bi: case Op::iret: case Op::biz: case Op::binz: case Op::bihz: case Op::bihnz:
        case Op::hbr: case Op::hbra: case Op::hbrr: case Op::nop: case Op::lnop: case Op::sync: case Op::dsync:
        case Op::stop: case Op::stopd: case Op::wrch: case Op::mtspr: case Op::fscrwr: case Op::invalid:
        case Op::heq: case Op::heqi: case Op::hgt: case Op::hgti: case Op::hlgt: case Op::hlgti:
            return s;
        default: return s.set(spu::form(in.op) == spu::Form::RRR ? in.rc() : in.rt());
    }
}
bool indirect_branch(Op op) {
    return op == Op::biz || op == Op::binz || op == Op::bihz || op == Op::bihnz || op == Op::bisl || op == Op::bisled;
}
std::string register_call(const char* what, const RegSet& s) {
    if (s.none()) return "";
    std::string t = std::string("c.") + what + "<";
    for (int r = 0; r < 128; ++r)
        if (s[size_t(r)]) t += std::to_string(r) + ",";
    t.back() = '>';
    return t + "();";
}

void write_block(std::ostream& o, const SpuCachedBlock& b, size_t index, SpuEmitStats& stats) {
    const std::string name = block_name(b.pc, index);
    const uint32_t words = uint32_t(b.code.size() / 4);
    o << "alignas(16) const uint8_t c" << name.substr(1) << "[] = {";
    for (size_t i = 0; i < b.code.size(); ++i) {
        if (i % 16 == 0) o << "\n    ";
        char h[8];
        std::snprintf(h, sizeof(h), "0x%02X,", b.code[i]);
        o << h;
    }
    o << "\n};\n";
    // Branches to another instruction of the block stay in the function. Going back asks
    // spu_block_again first, as the block could be rewritten or an interrupt be due.
    // The local store is not part of the context: __restrict keeps registers in host
    // registers across stores.
    std::set<uint32_t> labels;
    const auto inside = [&](const Insn& in, uint32_t i, uint32_t& target_word) {
        uint32_t target = 0;
        if (in.op == Op::brsl || !spu::direct_target(in, b.pc + 4 * i, target)) return false;
        if (target < b.pc || target >= b.pc + 4 * words) return false;
        target_word = (target - b.pc) / 4;
        return true;
    };
    bool loops = false;
    RegSet used;
    for (uint32_t i = 0, j; i < words; ++i) {
        const Insn in = spu::decode(load_be<uint32_t>(b.code.data() + 4 * i));
        used |= named(in);
        if (inside(in, i, j)) {
            labels.insert(j);
            loops |= j <= i;
        }
        if (spu::ends_block(in.op)) break;
    }
    // dirty[i]: the registers that may have changed when the block leaves after instruction i.
    std::vector<RegSet> dirty(words), before(words + 1);
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t i = 0, j; i < words; ++i) {
            const Insn in = spu::decode(load_be<uint32_t>(b.code.data() + 4 * i));
            dirty[i] = before[i] | written(in);
            if (inside(in, i, j) && (before[j] | dirty[i]) != before[j]) {
                before[j] |= dirty[i];
                changed |= j <= i;
            }
            if (spu::ends_block(in.op)) break;
            before[i + 1] |= dirty[i];
        }
    }
    o << "SLY4_SPU_CC SpuStep " << name << "(uint8_t* __restrict ls, SPUContext& __restrict x, uint64_t n) {\n    SpuStep st;\n"
      << "    SpuBlockState c(x, ls);\n    " << register_call("load", used) << "\n";
    if (loops) {
        char line[128];
        std::snprintf(line, sizeof(line), "    SpuBlockGuard guard(x, %u, %u);\n", b.pc >> 12, (b.pc + 4 * words - 1) >> 12);
        o << line;
    }
    bool ended = false;
    for (uint32_t i = 0; i < words; ++i) {
        const uint32_t ip = b.pc + 4 * i;
        const Insn in = spu::decode(load_be<uint32_t>(b.code.data() + 4 * i));
        char line[160];
        std::snprintf(line, sizeof(line), "    // %05X  %s\n", ip, spu::disasm(in, ip).c_str());
        if (labels.count(i)) o << "L_" << i << ":\n";
        o << line;
        ++stats.instructions;
        const std::string save = register_call("save", dirty[i]);
        uint32_t to = 0;
        const bool stays = inside(in, i, to);
        std::string stay;
        if (stays) {
            char text[128];
            std::snprintf(text, sizeof(text), "{ n += uint64_t(int64_t(%d)); goto L_%u; }", int(i) + 1 - int(to), to);
            stay = to <= i ? std::string("if (guard.again(x)) ") + text : std::string(text);
        }
        if (in.op == Op::invalid) {
            std::snprintf(line, sizeof(line), "    c.pc = 0x%05Xu;\n", ip);
            o << line << "    " << save << "\n    return spu_block_stop(x, SpuStep::Invalid, n, " << i << ");\n";
            ended = true;
            break;
        }
        char call[96];
        std::snprintf(call, sizeof(call), "op<Op::%s>(c, Insn{Op::%s, 0x%08Xu})", spu::enum_name(in.op),
                      spu::enum_name(in.op), in.w);
        if (spu::ends_block(in.op)) {
            if (stays) {
                std::snprintf(line, sizeof(line), "    c.pc = 0x%05Xu;\n    st = %s;\n", ip, call);
                o << line << "    " << stay << "\n";
            } else {
                std::snprintf(line, sizeof(line), "    c.pc = 0x%05Xu;\n    st = %s;\n", ip, call);
                o << line;
            }
            o << "    " << save << "\n    SLY4_SPU_LEAVE(st, " << i << ");\n";
            ended = true;
            break;
        }
        if (stays) {
            std::snprintf(line, sizeof(line), "    c.pc = 0x%05Xu;\n    if ((st = %s) != SpuStep::Ok) {\n        ", ip, call);
            o << line << stay << "\n        " << save << "\n        SLY4_SPU_LEAVE(st, " << i << ");\n    }\n";
            continue;
        }
        if (spu::may_leave(in.op)) {
            // Halts and channels that wait are rare; a branch may go either way.
            const bool rare = spu::form(in.op) != spu::Form::RI16 && !indirect_branch(in.op);
            std::snprintf(line, sizeof(line), "    c.pc = 0x%05Xu;\n    if ((st = %s) != SpuStep::Ok) %s{\n        ", ip, call,
                          rare ? "[[unlikely]] " : "");
            o << line << save << "\n        SLY4_SPU_LEAVE(st, " << i << ");\n    }\n";
            continue;
        } else if (reads_pc(in.op)) {
            std::snprintf(line, sizeof(line), "    c.pc = 0x%05Xu;\n    %s;\n", ip, call);
        } else {
            std::snprintf(line, sizeof(line), "    %s;\n", call);
        }
        o << line;
    }
    if (!ended) {  // the block was cut (size limit or end of local store): go on from there
        char line[128];
        o << "    " << register_call("save", dirty[words - 1]) << "\n";
        std::snprintf(line, sizeof(line), "    c.pc = 0x%05Xu;\n    SLY4_SPU_LEAVE(SpuStep::Branch, %u);\n",
                      (b.pc + 4 * words) & (kSpuLsSize - 1), words - 1);
        o << line;
    }
    o << "    (void)st;\n}\n\n";
}

}  // namespace

bool emit_spu_blocks(const std::vector<SpuCachedBlock>& in_blocks, const std::string& out_dir, SpuEmitStats& stats,
                     std::string& error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    if (ec) {
        error = "não foi possível criar " + out_dir;
        return false;
    }
    // Same order on every run: by address, then by code.
    // Blocks that start inside one another repeat its tail: a long block ends where the next one
    // with the same code begins, and the run goes on there.
    std::map<std::pair<uint32_t, std::string>, const SpuCachedBlock*> starts;
    const auto key = [](uint32_t pc, const uint8_t* code) {
        return std::make_pair(pc, std::string(reinterpret_cast<const char*>(code), kCutMatchBytes));
    };
    for (const SpuCachedBlock& b : in_blocks)
        if (b.code.size() >= kCutMatchBytes) starts.emplace(key(b.pc, b.code.data()), &b);
    std::vector<SpuCachedBlock> cut(in_blocks.begin(), in_blocks.end());
    for (SpuCachedBlock& b : cut) {
        // A loop stays whole: no cut between a backward branch and its target.
        std::vector<bool> in_loop(b.code.size() / 4 + 1);
        for (uint32_t i = 0; i < b.code.size() / 4; ++i) {
            uint32_t target = 0;
            const Insn in = spu::decode(load_be<uint32_t>(b.code.data() + 4 * i));
            if (in.op == Op::brsl || !spu::direct_target(in, b.pc + 4 * i, target)) continue;
            if (target < b.pc || target > b.pc + 4 * i) continue;
            for (uint32_t k = (target - b.pc) / 4 + 1; k <= i; ++k) in_loop[k] = true;
        }
        for (size_t at = kCutAfterBytes; at + kCutMatchBytes <= b.code.size(); at += 4)
            if (!in_loop[at / 4] && starts.count(key(b.pc + uint32_t(at), b.code.data() + at))) {
                b.code.resize(at);
                break;
            }
    }
    std::vector<const SpuCachedBlock*> blocks;
    for (const SpuCachedBlock& b : cut) blocks.push_back(&b);
    std::sort(blocks.begin(), blocks.end(), [](const SpuCachedBlock* a, const SpuCachedBlock* b) {
        return a->pc != b->pc ? a->pc < b->pc : a->code < b->code;
    });
    blocks.erase(std::unique(blocks.begin(), blocks.end(),
                             [](const SpuCachedBlock* a, const SpuCachedBlock* b) {
                                 return a->pc == b->pc && a->code == b->code;
                             }),
                 blocks.end());

    std::vector<std::string> sources;
    size_t files = 0;
    for (size_t first = 0; first < blocks.size(); first += kBlocksPerFile, ++files) {
        char name[32];
        std::snprintf(name, sizeof(name), "spu_%04zu.cpp", files);
        std::ofstream o(fs::path(out_dir) / name);
        o << "// Generated by sly4_recomp spu-emit from SPU code of the user's game. Do not edit; not for "
             "distribution.\n#include \"cpu/spu_blocks.h\"\n\nnamespace sly4::spugen {\n\nusing namespace sly4;\n"
             "using namespace sly4::spusem;\n\nnamespace {\n\n";
        const size_t last = std::min(blocks.size(), first + kBlocksPerFile);
        for (size_t i = first; i < last; ++i) write_block(o, *blocks[i], i, stats);
        o << "const SpuBlockEntry kBlocks[] = {\n";
        for (size_t i = first; i < last; ++i) {
            const std::string bn = block_name(blocks[i]->pc, i);
            char line[128];
            std::snprintf(line, sizeof(line), "    {0x%05Xu, %zu, c%s, &%s},\n", blocks[i]->pc, blocks[i]->code.size(),
                          bn.substr(1).c_str(), bn.c_str());
            o << line;
        }
        o << "};\n\n}  // namespace\n\nvoid register_spu_blocks_" << files << "() { spu_register_blocks(kBlocks, "
          << last - first << "); }\n\n}  // namespace sly4::spugen\n";
        sources.push_back(name);
    }
    {
        std::ofstream t(fs::path(out_dir) / "table.cpp");
        t << "// Generated by sly4_recomp spu-emit. Do not edit.\nnamespace sly4::spugen {\n\n";
        for (size_t i = 0; i < files; ++i) t << "void register_spu_blocks_" << i << "();\n";
        t << "\n}  // namespace sly4::spugen\n\nnamespace sly4::gen {\n\nvoid register_spu_blocks() {\n";
        for (size_t i = 0; i < files; ++i) t << "    spugen::register_spu_blocks_" << i << "();\n";
        t << "}\n\n}  // namespace sly4::gen\n";
        sources.push_back("table.cpp");
    }
    {
        std::ofstream s(fs::path(out_dir) / "sources.cmake");
        s << "# Generated by sly4_recomp spu-emit.\nset(SLY4_GEN_SOURCES\n";
        for (const auto& n : sources) s << "    ${CMAKE_CURRENT_LIST_DIR}/" << n << "\n";
        s << ")\n";
    }
    stats.blocks = blocks.size();
    stats.files = sources.size();
    return true;
}

void spu_static_blocks(const uint8_t* ls, const std::vector<std::pair<uint32_t, uint32_t>>& code_ranges,
                       uint32_t entry, std::vector<SpuCachedBlock>& out) {
    auto in_code = [&](uint32_t a) {
        for (const auto& [lo, hi] : code_ranges)
            if (a >= lo && a < hi) return true;
        return false;
    };
    std::set<uint32_t> entries;
    if (in_code(entry)) entries.insert(entry);
    for (const auto& [lo, hi] : code_ranges) {
        for (uint32_t ip = lo; ip + 4 <= hi; ip += 4) {
            const Insn in = spu::decode(load_be<uint32_t>(ls + ip));
            uint32_t target;
            if (spu::direct_target(in, ip, target) && in_code(target)) entries.insert(target);
            const bool call = in.op == Op::brsl || in.op == Op::brasl || in.op == Op::bisl;
            if ((call || spu::ends_block(in.op)) && in.op != Op::invalid && in_code(ip + 4) &&
                spu::decode(load_be<uint32_t>(ls + ip + 4)).op != Op::invalid)
                entries.insert(ip + 4);
        }
    }
    for (uint32_t pc : entries) {
        SpuCachedBlock b;
        b.pc = pc;
        b.code.assign(ls + pc, ls + pc + spu_block_size(ls, pc));
        out.push_back(std::move(b));
    }
}

}  // namespace sly4::recomp
