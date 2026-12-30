// The picture effects of the whole game, so that the first run can prepare all of them. The list (list.txt) has settings and
// hashes only. The programs come from Shaders.Zip of the player's own files (programs.bin). tools/effects.py makes both.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sly4::rsx {

struct EffectList {
    struct Module {
        uint64_t key;
        std::vector<uint32_t> spirv;
    };
    struct Pipeline {
        uint64_t vs, fs;                // keys of modules
        std::vector<uint32_t> state;    // the words of a PipelineKey after its modules
    };
    std::vector<Module> modules;
    std::vector<Pipeline> pipelines;
    size_t missing = 0;  // modules whose program was not found or not translated
};

// Lines of effects.txt and list.txt, for a module without its key.
struct VertexFormats;
struct FragmentProgramKey;
std::string effect_recipe(uint64_t program, const VertexFormats& formats);
std::string effect_recipe(uint64_t program, const FragmentProgramKey& key);

// Translates each module of the list that is not known. Empty when a file is not there.
EffectList read_effect_list(const std::string& dir, const std::function<bool(uint64_t)>& known);

}  // namespace sly4::rsx
