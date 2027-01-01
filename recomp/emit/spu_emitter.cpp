#include "emit/spu_emitter.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>

#include "core/endian.h"
#include "loader/spu_elf.h"
#include "spu/spu_decoder.h"

namespace sly4::recomp {

using spu::Insn;
using spu::Op;

namespace {

constexpr size_t kBlocksPerFile = 400;
constexpr size_t kCutAfterWords = 32;

std::string block_name(size_t index) { return "b_" + std::to_string(index); }

// The target of a branch relative to the code itself, in words from the start of the block.
bool relative_target(const Insn& in, uint32_t word, int64_t& target) {
    constexpr uint32_t kMiddle = kSpuLsSize / 2;
    uint32_t t = 0;
    if (in.op == Op::bra || in.op == Op::brasl || !spu::direct_target(in, kMiddle, t)) return false;
    target = int64_t(word) + (int64_t(t) - kMiddle) / 4;
    return true;
}

// Instructions that read c.pc besides the ones that may leave the block.
bool reads_pc(Op op) { return op == Op::lqr || op == Op::stqr; }

using spu::RegSet;

// The registers an instruction names (some may be bits of an immediate: loading one too many
// costs nothing, the compiler drops it).
RegSet named(const Insn& in) {
    RegSet s;
    s.set(in.rt()).set(in.ra()).set(in.rb());
    if (spu::form(in.op) == spu::Form::RRR) s.set(in.rc());
    return s;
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

// The function runs the first `words` words; the entry checks the whole code, so that the rest of a
// cut block, a block of its own, is there too.
void write_block(std::ostream& o, const SpuCachedBlock& b, uint32_t words, size_t index, const SpuFlow& flow, SpuEmitStats& stats) {
    const std::string name = block_name(index);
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
        int64_t target = 0;
        if (in.op == Op::brsl || !relative_target(in, i, target) || target < 0 || target >= words) return false;
        target_word = uint32_t(target);
        return true;
    };
    bool loops = false;
    for (uint32_t i = 0, j; i < words; ++i) {
        const Insn in = spu::decode(load_be<uint32_t>(b.code.data() + 4 * i));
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
            dirty[i] = before[i] | spu::writes(in);
            if (inside(in, i, j) && (before[j] | dirty[i]) != before[j]) {
                before[j] |= dirty[i];
                changed |= j <= i;
            }
            if (spu::ends_block(in.op)) break;
            before[i + 1] |= dirty[i];
        }
    }
    // Only what somebody reads after the block goes back to the context.
    const SpuFlow::Exits exits = flow.exits(b.code, words);
    stats.unknown += !exits.known;
    const auto go_back = [&](const RegSet& changed, const RegSet& read) {
        const RegSet live = changed & read, dead = changed & ~read;
        stats.stored += live.count();
        stats.left_out += dead.count();
        return register_call("save", live) + (live.any() && dead.any() ? " " : "") + register_call("dead", dead);
    };
    // A register is loaded right before the first instruction that names it: all of them at the start
    // are more than the host has, and the compiler moves the rest to the stack and back. Where only
    // some of the ways to an instruction have loaded it, it is loaded at the start.
    RegSet early;
    std::vector<RegSet> load_before(words);
    for (bool again = true; again;) {
        again = false;
        std::vector<RegSet> always(words + 1, RegSet().set()), sometimes(words + 1);  // loaded on all ways, on some way
        always[0] = sometimes[0] = early;
        for (bool changed = true; changed;) {
            changed = false;
            const auto arrive = [&](uint32_t at, const RegSet& have, const RegSet& may) {
                const RegSet a = always[at] & have, m = sometimes[at] | may;
                changed |= a != always[at] || m != sometimes[at];
                always[at] = a;
                sometimes[at] = m;
            };
            for (uint32_t i = 0, j; i < words; ++i) {
                const Insn in = spu::decode(load_be<uint32_t>(b.code.data() + 4 * i));
                const RegSet have = always[i] | named(in), may = sometimes[i] | named(in);
                if (inside(in, i, j)) arrive(j, have, may);
                if (spu::ends_block(in.op)) break;
                arrive(i + 1, have, may);
            }
        }
        for (uint32_t i = 0; i < words; ++i) {
            const Insn in = spu::decode(load_be<uint32_t>(b.code.data() + 4 * i));
            load_before[i] = named(in) & ~always[i];
            // The same for one that the block writes back here, but changed on some of the ways only.
            if (const RegSet both = (load_before[i] & sometimes[i]) | (dirty[i] & exits.leave[i] & ~(always[i] | named(in))); both.any()) {
                early |= both;
                again = true;
            }
            if (spu::ends_block(in.op)) break;
        }
    }
    o << "SLY4_SPU_CC SpuStep " << name << "(uint8_t* __restrict ls, SPUContext& __restrict x, uint64_t n, uint32_t at) {\n    SpuStep st;\n"
      << "    SpuBlockState c(x, ls);\n    " << register_call("load", early) << "\n";
    if (loops) {
        char line[128];
        std::snprintf(line, sizeof(line), "    SpuBlockGuard guard(x, at >> 12, (at + %u) >> 12);\n", 4 * words - 1);
        o << line;
    }
    bool ended = false;
    for (uint32_t i = 0; i < words; ++i) {
        const uint32_t ip = 4 * i;
        const Insn in = spu::decode(load_be<uint32_t>(b.code.data() + 4 * i));
        char line[160];
        std::snprintf(line, sizeof(line), "    // %05X  %s\n", ip, spu::disasm(in, ip).c_str());
        if (labels.count(i)) o << "L_" << i << ":\n";
        o << line;
        if (load_before[i].any()) o << "    " << register_call("load", load_before[i]) << "\n";
        ++stats.instructions;
        const std::string save = in.op == Op::invalid  ? go_back(dirty[i], RegSet().set())  // for the report
                                 : spu::may_leave(in.op) ? go_back(dirty[i], exits.leave[i])
                                                         : "";
        uint32_t to = 0;
        const bool stays = inside(in, i, to);
        std::string stay;
        if (stays) {
            char text[128];
            std::snprintf(text, sizeof(text), "{ n += uint64_t(int64_t(%d)); goto L_%u; }", int(i) + 1 - int(to), to);
            stay = to <= i ? std::string("if (guard.again(x)) ") + text : std::string(text);
        }
        if (in.op == Op::invalid) {
            std::snprintf(line, sizeof(line), "    c.pc = at + 0x%Xu;\n", ip);
            o << line << "    " << save << "\n    return spu_block_stop(x, SpuStep::Invalid, n, " << i << ");\n";
            ended = true;
            break;
        }
        char call[96];
        std::snprintf(call, sizeof(call), "op<Op::%s>(c, Insn{Op::%s, 0x%08Xu})", spu::enum_name(in.op),
                      spu::enum_name(in.op), in.w);
        if (spu::ends_block(in.op)) {
            if (stays) {
                std::snprintf(line, sizeof(line), "    c.pc = at + 0x%Xu;\n    st = %s;\n", ip, call);
                o << line << "    " << stay << "\n";
            } else {
                std::snprintf(line, sizeof(line), "    c.pc = at + 0x%Xu;\n    st = %s;\n", ip, call);
                o << line;
            }
            o << "    " << save << "\n    SLY4_SPU_LEAVE(st, " << i << ");\n";
            ended = true;
            break;
        }
        if (stays) {
            std::snprintf(line, sizeof(line), "    c.pc = at + 0x%Xu;\n    if ((st = %s) != SpuStep::Ok) {\n        ", ip, call);
            o << line << stay << "\n        " << save << "\n        SLY4_SPU_LEAVE(st, " << i << ");\n    }\n";
            continue;
        }
        if (spu::may_leave(in.op)) {
            // Halts and channels that wait are rare; a branch may go either way.
            const bool rare = spu::form(in.op) != spu::Form::RI16 && !indirect_branch(in.op);
            std::snprintf(line, sizeof(line), "    c.pc = at + 0x%Xu;\n    if ((st = %s) != SpuStep::Ok) %s{\n        ", ip, call,
                          rare ? "[[unlikely]] " : "");
            o << line << save << "\n        SLY4_SPU_LEAVE(st, " << i << ");\n    }\n";
            continue;
        } else if (reads_pc(in.op)) {
            std::snprintf(line, sizeof(line), "    c.pc = at + 0x%Xu;\n    %s;\n", ip, call);
        } else {
            std::snprintf(line, sizeof(line), "    %s;\n", call);
        }
        o << line;
    }
    if (!ended) {  // the block was cut (size limit or end of local store): go on from there
        char line[128];
        o << "    " << go_back(dirty[words - 1], exits.next) << "\n";
        std::snprintf(line, sizeof(line), "    c.pc = (at + 0x%Xu) & kSpuLsMask;\n    SLY4_SPU_LEAVE(SpuStep::Branch, %u);\n",
                      4 * words, words - 1);
        o << line;
    }
    o << "    (void)st;\n}\n\n";
}

}  // namespace

