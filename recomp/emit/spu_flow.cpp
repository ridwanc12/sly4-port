#include "emit/spu_flow.h"

#include <algorithm>
#include <cstring>

#include "core/endian.h"
#include "cpu/spu_context.h"

namespace sly4::recomp {

using spu::Insn;
using spu::Op;
using spu::RegSet;

namespace {

constexpr int kResults = 11;  // $0, $1 and results
constexpr int kKept = 80;     // a function gives the registers from here on back as they were

bool conditional(Op op) { return op == Op::brz || op == Op::brnz || op == Op::brhz || op == Op::brhnz; }
bool conditional_indirect(Op op) { return op == Op::biz || op == Op::binz || op == Op::bihz || op == Op::bihnz; }
bool call(Op op) { return op == Op::brsl || op == Op::brasl || op == Op::bisl || op == Op::bisled; }
bool returns(const Insn& in) { return (in.op == Op::bi || conditional_indirect(in.op)) && in.ra() == 0; }
// The code after the instruction can run, in the same function.
bool goes_on(Op op) { return call(op) || !spu::ends_block(op); }

}  // namespace

void SpuFlow::add(const std::vector<uint8_t>& code, const std::vector<uint32_t>& starts) {
    Program p;
    p.code = code;
    const uint32_t words = uint32_t(code.size() / 4);
    p.node_at.assign(words, -1);
    std::vector<uint32_t> work;
    const auto reach = [&](int64_t word) {
        if (code.size() == kSpuLsSize) word &= kSpuLsSize / 4 - 1;  // addresses go round in local store
        if (word < 0 || word >= int64_t(words)) return -1;
        int32_t& at = p.node_at[size_t(word)];
        if (at < 0) {
            at = int32_t(p.nodes.size());
            Node n;
            n.word = uint32_t(word);
            n.insn = spu::decode(load_be<uint32_t>(code.data() + 4 * size_t(word)));
            p.nodes.push_back(std::move(n));
            work.push_back(uint32_t(at));
        }
        return at;
    };
    for (uint32_t s : starts) reach(s / 4);
    while (!work.empty()) {
        const uint32_t i = work.back();
        work.pop_back();
        const Insn in = p.nodes[i].insn;
        const int64_t word = p.nodes[i].word;
        if (in.op == Op::invalid) continue;
        if (goes_on(in.op)) {
            const int32_t next = reach(word + 1);
            p.nodes[i].next = next;
        }
        if (in.op == Op::br || in.op == Op::brsl || conditional(in.op)) {
            const int32_t target = reach(word + in.i16());
            p.nodes[i].target = target;
            if (in.op == Op::brsl && target >= 0 && target != p.nodes[i].next) p.function_at.emplace(target, uint32_t(p.function_at.size()));
        }
    }
    // Which functions does each return end? Found by a walk through each function, past its calls.
    std::vector<uint32_t> seen(p.nodes.size(), ~0u);
    for (const auto& [first, function] : p.function_at) {
        work.assign(1, uint32_t(first));
        while (!work.empty()) {
            const uint32_t i = work.back();
            work.pop_back();
            if (seen[i] == function) continue;
            seen[i] = function;
            Node& n = p.nodes[i];
            if (returns(n.insn)) n.functions.push_back(function);
            if (n.next >= 0) work.push_back(uint32_t(n.next));
            if (n.target >= 0 && n.insn.op != Op::brsl) work.push_back(uint32_t(n.target));
        }
    }
    p.after.resize(p.function_at.size());
    programs_.push_back(std::move(p));
}

RegSet SpuFlow::after_return(const Program& p, const Node& n) const {
    RegSet s = outside_;
    for (uint32_t f : n.functions) s |= p.after[f];
    return s;
}

// What is read after the block was left by this instruction: behind a branch that is taken, or after
// one that had to wait and runs again.
SpuFlow::Live SpuFlow::left(const Program& p, const Node& n) const {
    Live unknown;
    unknown.passed.set();
    const Live next = n.next >= 0 ? p.nodes[size_t(n.next)].in : unknown;
    const Live target = n.target >= 0 ? p.nodes[size_t(n.target)].in : unknown;
    const Op op = n.insn.op;
    if (op == Op::br || conditional(op)) return target;
    if (op == Op::brsl) {
        if (n.target == n.next) return next;
        Live l = target;
        return l |= next;
    }
    if (returns(n.insn)) return {{}, after_return(p, n), {}};
    if (op == Op::invalid) return {};  // data that looked like code, or the end of the game
    if (op == Op::bi || conditional_indirect(op) || op == Op::bra || op == Op::iret || op == Op::stop || op == Op::stopd) return unknown;
    if (call(op)) {
        Live l = next;
        return l |= unknown;
    }
    Live l = next;
    return l |= n.in;
}

void SpuFlow::solve() {
    for (int r = 0; r < kResults; ++r) outside_.set(size_t(r));
    for (int r = kKept; r < 128; ++r) outside_.set(size_t(r));
    // Nodes in the order of the code, so that a pass from the end settles most of them at once.
    std::vector<std::vector<uint32_t>> order(programs_.size());
    for (size_t k = 0; k < programs_.size(); ++k)
        for (size_t w = programs_[k].node_at.size(); w-- > 0;)
            if (programs_[k].node_at[w] >= 0) order[k].push_back(uint32_t(programs_[k].node_at[w]));
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t k = 0; k < programs_.size(); ++k) {
            Program& p = programs_[k];
            for (uint32_t i : order[k]) {
                Node& n = p.nodes[i];
                Live l = left(p, n);
                // Other instructions than an unconditional branch also go on, or only go on.
                if (n.next >= 0 && (conditional(n.insn.op) || conditional_indirect(n.insn.op))) l |= p.nodes[size_t(n.next)].in;
                const RegSet kills = ~spu::writes(n.insn);
                l.direct &= kills;
                l.returned &= kills;
                l.passed &= kills;
                l.direct |= spu::reads(n.insn);
                l |= n.in;
                if (l == n.in) continue;
                n.in = l;
                changed = true;
            }
            for (const Node& n : p.nodes) {
                if (!call(n.insn.op) || n.next < 0 || n.target == n.next) continue;
                const bool known = n.insn.op == Op::brsl && n.target >= 0;
                const Live& next = p.nodes[size_t(n.next)].in;
                const RegSet read = known ? next.direct | next.returned : next.direct;
                RegSet& after = known ? p.after[p.function_at.at(n.target)] : outside_;
                if ((after | read) == after) continue;
                after |= read;
                changed = true;
            }
        }
    }
    places_.clear();
    for (size_t k = 0; k < programs_.size(); ++k)
        for (size_t i = 0; i < programs_[k].nodes.size(); ++i)
            places_[programs_[k].nodes[i].insn.w].emplace_back(uint32_t(k), uint32_t(i));
}

SpuFlow::Exits SpuFlow::exits(const std::vector<uint8_t>& block, uint32_t words) const {
    Exits e;
    e.leave.resize(words);
    if (const auto it = places_.find(load_be<uint32_t>(block.data())); it != places_.end()) {
        for (const auto& [k, first] : it->second) {
            const Program& p = programs_[k];
            const size_t at = p.nodes[first].word;
            if (4 * at + block.size() > p.code.size() || std::memcmp(p.code.data() + 4 * at, block.data(), block.size()) != 0) continue;
            e.known = true;
            for (uint32_t i = 0; i < words; ++i) {
                const int32_t n = p.node_at[at + i];
                if (n < 0) break;  // never reached: behind a branch that is always taken
                e.leave[i] |= left(p, p.nodes[size_t(n)]).all();
            }
            if (const int32_t n = at + words < p.node_at.size() ? p.node_at[at + words] : -1; n >= 0) e.next |= p.nodes[size_t(n)].in.all();
            else e.next.set();
        }
    }
    if (!e.known) {
        for (RegSet& s : e.leave) s.set();
        e.next.set();
    }
    return e;
}

}  // namespace sly4::recomp
