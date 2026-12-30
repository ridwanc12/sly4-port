#include "emit/ppu_emitter.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <unordered_set>
#include <utility>

#include "ppu/ppu_decoder.h"
#include "emit/register_flow.h"

namespace sly4::recomp {

using ppu::Insn;
using ppu::Op;
using ppu::RegSet;

namespace {

std::string hex32(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof(b), "0x%08Xu", v);
    return b;
}
std::string fname(uint32_t a) {
    char b[16];
    std::snprintf(b, sizeof(b), "f_%08X", a);
    return b;
}
std::string pointer(uint32_t a) { return "p" + fname(a).substr(1); }
std::string label(uint32_t a) {
    char b[16];
    std::snprintf(b, sizeof(b), "L_%08X", a);
    return b;
}

// Writes the file only when its text is new, so that the build translates only what changed.
class OutputFile : public std::ostringstream {
public:
    explicit OutputFile(std::filesystem::path path) : path_(std::move(path)) {}
    ~OutputFile() override {
        std::ifstream old(path_);
        const std::string text = str(), before{std::istreambuf_iterator<char>(old), std::istreambuf_iterator<char>()};
        old.close();
        if (text != before) std::ofstream(path_) << text;
    }

private:
    std::filesystem::path path_;
};

// Guest memory never overlaps the context, so a guest store does not make the compiler read
// the registers again.
constexpr const char* kParameters = "(PPUContext& __restrict x, GuestMemory& __restrict m)";

bool can_fail(Op op) { return op == Op::mfspr || op == Op::mtspr || op == Op::mftb || op == Op::mfocrf; }
bool always(uint32_t bo) { return (bo & 0x14) == 0x14; }

RegSet misc(uint32_t m) { return {0, 0, 0, m}; }

std::string transfer(const RegSet& s, char kind) {
    static constexpr const char* kMisc[] = {"LR", "CTR", "CA", "SO", "FPSCR", "VSCR", "VRSAVE"};
    std::string t;
    auto file = [&](uint32_t mask, char f) {
        for (int i = 0; i < 32; ++i)
            if (mask >> i & 1) t += std::string{kind, f} + "(" + std::to_string(i) + ") ";
    };
    file(s.gpr, 'G');
    file(s.fpr, 'F');
    file(s.vr, 'V');
    for (int i = 0; i < 7; ++i)
        if (s.misc >> i & 1) t += std::string{kind} + "_" + kMisc[i] + " ";
    if (s.cr) t += std::string{kind} + (kind == 'L' ? "_CR " : "_CR(" + hex32(s.cr) + ") ");
    return t;
}

// The function works on `c`, a context of its own that the compiler takes apart into host
// registers. `x` is the thread's: it holds the registers whenever other code can look, which
// is at calls and at the end (emit/register_flow.h).
class FunctionWriter {
public:
    FunctionWriter(const GuestMemory& mem, const std::unordered_set<uint32_t>& emitted) : mem_(mem), emitted_(emitted) {}

    void add_to(RegisterFlow& flow, const Function& f) {
        EmitStats none;
        read(f, none);
        flow.add(f.entry, blocks_);
    }

    void write(std::ostream& o, const Function& f, const RegisterFlow& flow, EmitStats& st, bool replaceable) {
        read(f, st);
        flow.place(f.entry, blocks_);
        o << (replaceable ? "static void " + fname(f.entry) + "_game" : "void " + fname(f.entry)) << kParameters << " {\n"
          << "    [[maybe_unused]] const uint32_t ret = uint32_t(x.lr) & ~3u;\n"
          << "    PPUContext c;\n";
        for (const BlockSteps& b : blocks_)
            if (b.start == f.entry && b.live_in != RegSet{}) o << "    " << transfer(b.live_in, 'L') << "\n";
        if (!blocks_.empty() && blocks_.front().start != f.entry) o << "    goto " << label(f.entry) << ";\n";
        for (const BlockSteps& b : blocks_) {
            o << label(b.start) << ":\n    SLY4_BLOCK();\n";
            for (const Step& s : b.steps) o << "    " << text(s) << "\n";
        }
        o << "}\n\n";
        if (replaceable)
            o << "rt::GenFn " << pointer(f.entry) << " = " << fname(f.entry) << "_game;\nvoid " << fname(f.entry) << kParameters << " { "
              << pointer(f.entry) << "(x, m); }\n\n";
    }

private:
    const GuestMemory& mem_;
    const std::unordered_set<uint32_t>& emitted_;
    std::vector<BlockSteps> blocks_;