bool emit_spu_blocks(const std::vector<SpuCachedBlock>& in_blocks, const std::string& out_dir, const SpuFlow& flow,
                     SpuEmitStats& stats, std::string& error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    if (ec) {
        error = "cannot create " + out_dir;
        return false;
    }
    // Each code once, in the order given.
    std::vector<SpuCachedBlock> blocks;
    std::unordered_map<uint64_t, std::vector<size_t>> by_hash;  // of the whole code, from its end
    const auto step = [](uint64_t h, uint32_t word) { return ((h ^ word) * 0x9E3779B97F4A7C15ull) ^ (h >> 29); };
    const auto word_at = [](const std::vector<uint8_t>& code, size_t i) { return load_be<uint32_t>(code.data() + 4 * i); };
    const auto known = [&](uint64_t h, const uint8_t* code, size_t bytes) {
        if (const auto it = by_hash.find(h); it != by_hash.end())
            for (size_t i : it->second)
                if (blocks[i].code.size() == bytes && std::memcmp(blocks[i].code.data(), code, bytes) == 0) return true;
        return false;
    };
    for (const SpuCachedBlock& b : in_blocks) {
        uint64_t h = 0;
        for (size_t i = b.code.size() / 4; i-- > 0;) h = step(h, word_at(b.code, i));
        if (known(h, b.code.data(), b.code.size())) continue;
        by_hash[h].push_back(blocks.size());
        blocks.push_back(b);
    }
    // Blocks that start inside one another repeat its tail: a long block ends where the rest of it
    // is a block of its own, and the run goes on there.
    std::vector<uint32_t> run_words(blocks.size());
    for (size_t b = 0; b < blocks.size(); ++b) {
        const std::vector<uint8_t>& code = blocks[b].code;
        const size_t words = code.size() / 4;
        // A loop stays whole: no cut between a backward branch and its target.
        std::vector<bool> in_loop(words + 1);
        for (uint32_t i = 0; i < words; ++i) {
            int64_t target = 0;
            const Insn in = spu::decode(word_at(code, i));
            if (in.op == Op::brsl || !relative_target(in, i, target) || target < 0 || target > i) continue;
            for (size_t k = size_t(target) + 1; k <= i; ++k) in_loop[k] = true;
        }
        run_words[b] = uint32_t(words);
        uint64_t h = 0;
        for (size_t i = words; i-- > kCutAfterWords;) {
            h = step(h, word_at(code, i));
            if (!in_loop[i] && known(h, code.data() + 4 * i, code.size() - 4 * i)) run_words[b] = uint32_t(i);
        }
    }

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
        for (size_t i = first; i < last; ++i) write_block(o, blocks[i], run_words[i], i, flow, stats);
        o << "const SpuBlockEntry kBlocks[] = {\n";
        for (size_t i = first; i < last; ++i) {
            const std::string bn = block_name(i);
            o << "    {" << blocks[i].code.size() << ", c" << bn.substr(1) << ", &" << bn << "},\n";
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
                       uint32_t entry, std::vector<SpuCachedBlock>& out, SpuFlow& flow) {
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
    flow.add(std::vector<uint8_t>(ls, ls + kSpuLsSize), std::vector<uint32_t>(entries.begin(), entries.end()));
    for (uint32_t pc : entries) {
        SpuCachedBlock b;
        b.pc = pc;
        b.code.assign(ls + pc, ls + pc + spu_block_size(ls, pc));
        out.push_back(std::move(b));
    }
}

void spu_blocks_in_file(const std::vector<uint8_t>& file, const std::vector<SpuCachedBlock>& known,
                        std::vector<SpuCachedBlock>& out, SpuFlow& flow) {
    constexpr size_t kKey = 16, kGap = 2048;
    const size_t end = file.size() & ~size_t(3);
    const auto start_of = [](const uint8_t* p) { return std::string_view(reinterpret_cast<const char*>(p), kKey); };
    std::unordered_map<std::string_view, std::vector<const SpuCachedBlock*>> by_start;
    for (const SpuCachedBlock& b : known)
        if (b.code.size() >= kKey) by_start[start_of(b.code.data())].push_back(&b);
    // Where the known code is. Parts close to each other belong together.
    std::vector<std::pair<size_t, size_t>> programs;
    for (size_t at = 0; at + kKey <= end; at += 4) {
        const auto it = by_start.find(start_of(file.data() + at));
        if (it == by_start.end()) continue;
        for (const SpuCachedBlock* b : it->second) {
            if (at + b->code.size() > end || std::memcmp(file.data() + at, b->code.data(), b->code.size()) != 0) continue;
            if (programs.empty() || at > programs.back().second + kGap) programs.emplace_back(at, at);
            programs.back().second = std::max(programs.back().second, at + b->code.size());
        }
    }
    const auto decode = [&](size_t at) { return spu::decode(load_be<uint32_t>(file.data() + at)); };
    std::vector<uint32_t> starts;
    for (const auto& [lo, hi] : programs) {
        std::set<size_t> entries;
        const auto padding = [&](size_t at) { return decode(at).op == Op::lnop || decode(at).op == Op::nop; };
        for (size_t at = lo; at < hi; at += 4) {
            const Insn in = decode(at);
            // Targets of computed jumps: where another program with the same code was entered, and
            // code that padding aligns to 64 bytes.
            if ((at + kKey <= end && by_start.count(start_of(file.data() + at))) || (at > lo && at % 64 == 0 && padding(at - 4)))
                entries.insert(at);
            int64_t target = 0;
            if (relative_target(in, 0, target)) {
                target = int64_t(at) + 4 * target;
                if (target >= int64_t(lo) && target < int64_t(hi)) entries.insert(size_t(target));
            }
            const bool call = in.op == Op::brsl || in.op == Op::brasl || in.op == Op::bisl;
            if ((call || spu::ends_block(in.op)) && in.op != Op::invalid && at + 4 < hi) {
                entries.insert(at + 4);
                size_t next = at + 4;
                while (next < hi && padding(next)) next += 4;
                if (!call && next < hi) entries.insert(next);  // a function
            }
        }
        for (size_t at : entries) {
            if (decode(at).op == Op::invalid) continue;
            starts.push_back(uint32_t(at));
            size_t to = at;
            while (to < end && to - at < kSpuMaxBlockWords * 4) {
                to += 4;
                if (spu::ends_block(decode(to - 4).op)) break;
            }
            SpuCachedBlock b;
            b.code.assign(file.begin() + ptrdiff_t(at), file.begin() + ptrdiff_t(to));
            out.push_back(std::move(b));
        }
    }
    // The parts of a complete program have other distances in the file than in local store.
    constexpr uint8_t kElf[] = {0x7F, 'E', 'L', 'F', 1, 2, 1};
    for (auto at = file.begin() + 1; (at = std::search(at, file.end(), std::begin(kElf), std::end(kElf))) != file.end(); ++at) {
        const uint32_t base = uint32_t(at - file.begin());
        SpuImage img;
        std::string error;
        if (!parse_spu_elf(file.data() + base, file.size() - base, img, error)) continue;
        std::vector<uint8_t> ls(kSpuLsSize);
        load_spu_segments(file.data() + base, img, ls.data());
        std::vector<uint32_t> inside;
        const auto move = [&](uint32_t start) {
            for (const SpuSegment& s : img.segments)
                if (start - base - s.offset < s.file_size) return inside.push_back(start - base - s.offset + s.vaddr), true;
            return false;
        };
        starts.erase(std::remove_if(starts.begin(), starts.end(), move), starts.end());
        flow.add(ls, inside);
    }
    flow.add(file, starts);
}

}  // namespace sly4::recomp
