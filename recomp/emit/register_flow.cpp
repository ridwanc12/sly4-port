#include "emit/register_flow.h"

#include <algorithm>

namespace sly4::recomp {

namespace {

constexpr uint32_t range(int first, int last) { return (~0u >> (31 - last)) & (~0u << first); }

// Destroyed by a call. The registers for results are left out.
constexpr RegSet kVolatile{range(5, 12) | 1u, range(3, 13) | 1u, range(3, 19) | 3u, RegSet::CTR | RegSet::CA,
                           ~(RegSet::cr_field(2) | RegSet::cr_field(3) | RegSet::cr_field(4))};
constexpr RegSet kAll{~0u, ~0u, ~0u, ~0u, ~0u};
// What a function that is not known can read: its arguments and the registers it keeps.
constexpr RegSet kUnknownReads = (kAll - kVolatile) | RegSet{range(3, 10), range(1, 13), range(2, 13)};
constexpr RegSet kSystemReads = kUnknownReads | RegSet{1u << 11};

}  // namespace

void RegisterFlow::add(uint32_t entry, const std::vector<BlockSteps>& blocks) {
    Flow& f = functions_[entry];
    std::map<uint32_t, size_t> at;
    for (const BlockSteps& b : blocks) {
        at[b.start] = f.blocks.size();
        BlockSteps& to = f.blocks.emplace_back();
        to.start = b.start;
        for (const Step& s : b.steps) {
            if (s.kind == Step::Plain && !to.steps.empty() && to.steps.back().kind == Step::Plain) {
                Step& last = to.steps.back();
                last.reads |= s.reads - last.writes;
                last.writes |= s.writes;
                continue;
            }
            to.steps.push_back(s);
            to.steps.back().text.clear();
        }
    }
    for (const BlockSteps& b : blocks) {
        auto& succ = f.succ.emplace_back();
        for (uint32_t t : b.succ) succ.push_back(at.at(t));
    }
    f.entry = at.at(entry);
    f.in.resize(f.blocks.size());
}

RegisterFlow::Live RegisterFlow::before(const Step& s, const Flow& f, Live live, RegSet* needed) const {
    const bool call = s.other == Step::Function || s.other == Step::Unknown || s.other == Step::System;
    if (s.kind == Step::Leaves) live = {};
    // After a function that is not known, nothing can count on a register it may destroy.
    if (s.kind == Step::Barrier && call && s.other != Step::Function) live.passed = live.passed - kVolatile;
    Live outside;
    if (s.other == Step::Caller || (call && s.kind != Step::Barrier)) outside = f.after;
    if (s.other == Step::Unknown) outside.passed |= unknown_reads_;
    if (s.other == Step::System) outside.passed |= kSystemReads;
    if (s.other == Step::Function) {
        const Flow& to = functions_.at(s.target);
        outside.passed |= to.in[to.entry].all();
    }
    if (needed) {
        *needed = outside.all();
        if (s.kind == Step::Barrier) *needed |= live.all() | (call ? RegSet{} : s.reads);
    }
    live |= outside;
    live.direct = (live.direct - s.keep - s.writes) | s.reads;
    live.passed = live.passed - s.keep - s.writes;
    return live;
}

bool RegisterFlow::pass(Flow& f) {
    bool changed = false;
    auto grow = [&](Live& to, const Live& from) {
        const Live old = to;
        to |= from;
        if (!(to == old)) changed = true;
    };
    for (bool again = true; again;) {
        again = false;
        for (size_t i = f.blocks.size(); i-- > 0;) {
            Live live;
            for (size_t t : f.succ[i]) live |= f.in[t];
            for (auto s = f.blocks[i].steps.rbegin(); s != f.blocks[i].steps.rend(); ++s) {
                if (s->other == Step::Function || s->other == Step::Unknown) {
                    Live after = s->kind == Step::Barrier ? live : f.after;
                    // The compiler did not know what an indirect call reaches.
                    if (s->other == Step::Unknown) after.direct = after.direct - kVolatile, after.passed = after.passed - kVolatile;
                    grow(s->other == Step::Unknown ? after_unknown_ : functions_.at(s->target).after, after);
                }
                live = before(*s, f, live, nullptr);
            }
            if (!(live == f.in[i])) grow(f.in[i], live), again = true;
        }
    }
    return changed;
}

void RegisterFlow::solve() {
    after_unknown_.direct = kAll - kVolatile;
    unknown_reads_ = kUnknownReads;
    for (bool again = true; again;) {
        again = false;
        for (auto& [entry, f] : functions_) {
            const Live old = f.after;
            f.after |= after_unknown_;
            const bool more = pass(f);
            // Without the condition register, which many functions save as a whole.
            const RegSet reads = unknown_reads_;
            unknown_reads_ |= f.in[f.entry].direct - RegSet{.cr = ~0u};
            again = again || more || !(old == f.after) || reads != unknown_reads_;
        }
    }
}

void RegisterFlow::place(uint32_t entry, std::vector<BlockSteps>& blocks) const {
    const Flow& f = functions_.at(entry);
    std::map<uint32_t, BlockSteps*> at;
    for (BlockSteps& b : blocks) at[b.start] = &b;
    // Forward: the registers that may differ from the context.
    for (bool again = true; again;) {
        again = false;
        for (BlockSteps& b : blocks) {
            RegSet dirty = b.dirty_in;
            for (Step& s : b.steps) {
                const bool on_context = s.kind == Step::Barrier && s.other == Step::Nothing;
                if (!on_context) dirty |= s.writes;
                if (s.kind == Step::Plain) continue;
                s.store = dirty - s.keep;
                if (s.kind != Step::MayLeave) dirty = {};
            }
            for (uint32_t t : b.succ) {
                BlockSteps& to = *at.at(t);
                const RegSet merged = to.dirty_in | dirty;
                if (merged != to.dirty_in) to.dirty_in = merged, again = true;
            }
        }
    }
    // Backward: the registers that must be in the locals. A store of a register that is only
    // written on some ways to it needs the old value on the others.
    for (bool again = true; again;) {
        again = false;
        for (auto b = blocks.rbegin(); b != blocks.rend(); ++b) {
            RegSet live;
            for (uint32_t t : b->succ) live |= at.at(t)->live_in;
            for (auto s = b->steps.rbegin(); s != b->steps.rend(); ++s) {
                if (s->kind == Step::Barrier) s->load = live;
                if (s->kind == Step::Barrier || s->kind == Step::Leaves) live = {};
                if (s->kind != Step::Plain) live |= s->store;
                if (s->kind == Step::Barrier && s->other == Step::Nothing) continue;  // reads the context
                live = (live - s->writes) | s->reads;
            }
            if (live != b->live_in) b->live_in = live, again = true;
        }
    }
    // The stores that something reads.
    for (size_t i = 0; i < blocks.size(); ++i) {
        Live live;
        for (size_t t : f.succ[i]) live |= f.in[t];
        for (auto s = blocks[i].steps.rbegin(); s != blocks[i].steps.rend(); ++s) {
            RegSet needed;
            live = before(*s, f, live, &needed);
            if (s->kind == Step::Plain || s->other == Step::Report) continue;
            s->dead = s->store - needed;
            s->store = s->store & needed;
        }
    }
}

}  // namespace sly4::recomp
