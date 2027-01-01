#include "emit/spu_flow.h"

#include <algorithm>
#include <cstring>

#include "core/endian.h"
#include "cpu/spu_context.h"

namespace sly4::recomp {

using spu::Insn;
using spu::Op;

namespace {

// What a function leaves for callers that are not known: the return address, the stack, a result, and
// the registers that it gives back as they were. Results in more registers only come with known calls.
bool for_any_caller(int r) { return r == 0 || r == 1 || r == 3 || r == 4 || r >= 80; }
constexpr uint32_t kArgumentRun = 4;  // so many registers in a row on the stack are arguments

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
    std::vector<int32_t> entries;  // where the code can arrive from somewhere else than the word before
    for (uint32_t s : starts) entries.push_back(reach(s / 4));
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
    for (uint32_t word = 0, run = 0; word < words; ++word) {
        const int32_t i = p.node_at[word];
        const auto stores = [&](int32_t k) {
            return k >= 0 && p.nodes[size_t(k)].insn.op == Op::stqd && p.nodes[size_t(k)].insn.ra() == 1 && p.nodes[size_t(k)].insn.rt() < 80;
        };
        if (!stores(i)) {
            run = 0;
            continue;
        }
        const Insn& in = p.nodes[size_t(i)].insn;
        const Insn& before = p.nodes[size_t(run ? p.node_at[word - 1] : i)].insn;
        run = run && in.rt() == before.rt() + 1 && in.i10() == before.i10() + 1 ? run + 1 : 1;
        for (uint32_t k = 0; run >= kArgumentRun && k < run; ++k) p.nodes[size_t(p.node_at[word - k])].stores_argument = true;
    }
    for (const Node& n : p.nodes) {
        entries.push_back(n.target);
        if (spu::may_leave(n.insn.op)) entries.push_back(n.next);
    }
    std::vector<bool> entry(p.nodes.size());
    for (int32_t i : entries)
        if (i >= 0) entry[size_t(i)] = true;
    for (Node& n : p.nodes) {
        if (n.insn.op != Op::shufb) continue;
        for (int32_t i = p.node_at[n.word]; !entry[size_t(i)];) {
            const uint32_t word = p.nodes[size_t(i)].word;
            if (word == 0 || (i = p.node_at[word - 1]) < 0) break;
            const Insn& before = p.nodes[size_t(i)].insn;
            if (!spu::writes(before)[n.insn.rt()]) continue;
            n.inserts = spu::inserted_size(before.op);
            break;
        }
    }
    p.after.resize(p.function_at.size());
    programs_.push_back(std::move(p));
}

Words SpuFlow::after_return(const Program& p, const Node& n) const {
    Words s = outside_;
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
    if (returns(n.insn)) return {{}, after_return(p, n), {}, {}};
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
    for (int r = 0; r < 128; ++r)
        if (for_any_caller(r)) add_words(outside_, size_t(r), 15);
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
                const Insn& in = n.insn;
                unsigned result = 0;
                if (spu::writes(in).any()) {
                    const size_t dest = spu::form(in.op) == spu::Form::RRR ? in.rc() : in.rt();
                    result = words_of(l.all(), dest);
                    for (size_t w = 4 * dest; w < 4 * dest + 4; ++w) l.direct.reset(w), l.returned.reset(w), l.passed.reset(w), l.arguments.reset(w);
                }
                const spu::Demand d = n.inserts ? spu::insertion_demand(n.inserts, bytes_of(result)) : spu::demand(in, bytes_of(result));
                add_words(l.direct, in.ra(), words_with(d.a));
                add_words(l.direct, in.rb(), words_with(d.b));
                add_words(n.stores_argument ? l.arguments : l.direct, in.rt(), words_with(d.t));
                l |= n.in;
                if (l == n.in) continue;
                n.in = l;
                changed = true;
            }
            for (const Node& n : p.nodes) {
                if (!call(n.insn.op) || n.next < 0 || n.target == n.next) continue;
                const bool known = n.insn.op == Op::brsl && n.target >= 0;
                // A call through a pointer right before another function does not come back.
                if (!known && p.function_at.count(n.next)) continue;
                const Live& next = p.nodes[size_t(n.next)].in;
                const Words read = known ? next.direct | next.returned : next.direct;
                Words& after = known ? p.after[p.function_at.at(n.target)] : outside_;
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
        for (Words& s : e.leave) s.set();
        e.next.set();
    }
    return e;
}

}  // namespace sly4::recomp
