#include "gpu/effect_list.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <unordered_map>
#include <utility>

#include "gpu/rsx_shaders.h"

namespace sly4::rsx {
namespace {

constexpr size_t kVertexProgramWords = 512 * 4;

uint32_t big(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

struct Programs {
    std::unordered_map<uint64_t, std::vector<uint32_t>> vertex;
    std::unordered_map<uint64_t, std::vector<uint8_t>> fragment;
};

// programs.bin: records {char 'V' or 'F', u32 size (big-endian), code}
Programs read_programs(const std::string& path) {
    Programs all;
    std::ifstream f(path, std::ios::binary);
    const std::vector<uint8_t> data{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    for (size_t at = 0; at + 5 <= data.size();) {
        const uint8_t kind = data[at];
        const size_t size = big(&data[at + 1]);
        at += 5;
        if (size > data.size() - at) break;
        if (kind == 'V') {
            std::vector<uint32_t> code(kVertexProgramWords, 0);
            for (size_t i = 0; i + 4 <= size && i / 4 < code.size(); i += 4) code[i / 4] = big(&data[at + i]);
            const uint64_t hash = scan_vertex_program(code.data(), 0).hash;
            all.vertex.emplace(hash, std::move(code));
        } else if (kind == 'F') {
            std::vector<uint8_t> code(data.begin() + ptrdiff_t(at), data.begin() + ptrdiff_t(at + size));
            const uint64_t hash = scan_fragment_program(code.data(), uint32_t(size)).hash;
            all.fragment.emplace(hash, std::move(code));
        }
        at += size;
    }
    return all;
}

uint64_t hex(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 16); }

}  // namespace

std::string effect_recipe(uint64_t program, const VertexFormats& formats) {
    char b[80];
    int n = std::snprintf(b, sizeof(b), "V %016" PRIx64 " ", program);
    for (const uint8_t c : formats.code) n += std::snprintf(b + n, sizeof(b) - size_t(n), "%02x", c);
    return b;
}

std::string effect_recipe(uint64_t program, const FragmentProgramKey& k) {
    char b[120];
    int n = std::snprintf(b, sizeof(b), "F %016" PRIx64 " %x %x %x ", program, k.shader_control, k.alpha_func, k.shadow);
    for (const uint32_t d : k.texture_dims) n += std::snprintf(b + n, sizeof(b) - size_t(n), "%x", d);
    return b;
}

EffectList read_effect_list(const std::string& dir, const std::function<bool(uint64_t)>& known) {
    EffectList out;
    std::ifstream list(dir + "/list.txt");
    if (!list) return out;
    Programs programs;
    bool programs_read = false;
    for (std::string line; std::getline(list, line);) {
        std::istringstream in(line);
        std::string kind, key, program;
        if (!(in >> kind >> key >> program)) continue;
        if (kind == "P") {
            EffectList::Pipeline p{hex(key), hex(program), {}};
            for (std::string word; in >> word;) p.state.push_back(uint32_t(hex(word)));
            out.pipelines.push_back(std::move(p));
            continue;
        }
        if (known(hex(key))) continue;
        if (!std::exchange(programs_read, true)) programs = read_programs(dir + "/programs.bin");
        ShaderResult r;
        if (kind == "V") {
            const auto code = programs.vertex.find(hex(program));
            VertexFormats formats;
            std::string bytes;
            if (code != programs.vertex.end() && in >> bytes && bytes.size() == 2 * sizeof(formats.code)) {
                for (size_t i = 0; i < sizeof(formats.code); ++i) formats.code[i] = uint8_t(hex(bytes.substr(2 * i, 2)));
                r = translate_vertex_program(code->second.data(), 0, formats);
            }
        } else if (kind == "F") {
            const auto code = programs.fragment.find(hex(program));
            FragmentProgramKey k;
            std::string control, alpha, shadow, dims;
            if (code != programs.fragment.end() && in >> control >> alpha >> shadow >> dims && dims.size() == std::size(k.texture_dims)) {
                k.shader_control = uint32_t(hex(control)), k.alpha_func = uint32_t(hex(alpha)), k.shadow = uint32_t(hex(shadow));
                for (size_t i = 0; i < dims.size(); ++i) k.texture_dims[i] = uint32_t(dims[i] - '0');
                const std::vector<uint8_t>& c = code->second;
                r = translate_fragment_program(c.data(), scan_fragment_program(c.data(), uint32_t(c.size())), k);
            }
        }
        if (r.ok) out.modules.push_back({hex(key), std::move(r.spirv)});
        else ++out.missing;
    }
    return out;
}

}  // namespace sly4::rsx
