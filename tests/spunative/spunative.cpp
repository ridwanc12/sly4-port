// sly4_spunative --starts STATE FROM TO: where translated code starts in the local store of a state.
// sly4_spunative DIR [NAME]: compares the loops written for the host with the interpreter, on the
// states in DIR (sly4 --spu-native capture,DIR), and measures them against the translated code.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>

#include "core/log.h"
#include "cpu/spu_blocks.h"
#include "cpu/spu_native.h"

namespace sly4::gen {
void register_spu_blocks();
}

using namespace sly4;

namespace {

struct Sum {
    int equal = 0, different = 0, declined = 0;
    std::set<uint32_t> untranslated;  // where the loop goes on, without translated code there
    double native_us = 0, translated_us = 0;
};

struct Machine {
    SpuLocalStore ls;
    SPUContext c;

    void load(const SpuNativeState& s) {
        std::memcpy(ls.data, s.ls.data(), kSpuLsSize);
        restart(s);
    }
    void restart(const SpuNativeState& s) {
        std::memcpy(c.gpr, s.gpr, sizeof(c.gpr));
        c.ls = ls.data;
        c.pc = s.at;
        c.run_limit = 0;
        c.ran = 0;
    }
};

double now_us() {
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The best of several runs. Local store stays as the run before left it, and so in the cache.
template <class Run>
double best_us(Machine& m, const SpuNativeState& s, Run run) {
    double best = 1e9;
    m.load(s);
    for (int i = 0; i < 12; ++i) {
        m.restart(s);
        const double t = now_us();
        run();
        best = std::min(best, now_us() - t);
    }
    return best;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return std::fprintf(stderr, "sly4_spunative DIR [NAME]\n"), 2;
    gen::register_spu_blocks();
    spusem::SpuFloatMode fp;
    auto m = std::make_unique<Machine>();
    std::map<std::string, Sum> sums;
    int different = 0;
    if (SpuNativeState s; argc == 5 && std::string(argv[1]) == "--starts" && spu_native_read(argv[2], s)) {
        m->load(s);
        for (uint32_t a = uint32_t(std::strtoul(argv[3], nullptr, 16)); a < std::strtoul(argv[4], nullptr, 16); a += 4) {
            m->c.pc = a;
            if (spu_find_translated(m->c)) std::printf("%05X\n", a);
        }
        return 0;
    }
    for (const auto& file : std::filesystem::directory_iterator(argv[1])) {
        const std::string path = file.path().string();
        SpuNativeState s;
        if (file.path().extension() != ".bin" || !spu_native_read(path, s)) continue;
        for (const SpuNative& n : spu_natives()) {
            if (argc > 2 && std::string(argv[2]) != n.name) continue;
            if (s.at + n.size > kSpuLsSize || spu_code_hash(s.ls.data() + s.at, n.size) != n.hash) continue;
            Sum& sum = sums[n.name];
            m->load(s);
            const std::string what = spu_native_compare(n, m->c);
            if (what == "declined") {
                ++sum.declined;
                continue;
            }
            if (!what.empty()) {
                ++different;
                if (++sum.different <= 3) std::printf("%s, %s: %s\n", n.name, file.path().filename().string().c_str(), what.c_str());
                continue;
            }
            ++sum.equal;
            const uint32_t end = m->c.pc;
            if (!spu_find_translated(m->c)) sum.untranslated.insert(end);
            sum.native_us += best_us(*m, s, [&] { n.fn(m->c.ls, m->c, 0, s.at); });
            sum.translated_us += best_us(*m, s, [&] {
                do {
                    SpuBlockFn fn = spu_find_block(m->c);
                    if (!fn) break;
                    fn(m->c.ls, m->c, 0, m->c.pc);
                } while (m->c.pc != end);
            });
        }
    }
    for (const auto& [name, s] : sums) {
        for (uint32_t a : s.untranslated) std::printf("%s: no translated code at 0x%05X\n", name.c_str(), a);
        std::printf("%-18s %3d equal, %d different, %d declined; %.2f us, translated %.2f us, %.1f times faster\n", name.c_str(), s.equal,
                    s.different, s.declined, s.native_us / std::max(s.equal, 1), s.translated_us / std::max(s.equal, 1),
                    s.translated_us / std::max(s.native_us, 1e-9));
    }
    return different ? 1 : 0;
}
