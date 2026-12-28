// Which registers must be in the thread's context when a call is made and when a function
// ends, found over the whole program. All others are values that nothing reads again.
//
// Everything a function reads itself is taken as it is, also where the code does not follow
// the ABI. The ABI is only used where the program does not show the answer:
// - a function that is not known reads its arguments, the registers it has to keep and what
//   any function of the program reads at its start,
// - nothing reads a register that a call may destroy after a call of such a function.
// A build with SLY4_GEN_POISON destroys the registers that this leaves out.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "ppu/ppu_usage.h"

namespace sly4::recomp {

using ppu::RegSet;

// One instruction as the register flow sees it.
struct Step {
    enum Kind { Plain, Barrier, MayLeave, Leaves } kind = Plain;
    // What runs outside the function at a step that is not Plain: nothing (an instruction on
    // the context), the caller after a return, a function, code that is not known, or a
    // report of an error, which gets all registers. System: a system call, which is no
    // function of the program but can call some.
    enum Other { Nothing, Caller, Function, Unknown, System, Report } other = Nothing;
    uint32_t target = 0;   // of Function
    RegSet reads, writes;  // before the registers go to the context
    RegSet keep;           // not stored, because the step sets it in the context itself
    RegSet store, dead, load;  // results: stored and read later, stored for nobody, loaded
    std::string text;      // for a barrier, what runs between storing and loading
};

struct BlockSteps {
    uint32_t start = 0;
    std::vector<Step> steps;
    std::vector<uint32_t> succ;
    RegSet dirty_in, live_in;
};

class RegisterFlow {
public:
    // The steps of a function (their texts are not kept). The entry is its address.
    void add(uint32_t entry, const std::vector<BlockSteps>& blocks);
    void solve();
    // Fills store, dead and load of the steps of a function that add() has seen.
    void place(uint32_t entry, std::vector<BlockSteps>& blocks) const;

private:
    // `direct` is read by the function itself or by a caller after its return, `passed` only
    // by a function that is called later.
    struct Live {
        RegSet direct, passed;
        RegSet all() const { return direct | passed; }
        bool operator==(const Live&) const = default;
        Live& operator|=(const Live& o) {
            direct |= o.direct;
            passed |= o.passed;
            return *this;
        }
    };
    struct Flow {
        std::vector<BlockSteps> blocks;
        std::vector<std::vector<size_t>> succ;
        std::vector<Live> in;
        size_t entry = 0;
        Live after;  // what its callers read after a return
    };
    std::map<uint32_t, Flow> functions_;
    RegSet unknown_reads_;  // by any function that an indirect call can reach
    Live after_unknown_;  // read after a call that can reach any function

    // Liveness before `s` from the one after it. `needed`: what the context must hold.
    Live before(const Step& s, const Flow& f, Live live, RegSet* needed) const;
    bool pass(Flow& f);
};

}  // namespace sly4::recomp