    void read(const Function& f, EmitStats& st) {
        // Blocks are emitted in address order; the entry may not be the lowest block.
        std::vector<const Block*> order;
        for (const Block& b : f.blocks) order.push_back(&b);
        std::sort(order.begin(), order.end(), [](const Block* a, const Block* b) { return a->start < b->start; });
        blocks_.clear();
        for (size_t i = 0; i < order.size(); ++i) {
            read_block(*order[i], i + 1 < order.size() ? order[i + 1]->start : 0, st);
            ++st.blocks;
        }
    }

    // In the text of a step, % is where the registers go to the context, and # where those
    // follow that only an unusual end of the function needs.
    static std::string text(const Step& s) {
        std::string t = s.text;
        auto put = [&](char mark, const std::string& what) {
            if (const size_t at = t.find(mark); at != std::string::npos) t.replace(at, 1, what);
        };
        put('%', transfer(s.store, 'S') + transfer(s.dead, 'D'));
        put('#', transfer(s.dead, 'S'));
        if (s.kind == Step::Barrier) t += " " + transfer(s.load, 'L');
        return t;
    }

    // Blocks are written in the order of their addresses, so each loop has a jump back.
    static std::string go(uint32_t target, const Block& from) {
        return target > from.start ? "goto " + label(target) + ";" : "{ SLY4_LOOP goto " + label(target) + "; }";
    }
    std::string call(uint32_t target) const {
        if (emitted_.count(target)) return fname(target) + "(x, m);";
        return "rt::call_indirect(x, m, " + hex32(target) + ");";
    }
    static std::string sem_call(const Insn& in, const char* context) {
        const char* e = ppu::enum_name(in.op);
        return std::string("sem::op<Op::") + e + ">(" + context + ", m, Insn{Op::" + e + ", " + hex32(in.w) + "})";
    }
    static std::string taken(const Insn& in, bool allow_ctr) {
        return "sem::branch_taken(c, " + std::to_string(in.rd()) + ", " + std::to_string(in.ra()) + ", " +
               (allow_ctr ? "true" : "false") + ")";
    }
    // The function that runs at a step, if it is one of the program.
    Step to(uint32_t target, Step s) const {
        s.other = emitted_.count(target) ? Step::Function : Step::Unknown;
        s.target = target;
        return s;
    }
    static Step branch(const Insn& in, bool allow_ctr, Step::Kind kind, Step::Other other, uint32_t also_reads = 0) {
        Step s{.kind = kind, .other = other, .reads = misc(also_reads)};
        if (!(in.rd() & 16)) s.reads.cr |= RegSet::cr_bit(in.ra());
        if (allow_ctr && !(in.rd() & 4)) s.reads |= misc(RegSet::CTR), s.writes |= misc(RegSet::CTR);
        return s;
    }

