#include "gpu/shader_store.h"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#include <windows.h>
#endif

#include "core/log.h"
#include "gpu/effect_list.h"

namespace sly4::rsx {

using namespace vk;

namespace {

// The file: magic, then records {u32 kind, u32 size, payload}, written as things are first seen.
// A later module replaces an earlier one with the same key.
constexpr char kMagic[8] = {'S', 'L', 'Y', '4', 'S', 'H', 'D', '1'};
enum : uint32_t { kModule = 1, kPipeline = 2 };
constexpr uint32_t kMaxRecord = 4u << 20;

struct StoredPipeline {
    uint64_t vs, fs;
    PipelineKey state;  // without the modules
};

double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

bool ShaderStore::open(VkDevice dev, const std::string& dir, std::vector<std::pair<uint64_t, std::vector<uint32_t>>> own, Build build,
                       VkFormat depth) {
    dev_ = dev;
    depth_ = depth;
    dir_ = dir;
    build_ = std::move(build);
    std::vector<uint8_t> driver;
    if (!dir_.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(dir_, ec);
        if (std::FILE* f = std::fopen((dir_ + "/driver_cache.bin").c_str(), "rb")) {
            driver.resize(size_t(std::filesystem::file_size(dir_ + "/driver_cache.bin", ec)));
            driver.resize(std::fread(driver.data(), 1, driver.size(), f));
            std::fclose(f);
        }
    }
    VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    ci.initialDataSize = driver.size();  // the driver ignores data of another version
    ci.pInitialData = driver.data();
    if (vkCreatePipelineCache(dev_, &ci, nullptr, &cache_) != VK_SUCCESS) return false;
    if (dir_.empty()) return true;
    const std::string path = dir_ + "/shaders.bin";
    read(path);
    file_ = std::fopen(path.c_str(), "ab");
    if (!file_) {
        SLY4_WARN("shader store: cannot write %s", path.c_str());
        return true;
    }
    if (std::filesystem::file_size(path) == 0) std::fwrite(kMagic, 1, sizeof(kMagic), file_);
    for (auto& [key, spirv] : own) add(key, std::move(spirv));
    add_known_effects();
    const std::string recipes = dir_ + "/effects.txt";
    if (std::ifstream f(recipes); f)
        for (std::string kind, key, rest; f >> kind >> key && std::getline(f, rest);) recipes_.insert(std::strtoull(key.c_str(), nullptr, 16));
    recipe_file_ = std::fopen(recipes.c_str(), "ab");
    const size_t n = std::min<size_t>(ahead_.size(), std::max(2u, std::thread::hardware_concurrency() / 3));
    for (size_t i = 0; i < n; ++i) threads_.emplace_back([this] { compile_ahead(); });
    return true;
}

void ShaderStore::add(uint64_t key, std::vector<uint32_t> spirv) {
    Module& m = modules_[key];
    if (m.handle) return;
    m.spirv = std::move(spirv);
    if (!(m.handle = create(m.spirv))) return;
    key_of_[m.handle] = key;
    write(kModule, &key, 8, m.spirv.data(), m.spirv.size() * 4);
}

void ShaderStore::add_known_effects() {
    const double t0 = now_ms();
    EffectList list = read_effect_list(dir_, [&](uint64_t key) { return modules_.contains(key); });
    for (EffectList::Module& m : list.modules) add(m.key, std::move(m.spirv));
    size_t fresh = 0;
    constexpr size_t kFirst = offsetof(PipelineKey, topology);
    for (const EffectList::Pipeline& p : list.pipelines) {
        const auto vs = modules_.find(p.vs), fs = modules_.find(p.fs);
        if (vs == modules_.end() || fs == modules_.end() || !vs->second.handle || !fs->second.handle) continue;
        if (p.state.size() * 4 != sizeof(PipelineKey) - kFirst) continue;
        StoredPipeline s;
        std::memset(&s, 0, sizeof(s));
        s.vs = p.vs;
        s.fs = p.fs;
        std::memcpy(reinterpret_cast<char*>(&s.state) + kFirst, p.state.data(), p.state.size() * 4);
        if (s.state.depth == VK_FORMAT_D24_UNORM_S8_UINT) s.state.depth = depth_;
        PipelineKey k;
        std::memcpy(&k, &s.state, sizeof(k));
        k.vs = vs->second.handle;
        k.fs = fs->second.handle;
        if (!pipelines_.try_emplace(k).second) continue;
        ahead_.push_back(k);
        write(kPipeline, &s, sizeof(s));
        ++fresh;
    }
    if (!list.pipelines.empty())
        SLY4_INFO("shader store: %zu effects in the list, %zu new, %zu programs translated, %zu not found, %.0f ms", list.pipelines.size(), fresh,
                  list.modules.size(), list.missing, now_ms() - t0);
}

ShaderStore::~ShaderStore() {
    stop_ = true;
    for (std::thread& t : threads_) t.join();
    if (file_) std::fclose(file_);
    if (recipe_file_) std::fclose(recipe_file_);
    if (!dev_) return;
    for (auto& [k, p] : pipelines_) vkDestroyPipeline(dev_, p.handle, nullptr);
    for (auto& [k, m] : modules_) vkDestroyShaderModule(dev_, m.handle, nullptr);
    for (VkShaderModule m : replaced_) vkDestroyShaderModule(dev_, m, nullptr);
    if (cache_) vkDestroyPipelineCache(dev_, cache_, nullptr);
}

void ShaderStore::read(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return;
    char magic[8];
    long good = 0;
    std::vector<StoredPipeline> stored;
    if (std::fread(magic, 1, 8, f) == 8 && std::memcmp(magic, kMagic, 8) == 0) {
        good = 8;
        uint32_t head[2];
        std::vector<uint8_t> data;
        while (std::fread(head, 4, 2, f) == 2 && head[1] <= kMaxRecord) {
            data.resize(head[1]);
            if (std::fread(data.data(), 1, head[1], f) != head[1]) break;
            if (head[0] == kModule && head[1] > 8 && head[1] % 4 == 0) {
                uint64_t key;
                std::memcpy(&key, data.data(), 8);
                std::vector<uint32_t>& spirv = modules_[key].spirv;
                spirv.resize((head[1] - 8) / 4);
                std::memcpy(spirv.data(), data.data() + 8, head[1] - 8);
            } else if (head[0] == kPipeline && head[1] == sizeof(StoredPipeline)) {
                std::memcpy(&stored.emplace_back(), data.data(), sizeof(StoredPipeline));
            } else {
                break;
            }
            good = std::ftell(f);
        }
    }
    std::fclose(f);
    // What follows the last whole record (a run that was ended in the middle of a write) goes.
    std::error_code ec;
    if (uintmax_t(good) != std::filesystem::file_size(path, ec)) std::filesystem::resize_file(path, uintmax_t(good), ec);
    for (auto& [key, m] : modules_)
        if ((m.handle = create(m.spirv))) key_of_[m.handle] = key;
    for (const StoredPipeline& s : stored) {
        const auto vs = modules_.find(s.vs), fs = modules_.find(s.fs);
        if (vs == modules_.end() || fs == modules_.end() || !vs->second.handle || !fs->second.handle) continue;
        PipelineKey k;
        std::memcpy(&k, &s.state, sizeof(k));
        k.vs = vs->second.handle;
        k.fs = fs->second.handle;
        if (pipelines_.try_emplace(k).second) ahead_.push_back(k);
    }
}

void ShaderStore::write(uint32_t kind, const void* a, size_t a_size, const void* b, size_t b_size) {
    if (!file_) return;
    const uint32_t head[2] = {kind, uint32_t(a_size + b_size)};
    std::fwrite(head, 4, 2, file_);
    std::fwrite(a, 1, a_size, file_);
    if (b_size) std::fwrite(b, 1, b_size, file_);
    std::fflush(file_);
}

VkShaderModule ShaderStore::create(const std::vector<uint32_t>& spirv) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = spirv.size() * 4;
    ci.pCode = spirv.data();
    VkShaderModule m = VK_NULL_HANDLE;
    if (const VkResult r = vkCreateShaderModule(dev_, &ci, nullptr, &m); r != VK_SUCCESS) {
        SLY4_ERROR("vkCreateShaderModule: %d", int(r));
        return VK_NULL_HANDLE;
    }
    return m;
}

VkShaderModule ShaderStore::module(uint64_t key, const std::vector<uint32_t>& spirv, const std::string& recipe) {
    if (recipe_file_ && !recipe.empty() && recipes_.insert(key).second) {
        std::fprintf(recipe_file_, "%c %016" PRIx64 " %s\n", recipe[0], key, recipe.c_str() + 2);
        std::fflush(recipe_file_);
    }
    Module& m = modules_[key];
    if (m.handle && m.spirv == spirv) return m.handle;
    if (m.handle) replaced_.push_back(m.handle);
    m.spirv = spirv;
    m.handle = create(spirv);
    if (!m.handle) return VK_NULL_HANDLE;
    key_of_[m.handle] = key;
    write(kModule, &key, 8, spirv.data(), spirv.size() * 4);
    return m.handle;
}

VkPipeline ShaderStore::pipeline(const PipelineKey& k) {
    const double t0 = now_ms();
    bool fresh;
    {
        std::unique_lock<std::mutex> g(lock_);
        const auto [it, added] = pipelines_.try_emplace(k);
        Pipeline& p = it->second;  // stays in place when others are added
        fresh = added;
        if (p.state == Pipeline::Working) done_.wait(g, [&] { return p.state == Pipeline::Done; });
        if (p.state == Pipeline::Done) return p.handle;
        p.state = Pipeline::Working;
    }
    const VkPipeline h = build_(cache_, k);
    {
        std::lock_guard<std::mutex> g(lock_);
        pipelines_[k] = {Pipeline::Done, h};
    }
    if (fresh && h) {
        StoredPipeline s;
        std::memset(&s, 0, sizeof(s));
        s.vs = key_of_[k.vs];
        s.fs = key_of_[k.fs];
        std::memcpy(&s.state, &k, sizeof(k));
        s.state.vs = s.state.fs = VK_NULL_HANDLE;
        write(kPipeline, &s, sizeof(s));
    }
    const double ms = now_ms() - t0;
    ++late_;
    late_ms_ += ms;
    slowest_ms_ = std::max(slowest_ms_, ms);
    return h;
}

void ShaderStore::compile_ahead() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    for (size_t i; !stop_ && (i = next_.fetch_add(1)) < ahead_.size();) {
        const PipelineKey& k = ahead_[i];
        {
            std::lock_guard<std::mutex> g(lock_);
            Pipeline& p = pipelines_.find(k)->second;
            if (p.state != Pipeline::Waiting) continue;
            p.state = Pipeline::Working;
        }
        const VkPipeline h = build_(cache_, k);
        {
            std::lock_guard<std::mutex> g(lock_);
            pipelines_.find(k)->second = {Pipeline::Done, h};
        }
        done_.notify_all();
        ++ready_;
    }
}

void ShaderStore::save_driver_cache() {
    if (dir_.empty() || !cache_) return;
    size_t size = 0;
    if (vkGetPipelineCacheData(dev_, cache_, &size, nullptr) != VK_SUCCESS || !size) return;
    std::vector<uint8_t> data(size);
    if (vkGetPipelineCacheData(dev_, cache_, &size, data.data()) != VK_SUCCESS) return;
    const std::string path = dir_ + "/driver_cache.bin", tmp = path + ".tmp";
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return;
    const bool whole = std::fwrite(data.data(), 1, size, f) == size;
    if (std::fclose(f) != 0 || !whole) return;
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
}

std::string ShaderStore::summary() const {
    char b[200];
    std::snprintf(b, sizeof(b), "%zu pipelines of earlier runs compiled ahead, %zu compiled while the game waited (%.0f ms, slowest %.1f ms)",
                  ready_.load(), late_, late_ms_, slowest_ms_);
    return b;
}

}  // namespace sly4::rsx
