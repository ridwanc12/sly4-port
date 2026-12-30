// Shaders and pipelines of earlier runs. The driver needs 20 to 50 ms to compile a pipeline, and
// the game meets new ones in the middle of play, so everything seen so far is kept in a file and
// compiled by threads of their own at the start. The file holds code made from the user's game:
// it stays with the saves and is not for distribution.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "gpu/rsx_shader_util.h"
#include "gpu/vk_functions.h"

namespace sly4::rsx {

// Everything a pipeline depends on. Compared and hashed as bytes, padding included.
struct PipelineKey {
    VkShaderModule vs, fs;
    uint32_t topology;
    VkFormat color, depth;
    uint32_t blend_enable, blend_sf, blend_df, blend_eq, color_mask;
    uint32_t depth_test, depth_write, depth_func;
    uint32_t stencil[8];
    uint32_t restart;
    uint32_t cull, front_face;  // VkCullModeFlags, VkFrontFace
    bool operator==(const PipelineKey& o) const { return std::memcmp(this, &o, sizeof(*this)) == 0; }
};
struct PipelineKeyHash {
    size_t operator()(const PipelineKey& k) const { return size_t(hash_bytes(&k, sizeof(k))); }
};

// Owns every shader module and pipeline. module() and pipeline() are for one thread.
class ShaderStore {
public:
    using Build = std::function<VkPipeline(VkPipelineCache, const PipelineKey&)>;
    ~ShaderStore();
    // Without a directory nothing is read or written. `own`: modules that are no programs of the game.
    // depth: what the card uses for the D24S8 of the list.
    bool open(VkDevice dev, const std::string& dir, std::vector<std::pair<uint64_t, std::vector<uint32_t>>> own, Build build, VkFormat depth);
    // The module of program `key`. A stored one is used only if the program still translates to
    // the same code. `recipe` tells how to make it from the program with this hash. It has no code of the game, so effects.txt
    // can be shared.
    VkShaderModule module(uint64_t key, const std::vector<uint32_t>& spirv, const std::string& recipe);
    // Compiles it now if no thread has done so yet.
    VkPipeline pipeline(const PipelineKey& k);
    void save_driver_cache();
    std::string summary() const;

private:
    struct Module {
        std::vector<uint32_t> spirv;
        VkShaderModule handle = VK_NULL_HANDLE;
    };
    struct Pipeline {
        enum { Waiting, Working, Done } state = Waiting;
        VkPipeline handle = VK_NULL_HANDLE;
    };
    VkShaderModule create(const std::vector<uint32_t>& spirv);
    void read(const std::string& path);
    void write(uint32_t kind, const void* a, size_t a_size, const void* b = nullptr, size_t b_size = 0);
    void add_known_effects();
    void add(uint64_t key, std::vector<uint32_t> spirv);
    void compile_ahead();

    VkDevice dev_ = VK_NULL_HANDLE;
    VkFormat depth_ = VK_FORMAT_D24_UNORM_S8_UINT;
    std::string dir_;
    Build build_;
    VkPipelineCache cache_ = VK_NULL_HANDLE;
    std::FILE* file_ = nullptr;
    std::FILE* recipe_file_ = nullptr;
    std::unordered_map<uint64_t, Module> modules_;
    std::unordered_set<uint64_t> recipes_;
    std::vector<VkShaderModule> replaced_;
    std::unordered_map<VkShaderModule, uint64_t> key_of_;
    std::mutex lock_;  // pipelines_
    std::condition_variable done_;
    std::unordered_map<PipelineKey, Pipeline, PipelineKeyHash> pipelines_;
    std::vector<PipelineKey> ahead_;
    std::atomic<size_t> next_{0}, ready_{0};
    std::atomic<bool> stop_{false};
    std::vector<std::thread> threads_;
    size_t late_ = 0;  // compiled while the game waited
    double late_ms_ = 0, slowest_ms_ = 0;
};

}  // namespace sly4::rsx