    // Instructions that are not block terminators (including calls and sc).
    Step read_insn(uint32_t a, const Insn& in) {
        const std::string next = hex32(a + 4);
        switch (in.op) {
            case Op::b: {  // only bl reaches here
                Step s = to(in.branch_target(a), {.kind = Step::Barrier, .keep = misc(RegSet::LR)});
                s.text = "%x.lr = " + next + "; " + call(in.branch_target(a));
                return s;
            }
            case Op::bc: {  // bcl
                const uint32_t t = in.branch_target(a);
                if (t == a + 4) {  // bcl 20,31,$+4: reads the PC
                    Step s{.writes = misc(RegSet::LR)};
                    s.text = "c.lr = " + next + ";";
                    return s;
                }
                Step s = to(t, branch(in, true, Step::Barrier, Step::Nothing));
                s.keep = misc(RegSet::LR);
                s.text = "{ const bool k = " + taken(in, true) + "; %x.lr = " + next + "; if (k) " + call(t) + " }";
                return s;
            }
            case Op::bclr: case Op::bcctr: {  // bclrl, bcctrl
                const bool lr = in.op == Op::bclr;
                Step s = branch(in, lr, Step::Barrier, Step::Unknown, lr ? RegSet::LR : RegSet::CTR);
                s.keep = misc(RegSet::LR);
                s.text = std::string("{ const uint32_t t = uint32_t(c.") + (lr ? "lr" : "ctr") + ") & ~3u; const bool k = " +
                         taken(in, lr) + "; %x.lr = " + next + "; if (k) rt::call_indirect(x, m, t); }";
                return s;
            }
            case Op::sc: {
                Step s{.kind = Step::Barrier, .other = Step::System};
                s.text = "%x.cia = " + next + "; rt::syscall(x, m);";
                return s;
            }
            case Op::tw: case Op::td: case Op::twi: case Op::tdi: {
                const bool word = in.op == Op::tw || in.op == Op::twi, reg = in.op == Op::tw || in.op == Op::td;
                const std::string ty = word ? "int32_t" : "int64_t";
                const std::string lhs = ty + "(c.gpr[" + std::to_string(in.ra()) + "])";
                const std::string rhs = reg ? ty + "(c.gpr[" + std::to_string(in.rb()) + "])" : std::to_string(in.simm());
                Step s{.kind = Step::MayLeave, .other = Step::Report};
                s.reads.gpr = 1u << in.ra() | (reg ? 1u << in.rb() : 0);
                s.text = "if (sem::trap_taken(" + std::to_string(in.rd()) + ", " + lhs + ", " + rhs + ")) { %x.cia = " +
                         hex32(a) + "; rt::trap(x, m); return; }";
                return s;
            }
            default: {
                const ppu::Usage u = ppu::usage(in);
                Step s{.kind = u.opaque ? Step::Barrier : Step::Plain, .reads = u.reads, .writes = u.writes};
                const std::string run = sem_call(in, u.opaque ? "x" : "c");
                s.text = u.opaque ? "%" : "";
                if (can_fail(in.op))
                    s.text += "if (" + run + " != PpuStep::Ok) { x.cia = " + hex32(a) + "; rt::invalid(x, m); return; }";
                else
                    s.text += run + ";";
                return s;
            }
        }
    }

    void read_block(const Block& b, uint32_t next_emitted, EmitStats& st) {
        BlockSteps& out = blocks_.emplace_back();
        out.start = b.start;
        auto jump = [&](uint32_t target) {
            out.succ.push_back(target);
            if (target != next_emitted) out.steps.push_back({.text = go(target, b)});
        };
        auto leave = [&](const std::string& text, Step s = {.other = Step::Report}) {
            s.kind = Step::Leaves;
            s.text = "%" + text + " return;";
            out.steps.push_back(s);
        };
        const bool consumes_last = b.term == Term::Branch || b.term == Term::CondBranch || b.term == Term::Return ||
                                   b.term == Term::CondReturn || b.term == Term::TailCall ||
                                   b.term == Term::IndirectTail || b.term == Term::JumpTable || b.term == Term::Trap;
        for (uint32_t a = b.start; a < b.end; a += 4) {
            const Insn in = ppu::decode(mem_.read<uint32_t>(a));
            ++st.instructions;
            if (a + 4 == b.end && consumes_last) {
                read_terminator(a, in, b, out, jump, leave);
                return;
            }
            out.steps.push_back(read_insn(a, in));
        }
        switch (b.term) {
            case Term::FallThrough:
                if (!b.succ.empty()) jump(b.succ[0]);
                break;
            case Term::FallsIntoNext:
                leave(call(b.end), to(b.end, {}));
                break;
            case Term::NoReturnCall:  // the callee should not return
            case Term::Invalid:
                leave("x.cia = " + hex32(b.end) + "; rt::invalid(x, m);");
                break;
            default:
                break;
        }
    }

    template <class Jump, class Leave>
    void read_terminator(uint32_t a, const Insn& in, const Block& b, BlockSteps& out, Jump jump, Leave leave) {
        const uint32_t next = a + 4;
        const std::string mismatch =
            "if ((uint32_t(c.lr) & ~3u) != ret) { #rt::lr_mismatch(x, m, " + hex32(a) + ", ret); } return;";
        auto has_succ = [&](uint32_t t) { return std::find(b.succ.begin(), b.succ.end(), t) != b.succ.end(); };
        switch (b.term) {
            case Term::Branch:
                jump(in.branch_target(a));
                break;
            case Term::TailCall:
                leave(call(in.branch_target(a)), to(in.branch_target(a), {}));
                break;
            case Term::CondBranch: {
                const uint32_t t = in.branch_target(a);
                Step s = branch(in, true, has_succ(t) ? Step::Plain : Step::MayLeave, Step::Nothing);
                if (!has_succ(t)) s = to(t, s);
                s.text = "if (" + taken(in, true) + ") " +
                         (has_succ(t) ? go(t, b) : "{ %" + call(t) + " return; }");  // else a tail call
                out.steps.push_back(s);
                if (has_succ(t)) out.succ.push_back(t);
                jump(next);
                break;
            }
            case Term::Return: {
                Step s{.kind = Step::Leaves, .other = Step::Caller, .reads = misc(RegSet::LR), .text = "%" + mismatch};
                out.steps.push_back(s);
                break;
            }
            case Term::CondReturn: {
                Step s = branch(in, true, Step::MayLeave, Step::Caller, RegSet::LR);
                s.text = "if (" + taken(in, true) + ") { %" + mismatch + " }";
                out.steps.push_back(s);
                jump(next);
                break;
            }
            case Term::IndirectTail: {
                Step s = branch(in, false, always(in.rd()) ? Step::Leaves : Step::MayLeave, Step::Unknown, RegSet::CTR);
                s.text = "{ const uint32_t t = uint32_t(c.ctr) & ~3u; if (" + taken(in, false) +
                         ") { %rt::call_indirect(x, m, t); return; } }";
                out.steps.push_back(s);
                if (!always(in.rd())) jump(next);
                break;
            }
            case Term::JumpTable: {
                Step s{.kind = Step::MayLeave, .other = Step::Report, .reads = misc(RegSet::CTR), .text = "switch (uint32_t(c.ctr) & ~3u) {\n"};
                for (uint32_t t : b.succ) {
                    s.text += "        case " + hex32(t) + ": " + go(t, b) + "\n";
                    out.succ.push_back(t);
                }
                s.text += "        default: %rt::bad_jump(x, m, " + hex32(a) + ", uint32_t(c.ctr) & ~3u); return;\n    }";
                out.steps.push_back(s);
                break;
            }
            case Term::Trap:
                leave("x.cia = " + hex32(a) + "; rt::trap(x, m);");
                break;
            default:
                break;
        }
    }
};

}  // namespace

bool emit_program(const Program& prog, const GuestMemory& mem, const EmitOptions& opt, EmitStats& stats,
                  std::string& error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(opt.out_dir, ec);
    if (ec) {
        error = "cannot create " + opt.out_dir.string();
        return false;
    }
    std::vector<const Function*> funcs;
    if (opt.only.empty()) {
        for (const auto& [e, f] : prog.functions) funcs.push_back(&f);
    } else {
        for (uint32_t e : opt.only)
            if (auto it = prog.functions.find(e); it != prog.functions.end()) funcs.push_back(&it->second);
    }
    std::unordered_set<uint32_t> emitted, replaceable;
    for (const Function* f : funcs)
        if (std::find(opt.replaceable.begin(), opt.replaceable.end(), f->entry) != opt.replaceable.end()) replaceable.insert(f->entry);
    for (const Function* f : funcs) emitted.insert(f->entry);
    const std::string reg = opt.name.empty() ? "register_functions" : "register_functions_" + opt.name;

    {
        OutputFile h(opt.out_dir / "functions.h");
        h << "// Generated by sly4_recomp emit from the user's EBOOT.elf. Do not edit; not for distribution.\n"
             "#pragma once\n\n#define SLY4_PPU_TRANSLATED\n#include \"cpu/ppu_rt.h\"\n#include \"cpu/ppu_semantics.h\"\n\n"
             "#ifdef SLY4_GEN_BUDGET\n"
             "#define SLY4_BLOCK() if (--x.budget < 0) { rt::budget_exceeded(x, m); return; }\n"
             "#elif defined(SLY4_GEN_COVER)\n#include \"cpu/coverage.h\"\n"
             "static uint8_t cover_lines[1 << 17];\n"
             "[[maybe_unused]] static const bool cover_known = sly4::cover_file(__BASE_FILE__, cover_lines, sizeof(cover_lines));\n"
             "#define SLY4_BLOCK() if (!cover_lines[__LINE__]) cover_lines[__LINE__] = 1;\n"
             "#else\n#define SLY4_BLOCK()\n#endif\n\n"
             "// Each turn of a loop reads memory again: another thread or an SPU can end the loop.\n"
             "#define SLY4_LOOP asm volatile(\"\" ::: \"memory\");\n\n"
             "// L: from the context of the thread, S: back to it.\n"
             "#define LG(n) c.gpr[n] = x.gpr[n];\n#define SG(n) x.gpr[n] = c.gpr[n];\n"
             "#define LF(n) c.fpr[n] = x.fpr[n];\n#define SF(n) x.fpr[n] = c.fpr[n];\n"
             "#define LV(n) c.vr[n] = x.vr[n];\n#define SV(n) x.vr[n] = c.vr[n];\n"
             "#define L_CR c.cr = x.cr;\n#define S_CR(bits) x.cr = (x.cr & ~bits) | (c.cr & bits);\n"
             "#define L_LR c.lr = x.lr;\n#define S_LR x.lr = c.lr;\n"
             "#define L_CTR c.ctr = x.ctr;\n#define S_CTR x.ctr = c.ctr;\n"
             "#define L_CA c.xer_ca = x.xer_ca;\n#define S_CA x.xer_ca = c.xer_ca;\n"
             "#define L_SO c.xer_so = x.xer_so; c.xer_ov = x.xer_ov;\n"
             "#define S_SO x.xer_so = c.xer_so; x.xer_ov = c.xer_ov;\n"
             "#define L_FPSCR c.fpscr = x.fpscr;\n#define S_FPSCR x.fpscr = c.fpscr;\n"
             "// VSCR[NJ] is always set: HostFloatMode has it for all of the program.\n"
             "#define L_VSCR c.vscr = vscr::NJ | (x.vscr & vscr::SAT);\n#define S_VSCR x.vscr = c.vscr;\n"
             "#define L_VRSAVE c.vrsave = x.vrsave;\n#define S_VRSAVE x.vrsave = c.vrsave;\n\n"
             "// D: a value that nothing reads again. sly4_gendiff compares it, and SLY4_GEN_POISON\n"
             "// destroys the register, to find a reader that the analysis did not see.\n"
             "#if defined(SLY4_GEN_BUDGET)\n"
             "#define DG(n) SG(n)\n#define DF(n) SF(n)\n#define DV(n) SV(n)\n#define D_CR(bits) S_CR(bits)\n"
             "#define D_CTR S_CTR\n#define D_CA S_CA\n#elif defined(SLY4_GEN_POISON)\n"
             "#define DG(n) x.gpr[n] = 0xBAD0BAD0BAD0BAD0ull;\n#define DF(n) x.fpr[n] = 0x7FF8BAD000000000ull;\n"
             "#define DV(n) std::memset(x.vr[n].b, 0x7F, 16);\n#define D_CR(bits) x.cr ^= bits;\n"
             "#define D_CTR x.ctr = 0xBAD0BAD0ull;\n#define D_CA x.xer_ca = !x.xer_ca;\n#else\n"
             "#define DG(n)\n#define DF(n)\n#define DV(n)\n#define D_CR(bits)\n#define D_CTR\n#define D_CA\n#endif\n"
             "// Rare, so they are stored.\n"
             "#define D_LR S_LR\n#define D_SO S_SO\n#define D_FPSCR S_FPSCR\n#define D_VSCR S_VSCR\n#define D_VRSAVE S_VRSAVE\n\n"
             "namespace sly4::gen {\n\nusing namespace sly4;\nusing ppu::Insn;\nusing ppu::Op;\n\n";
        for (const Function* f : funcs) h << "void " << fname(f->entry) << kParameters << ";\n";
        h << "\nvoid " << reg << "();\n\n}  // namespace sly4::gen\n";
    }

    FunctionWriter w(mem, emitted);
    RegisterFlow flow;
    for (const Function* f : funcs) w.add_to(flow, *f);
    flow.solve();

    std::vector<std::string> sources;
    for (size_t first = 0; first < funcs.size(); first += opt.functions_per_file) {
        char name[32];
        std::snprintf(name, sizeof(name), "ppu_%04zu.cpp", sources.size());
        OutputFile o(opt.out_dir / name);
        o << "// Generated by sly4_recomp emit. Do not edit.\n#include \"functions.h\"\n\nnamespace sly4::gen {\n\n";
        for (size_t i = first; i < funcs.size() && i < first + opt.functions_per_file; ++i) w.write(o, *funcs[i], flow, stats, replaceable.contains(funcs[i]->entry));
        o << "}  // namespace sly4::gen\n";
        sources.push_back(name);
    }

    {
        OutputFile t(opt.out_dir / "table.cpp");
        t << "// Generated by sly4_recomp emit. Do not edit.\n#include \"functions.h\"\n#include \"cpu/ppu_hook.h\"\n\nnamespace sly4::gen {\n\n";
        for (uint32_t e : replaceable) t << "extern rt::GenFn " << pointer(e) << ";\n";
        t << "\nnamespace {\nconst rt::FnEntry kTable[] = {\n";
        std::vector<uint32_t> sorted(emitted.begin(), emitted.end());
        std::sort(sorted.begin(), sorted.end());
        for (uint32_t e : sorted) t << "    {" << hex32(e) << ", &" << fname(e) << "},\n";
        t << "};\n}  // namespace\n\nvoid " << reg << "() {\n    rt::set_function_table(kTable, " << sorted.size() << ");\n";
        for (uint32_t e : replaceable) t << "    rt::set_direct_call(" << hex32(e) << ", &" << pointer(e) << ");\n";
        t << "}\n\n}  // namespace sly4::gen\n";
        sources.push_back("table.cpp");
    }
    {
        OutputFile s(opt.out_dir / "sources.cmake");
        s << "# Generated by sly4_recomp emit.\nset(SLY4_GEN_SOURCES\n";
        for (const auto& n : sources) s << "    ${CMAKE_CURRENT_LIST_DIR}/" << n << "\n";
        s << ")\n";
    }
    stats.functions = funcs.size();
    stats.files = sources.size();
    return true;
}

}  // namespace sly4::recomp
