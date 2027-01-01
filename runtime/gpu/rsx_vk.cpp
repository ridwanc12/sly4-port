#include "gpu/rsx_vk.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>

#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <future>
#include <map>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "core/endian.h"
#include "core/log.h"
#include "core/png.h"
#include "gpu/brightness.h"
#include "gpu/depth_pass.h"
#include "gpu/rsx_shader_util.h"
#include "gpu/rsx_shaders.h"
#include "gpu/rsx_texture.h"
#include "gpu/button_pictures.h"
#include "gpu/effect_list.h"
#include "gpu/shader_store.h"
#include "gpu/smaa.h"
#include "gpu/vertex_mirror.h"
#include "gpu/spirv.h"
#include "rsx/rsx.h"
#include "memory/write_watch.h"

namespace sly4::rsx {

namespace {

using namespace sly4::vk;
using namespace nv4097;

constexpr VkDeviceSize kRingSize = 128ull << 20;
// The mirror of the video memory follows the ring in the same buffer, behind the slack for the last uniform block.
constexpr VkDeviceSize kMirrorAt = kRingSize + (1ull << 20);
// Behind the mirror, the indices of draws that stay the same, in the byte order of the card.
constexpr VkDeviceSize kIndicesAt = kMirrorAt + VertexMirror::kSize, kIndicesSize = 24ull << 20;
// The PS3 holds less than this at a time. Cards may allow only 4096 allocations.
constexpr size_t kMostTextures = 2400, kMostFragmentCode = 1000;
constexpr VkDeviceSize kMostTextureBytes = 1ull << 30;
constexpr uint64_t kTextureRest = 600;  // flips a texture or a fragment program must be unused before it can go
constexpr uint32_t kMaxSets = 4096;
constexpr uint32_t kDrawsPerSubmission = 64;  // the least worth handing to the GPU before the frame ends
constexpr VkDeviceSize kFsConstantsRange = 32768;  // all a program of the largest size can hold, and the alpha reference
constexpr uint32_t kTextureUnits = 16;
constexpr uint64_t kClearVsKey = 0x5C1EA5000000000Bull, kClearFsKey = 0x5C1EA5000000000Full;  // not program hashes
// Whether the RSX winding is mirrored in Vulkan's framebuffer coordinates (see draw()).
constexpr bool kMirroredWinding = false;

bool ok(VkResult r, const char* what) {
    if (r == VK_SUCCESS) return true;
    SLY4_ERROR("RSX/Vulkan: %s failed: %s", what, result_name(r));
    return false;
}

struct Image {
    uint64_t id = 0;  // never used again, unlike Vulkan handles
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    uint32_t width = 0, height = 0, layers = 1, levels = 1;  // surfaces: in PS3 pixels
    uint32_t real_width = 0, real_height = 0;                // of the Vulkan image
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    uint64_t hash = 0;          // textures: hash of the guest bytes uploaded
    uint64_t watched = 0;  // textures: WriteWatch stamp of the last check
    uint64_t rests_since = 0;    // textures: RestWatch time from which its pages rest, 0 if they do not
    uint16_t alike = 0;          // textures: checks without a change before that
    uint8_t touched = 0;         // textures: times a write ended the rest
    uint64_t hashed_flip = ~0ull;  // textures: the frame the bytes were last hashed in
    uint64_t used_flip = 0;        // textures: the frame of the last use
    VkDeviceSize bytes = 0;        // on the card
    GuestAddr src = 0;
    uint32_t src_size = 0;      // textures: the guest bytes they come from
    // Surfaces: where the up-to-date copy is. gpu_dirty: drawn since guest memory was last
    // written from it; cpu_dirty: guest memory written behind the GPU's back (2D copies).
    bool cpu_dirty = false, gpu_dirty = false;
    uint32_t pitch = 0, guest_format = 0;  // color surfaces: bytes per line, SET_SURFACE_FORMAT color
    uint64_t writes = 0;  // depth surfaces: draws and clears that wrote them (conversions follow it)
    GuestAddr addr = 0;   // surfaces: where they live in guest memory
    bool tracked = false;  // surfaces: their memory is watched for writes (track_writes)
    ButtonSheet buttons = ButtonSheet::None;
    bool new_buttons = false;  // the sheet was changed for the controller
};

DepthPass::Picture as_picture(const Image& img) {
    return {img.id, img.image, img.format, img.view, img.real_width, img.real_height};
}

// Byte offsets of R, G, B and A in a pixel of a 32-bit color surface in guest memory, or
// false for the formats that are not kept in sync with memory (16-bit, float, B8, G8B8).
bool surface_byte_order(uint32_t format, uint32_t (&o)[4]) {
    static constexpr uint32_t argb[4] = {1, 2, 3, 0}, abgr[4] = {3, 2, 1, 0};
    switch (format) {
        case 4: case 5: case 8: std::memcpy(o, argb, sizeof(o)); return true;     // X8R8G8B8, A8R8G8B8
        case 14: case 15: case 16: std::memcpy(o, abgr, sizeof(o)); return true;  // X8B8G8R8, A8B8G8R8
        default: return false;
    }
}

// A depth texture (DEPTH24_D8, DEPTH16 and their float forms) with a compare function in
// TEXTURE_ADDRESS (bits 28-30): a shadow map, sampled with a comparison.
bool shadow_texture(const Texture& t) {
    const uint32_t f = t.base_format();
    return f >= 0x90 && f <= 0x93 && ((t.address >> 28) & 7) != 0;
}

// A row of 32-bit pixels between the host's RGBA and a surface format in memory: A8R8G8B8 is
// RGBA with its bytes rotated, A8B8G8R8 with them reversed, so whole words at a time
// (byte by byte, writing back a 1280x720 frame cost ~10 ms).
void rgba_to_guest(uint8_t* dst, const uint8_t* src, uint32_t pixels, bool argb) {
    for (uint32_t i = 0; i < pixels; ++i) {
        uint32_t v;
        std::memcpy(&v, src + 4 * i, 4);
        v = argb ? (v << 8) | (v >> 24) : __builtin_bswap32(v);
        std::memcpy(dst + 4 * i, &v, 4);
    }
}
void guest_to_rgba(uint8_t* dst, const uint8_t* src, uint32_t pixels, bool argb) {
    for (uint32_t i = 0; i < pixels; ++i) {
        uint32_t v;
        std::memcpy(&v, src + 4 * i, 4);
        v = argb ? (v >> 8) | (v << 24) : __builtin_bswap32(v);
        std::memcpy(dst + 4 * i, &v, 4);
    }
}

// For clears of some color channels only (Renderer::clear_channels): a triangle over the
// whole target (gl_VertexIndex 0, 1, 2 at (-1,-1), (3,-1), (-1,3)) and a fragment shader
// writing 1.0, which the blend factors CONSTANT_COLOR/ZERO turn into the blend constants.
std::vector<uint32_t> full_target_vs() {
    spv::Builder b;
    const spv::Id f = b.t_float(), v4 = b.t_vec4(), i = b.t_int(), bl = b.t_bool();
    const spv::Id index = b.variable(b.t_pointer(spv::Input, i), spv::Input);
    b.decorate(index, spv::BuiltIn, {spv::VertexIndex});
    const spv::Id position = b.variable(b.t_pointer(spv::Output, v4), spv::Output);
    b.decorate(position, spv::BuiltIn, {spv::Position});
    const spv::Id fn = b.begin_function(b.t_void(), b.t_function(b.t_void()));
    const spv::Id n = b.op(spv::OpLoad, i, {index});
    const spv::Id x = b.op(spv::OpSelect, f, {b.op(spv::OpIEqual, bl, {n, b.c_int(1)}), b.c_float(3), b.c_float(-1)});
    const spv::Id y = b.op(spv::OpSelect, f, {b.op(spv::OpIEqual, bl, {n, b.c_int(2)}), b.c_float(3), b.c_float(-1)});
    b.op_void(spv::OpStore, {position, b.op(spv::OpCompositeConstruct, v4, {x, y, b.c_float(0), b.c_float(1)})});
    b.op_void(spv::OpReturn, {});
    b.end_function();
    b.entry_point(spv::Vertex, fn, "main", {index, position});
    return b.finish();
}
std::vector<uint32_t> ones_fs() {
    spv::Builder b;
    const spv::Id out = b.variable(b.t_pointer(spv::Output, b.t_vec4()), spv::Output);
    b.decorate(out, spv::Location, {0});
    const spv::Id fn = b.begin_function(b.t_void(), b.t_function(b.t_void()));
    b.op_void(spv::OpStore, {out, b.c_vec4(1, 1, 1, 1)});
    b.op_void(spv::OpReturn, {});
    b.end_function();
    b.entry_point(spv::Fragment, fn, "main", {out});
    b.execution_mode(fn, spv::OriginUpperLeft);
    return b.finish();
}

// Everything a pipeline depends on besides the dynamic state.
struct TextureKey {
    GuestAddr ea;
    uint32_t format, width, height, pitch, remap, dimension;
    bool operator==(const TextureKey& o) const { return std::memcmp(this, &o, sizeof(*this)) == 0; }
};
struct TextureKeyHash {
    size_t operator()(const TextureKey& k) const { return size_t(hash_bytes(&k, sizeof(k))); }
};

VkBlendFactor blend_factor(uint32_t gl) {
    switch (gl) {
        case 0: return VK_BLEND_FACTOR_ZERO;
        case 1: return VK_BLEND_FACTOR_ONE;
        case 0x300: return VK_BLEND_FACTOR_SRC_COLOR;
        case 0x301: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 0x302: return VK_BLEND_FACTOR_SRC_ALPHA;
        case 0x303: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 0x304: return VK_BLEND_FACTOR_DST_ALPHA;
        case 0x305: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 0x306: return VK_BLEND_FACTOR_DST_COLOR;
        case 0x307: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 0x308: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        case 0x8001: return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case 0x8002: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        case 0x8003: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
        case 0x8004: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        default: return VK_BLEND_FACTOR_ONE;
    }
}
VkBlendOp blend_op(uint32_t gl) {
    switch (gl) {
        case 0x8007: return VK_BLEND_OP_MIN;
        case 0x8008: return VK_BLEND_OP_MAX;
        case 0x800A: return VK_BLEND_OP_SUBTRACT;
        case 0x800B: return VK_BLEND_OP_REVERSE_SUBTRACT;
        default: return VK_BLEND_OP_ADD;
    }
}
VkStencilOp stencil_op(uint32_t gl) {
    switch (gl) {
        case 0: return VK_STENCIL_OP_ZERO;
        case 0x1E01: return VK_STENCIL_OP_REPLACE;
        case 0x1E02: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        case 0x1E03: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
        case 0x150A: return VK_STENCIL_OP_INVERT;
        case 0x8507: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
        case 0x8508: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
        default: return VK_STENCIL_OP_KEEP;
    }
}
VkCompareOp compare_op(uint32_t gl) { return VkCompareOp(gl >= 0x200 && gl <= 0x207 ? gl - 0x200 : 7); }

VkSamplerAddressMode address_mode(uint32_t m) {
    switch (m) {
        case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case 4: case 7: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        case 6: case 8: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
        default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

// Bytes one attribute takes in guest memory (inline arrays pad each to 4 bytes).
uint32_t attribute_bytes(const VertexArray& a) {
    switch (a.type) {
        case VertexType::F: return 4 * a.size;
        case VertexType::S1: case VertexType::SF: case VertexType::S32K: return 2 * a.size;
        case VertexType::UB: case VertexType::UB256: return a.size;
        case VertexType::CMP: return 4;
        default: return 4 * a.size;
    }
}

// Big-endian indices to host order. Returns the largest and smallest one, leaving out the
// value that restarts a primitive (`restart`, all ones, when it does).
struct IndexRange {
    uint32_t lo = UINT32_MAX, hi = 0;
    bool restarts = false;
};
template <typename T>
void swap_indices(const uint8_t* src, uint32_t n, bool restart, T* out, IndexRange& r) {
    constexpr bool wide = sizeof(T) == 4;
    constexpr uint32_t kStep = 32 / sizeof(T);
    const __m256i order = wide ? _mm256_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12, 3, 2, 1, 0, 7, 6, 5, 4,
                                                  11, 10, 9, 8, 15, 14, 13, 12)
                               : _mm256_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14, 1, 0, 3, 2, 5, 4, 7, 6,
                                                  9, 8, 11, 10, 13, 12, 15, 14);
    const __m256i ones = _mm256_set1_epi32(-1);
    __m256i lo = ones, hi = _mm256_setzero_si256(), any = _mm256_setzero_si256();
    uint32_t i = 0;
    for (; i + kStep <= n; i += kStep) {
        const __m256i v = _mm256_shuffle_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i * sizeof(T))), order);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), v);
        const __m256i marks = restart ? (wide ? _mm256_cmpeq_epi32(v, ones) : _mm256_cmpeq_epi16(v, ones)) : _mm256_setzero_si256();
        const __m256i kept = _mm256_andnot_si256(marks, v);
        any = _mm256_or_si256(any, marks);
        lo = wide ? _mm256_min_epu32(lo, v) : _mm256_min_epu16(lo, v);
        hi = wide ? _mm256_max_epu32(hi, kept) : _mm256_max_epu16(hi, kept);
    }
    T los[kStep], his[kStep];
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(los), lo);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(his), hi);
    r.restarts |= !_mm256_testz_si256(any, any);
    if (i)
        for (uint32_t k = 0; k < kStep; ++k) {
            if (!(restart && los[k] == T(~T(0)))) r.lo = std::min(r.lo, uint32_t(los[k]));
            r.hi = std::max(r.hi, uint32_t(his[k]));
        }
    for (; i < n; ++i) {
        const T v = load_be<T>(src + i * sizeof(T));
        out[i] = v;
        if (restart && v == T(~T(0))) {
            r.restarts = true;
            continue;
        }
        r.lo = std::min(r.lo, uint32_t(v));
        r.hi = std::max(r.hi, uint32_t(v));
    }
}

class Renderer final : public VulkanRenderer {
public:
    Renderer(VulkanContext& ctx, const VulkanRendererOptions& opt) : ctx_(ctx), opt_(opt), dev_(ctx.device()) {}
    ~Renderer() override;
    bool init();

    void clear(GuestMemory& mem, const State& s, uint32_t mask) override;
    void draw(GuestMemory& mem, const State& s, const DrawCommand& d) override;
    void flip(GuestMemory& mem, const State& s, uint32_t buffer) override;
    void sync(GuestMemory&) override { submit_and_wait(); }
    void flush(GuestMemory& mem, GuestAddr ea, uint32_t size) override;
    bool scaled_copy(GuestMemory& mem, const ScaledCopy& c) override;
    bool scaled_depth_copy(const ScaledCopy& c);
    bool ready_depth_pass();
    void limit_textures();
    void log_memory() const;
    bool draw_depth(Image& from, const DepthPass::Rect& src, Image& to, const DepthPass::Rect& dst);
    Image* surface_holding(GuestAddr ea, uint32_t pitch, uint32_t& x, uint32_t& y, GuestAddr& base, bool depth = false);
    void invalidate(GuestAddr ea, uint32_t size) override;
    VulkanContext::Source front() override {
        std::lock_guard<std::mutex> lk(front_lock_);
        return front_source_;
    }
    void summary() override;

private:
    VulkanContext& ctx_;
    VulkanRendererOptions opt_;
    VkDevice dev_;
    VkPhysicalDeviceMemoryProperties memprops_{};
    VkFormat depth_format_ = VK_FORMAT_D24_UNORM_S8_UINT;
    bool depth_blit_ = true;  // the card can copy depth in another size

    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;  // the one being recorded
    std::vector<VkCommandBuffer> free_cmds_;
    bool recording_ = false;
    uint32_t draws_pending_ = 0;  // recorded since the last submission

    // Work the GPU has. The queue sets timeline_ to a submission's number when it is done,
    // and what the submission used is free from then on.
    struct Submission {
        uint64_t number;
        VkCommandBuffer cmd;
        uint64_t ring_end;
        std::vector<std::unique_ptr<Image>> retired;
    };
    static constexpr uint32_t kMaxInFlight = 64;
    std::deque<Submission> in_flight_;
    VkSemaphore timeline_ = VK_NULL_HANDLE;
    uint64_t submitted_ = 0;
    VkQueryPool queries_ = VK_NULL_HANDLE;  // begin and end time of each submission
    double tick_ns_ = 1;

    VkBuffer ring_ = VK_NULL_HANDLE;
    VkDeviceMemory ring_memory_ = VK_NULL_HANDLE;
    uint8_t* ring_map_ = nullptr;
    uint64_t ring_head_ = 0, ring_tail_ = 0;  // bytes ever taken and given back
    uint64_t ring_epoch_ = 1;                 // changes when earlier allocations may no longer be used
    VertexMirror mirror_;
    bool mirror_started_ = false;
    RestWatch rest_;
    void apply_touches() {
        if (const auto& pages = rest_.refresh(); !pages.empty()) mirror_.written(pages, submitted_ + 1);
    }
    // Indices kept behind the mirror, by where they came from. Valid while their pages rest.
    struct KeptIndices {
        GuestAddr ea = 0;
        uint32_t count = 0;
        bool wide = false, marks = false, restarts = false;
        uint32_t lo = 0, hi = 0;
        uint64_t since = 0;
        VkDeviceSize at = 0;
    };
    std::vector<KeptIndices> kept_indices_ = std::vector<KeptIndices>(1u << 14);
    VkDeviceSize kept_indices_end_ = 0;
    VkBuffer convert_ = VK_NULL_HANDLE;  // depth -> color conversions, on the GPU
    VkDeviceMemory convert_memory_ = VK_NULL_HANDLE;
    VkDeviceSize convert_size_ = 0;
    VkBuffer readback_ = VK_NULL_HANDLE;
    VkDeviceMemory readback_memory_ = VK_NULL_HANDLE;
    uint8_t* readback_map_ = nullptr;
    VkDeviceSize readback_size_ = 0;

    VkDescriptorSetLayout buffer_layout_ = VK_NULL_HANDLE, texture_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool buffer_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet buffer_set_ = VK_NULL_HANDLE;  // set 0: parts of the ring, at dynamic offsets
    // Set 1, the textures: one set for each combination used in a frame.
    struct Frame {
        VkDescriptorPool pool = VK_NULL_HANDLE;
        std::unordered_map<uint64_t, VkDescriptorSet> sets;
        uint64_t last = 0;  // its last submission
    };
    static constexpr uint32_t kFrames = 3;
    Frame frames_[kFrames];
    uint32_t frame_ = 0;
    uint64_t frames_begun_ = 0;

    std::map<GuestAddr, std::unique_ptr<Image>> surfaces_;
    std::unordered_map<TextureKey, std::unique_ptr<Image>, TextureKeyHash> textures_;
    std::unique_ptr<Image> dummy2d_, dummy3d_, dummy_cube_, dummy_depth_;
    std::vector<std::unique_ptr<Image>> retired_;  // destroyed when the GPU is done with what is recorded
    std::unordered_map<uint64_t, VkShaderModule> modules_;
    std::unordered_set<uint64_t> failed_;                // programs that did not translate
    std::unique_ptr<ShaderStore> store_ = std::make_unique<ShaderStore>();
    std::unordered_map<PipelineKey, VkPipeline, PipelineKeyHash> pipelines_;
    std::map<std::array<uint32_t, 3>, VkSampler> samplers_;  // filter, address, LOD bits of CONTROL0

    // The last vertex program scanned, and fragment programs by address with the bytes they
    // had (without the constants, which the game rewrites in place).
    uint64_t vp_version_ = 0;
    uint32_t vp_start_ = 0;
    VertexProgramInfo vp_info_;
    struct FragmentCode {
        FragmentProgramInfo info;
        std::vector<uint8_t> bytes;
        std::vector<std::pair<uint32_t, uint32_t>> parts;  // offset and size of the code between constants
        uint64_t used_flip = 0;
    };
    std::unordered_map<GuestAddr, FragmentCode> fragment_code_;

    // Vertex constants already in the ring.
    uint64_t constants_version_ = 0, constants_epoch_ = 0;
    uint32_t constants_count_ = 0;
    VkDeviceSize constants_at_ = 0;

    // What each unit sampled last. Valid while the registers and texture_epoch_ stay the same:
    // it changes with anything that could make texture() return something else.
    struct Unit {
        Texture regs{};
        uint64_t version = 0;  // of the registers
        uint32_t dims = 0;
        bool shadow = false;
        uint64_t epoch = 0;
        VkDescriptorImageInfo info{};
        uint64_t image_id = 0;
    };
    Unit units_[kTextureUnits];

    // What the last draw made of groups of registers, valid while their versions stay the same.
    struct VertexStage {
        uint64_t arrays = 0, program = 0;
        uint32_t start = 0;
        bool inlined = false;
        VertexArray array[kVertexAttributes];
        VertexFormats formats;
        VkShaderModule module = VK_NULL_HANDLE;
    } vertex_stage_;
    struct FragmentStage {
        uint64_t program = 0;
        FragmentProgramKey key{};
        VkShaderModule module = VK_NULL_HANDLE;
    } fragment_stage_;
    struct TextureSet {
        uint64_t key[2 * kTextureUnits];
        uint32_t bytes = 0, used = 0;
        uint64_t frame = 0;  // frames_begun_ when it was made
        VkDescriptorSet set = VK_NULL_HANDLE;
    } texture_set_;
    PipelineKey pipeline_key_;
    uint64_t pipeline_version_ = 0;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    uint64_t texture_epoch_ = 1;
    uint64_t textures_dropped_ = 0;
    size_t most_textures_ = 0, most_fragment_code_ = 0;
    VkDeviceSize most_texture_bytes_ = 0;
    bool from_memory_ = false;  // texture() returned an image of plain memory

    struct Rules {
        bool offset = false;  // moves the depth of triangles, against shadows of a surface on itself
        float offset_units = 0, offset_slope = 0;
        bool bounds = false;  // draws only where the depth is between these two
        float nearest = 0, farthest = 1;
        float line_width = 1;
        bool operator==(const Rules&) const = default;
    };
    Rules rules_of(const State& s, uint32_t topology) const;
    void set_rules(const Rules& r);
    VkRect2D scissor_of(const State& s) const;
    float widest_line_ = 1;

    // What the command buffer has bound already.
    struct Bound {
        bool any = false;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet textures = VK_NULL_HANDLE;
        uint32_t offsets[3] = {};
        uint32_t width = 0, height = 0;
        VkRect2D scissor{};
        uint32_t blend = 0, stencil = 0;
        Rules rules;
        uint64_t raster = 0;  // version of the registers
        VkPrimitiveTopology topology{};
        const Image* depth = nullptr;
        VkIndexType index_type = VK_INDEX_TYPE_MAX_ENUM;  // the whole ring is bound
    } bound_;

    // Current render targets.
    Surface surface_regs_{};      // the registers color_ and depth_ were found with
    uint64_t surface_version_ = 0;
    uint64_t surface_epoch_ = 1;  // changes with surfaces_ and their cpu_dirty
    uint64_t targets_epoch_ = 0;
    Image* color_ = nullptr;
    Image* depth_ = nullptr;
    uint32_t target_w_ = 0, target_h_ = 0;
    bool rendering_ = false;

    // The front image the window shows.
    std::mutex front_lock_;
    std::vector<std::unique_ptr<Image>> fronts_;  // never destroyed while running (the window may read them)
    VulkanContext::Source front_source_{};
    uint64_t flips_ = 0;
    std::vector<std::future<void>> png_writes_;

    // Counters.
    WriteWatch write_watch_;
    uint64_t draws_ = 0, skipped_ = 0, texture_uploads_ = 0, flushes_ = 0, gpu_copies_ = 0, hashed_bytes_ = 0, vertex_bytes_ = 0;
    uint64_t image_ids_ = 0;
    uint64_t cpu_overwrites_ = 0;  // surfaces the CPU wrote over before they were read back

    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want);
    bool make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& b, VkDeviceMemory& m, uint8_t** map,
                     bool cached = false);
    std::unique_ptr<Image> make_image(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage,
                                      VkImageAspectFlags aspect, const VkComponentMapping& swizzle = {},
                                      VkImageViewType view_type = VK_IMAGE_VIEW_TYPE_2D, uint32_t depth = 1,
                                      uint32_t layers = 1, uint32_t levels = 1);
    void destroy(Image& img);

    // Surfaces are scale_ times larger than on the PS3. All sizes and positions stay in PS3 pixels, px() gives ours.
    double scale_ = 1;
    std::map<std::array<uint32_t, 3>, std::unique_ptr<Image>> native_;  // by format, width and height
    uint32_t px(uint32_t v) const { return uint32_t(v * scale_ + 0.5); }
    std::unique_ptr<Image> make_surface(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                                        const VkComponentMapping& swizzle = {});
    // An image of the PS3's size to exchange img with guest memory: img itself when it has that size.
    Image* native_size(Image& img);
    void resample(Image& from, Image& to);
    void smooth(Image& img);
    std::unique_ptr<Smaa> smaa_;
    std::unique_ptr<Brightness> brightness_;
    std::unique_ptr<DepthPass> depth_pass_;
    bool smooth_due_ = false;  // the game copied a picture out to be smoothed
    uint64_t smoothed_ = 0;

    VkCommandBuffer cmd();
    uint64_t work_done() const { return in_flight_.empty() ? submitted_ : in_flight_.front().number - 1; }
    void submit();
    void wait(uint64_t number);
    void reclaim(uint64_t done);
    void submit_and_wait();
    // Takes a surface out of use, with what the GPU drew into it.
    void drop_surface(GuestAddr ea);
    // No other surface starts in these bytes.
    bool free_behind(GuestAddr ea, uint32_t bytes) const;
    // The surface at ea, made larger with its contents.
    Image* resize_surface(GuestMemory& mem, GuestAddr ea, uint32_t w, uint32_t h);
    void next_frame();
    void transition(Image& img, VkImageLayout layout);
    VkDeviceSize ring_alloc(VkDeviceSize size, VkDeviceSize align = 16);

    bool bind_targets(GuestMemory& mem, const State& s);
    bool ensure_readback(VkDeviceSize bytes);
    void flush_depth(GuestMemory& mem, GuestAddr addr, Image& img);
    void drawn(Image& img);
    void track(Image& img);
    void apply_cpu_writes();
    void forget(Image& img);
    // Guest memory -> a color surface written by the CPU (cpu_dirty).
    void upload_surface(GuestMemory& mem, GuestAddr ea, Image& img);
    static uint32_t surface_bytes(const Image& img) { return (img.pitch ? img.pitch : img.width * 4) * img.height; }
    void begin_rendering();
    void end_rendering();
    void clear_channels(const State& s, uint32_t mask, const float color[4]);

    // The vertices, indices and constants of a draw, in the ring.
    struct Geometry {
        VertexFormats formats;
        uint32_t count = 0;  // vertices, or indices
        bool indexed = false, restart = false;
        VkIndexType index_type = VK_INDEX_TYPE_UINT16;
        VkDeviceSize index_at = 0, constants_at = 0, draw_at = 0;
    };
    static VertexFormats vertex_formats(const VertexArray (&arrays)[kVertexAttributes], uint32_t base, bool inlined, uint32_t inputs);
    bool gather(GuestMemory& mem, const State& s, const DrawCommand& d, const VertexProgramInfo& vpi,
                VkPrimitiveTopology topology, Geometry& g);
    bool gather_indices(GuestMemory& mem, const State& s, const DrawCommand& d, VkPrimitiveTopology topology, Geometry& g,
                        uint32_t& lo, uint32_t& hi);
    const FragmentCode& fragment_code(GuestAddr ea, const uint8_t* bytes);
    VkDescriptorSet texture_set(uint32_t used);  // of the units

    VkShaderModule module(uint64_t key, const std::vector<uint32_t>& spirv, const std::string& recipe = {});
    Image* texture(GuestMemory& mem, const Texture& t, uint32_t dims);
    Image* depth_texture(const Texture& t);
    Image* depth_as_color(const Texture& t);
    bool copy_depth_bits(Image& img, uint32_t y, Image& part);
    bool compute_depth_color(Image& img, uint32_t y, Image& part);
    VkSampler sampler(const Texture& t);
    VkPipeline pipeline(const PipelineKey& key);
    VkPipeline build_pipeline(VkPipelineCache cache, const PipelineKey& key) const;
    void present_from(Image* src, GuestMemory& mem, const DisplayBuffer& db);
};

Renderer::~Renderer() {
    if (!dev_) return;
    vkDeviceWaitIdle(dev_);
    store_.reset();
    smaa_.reset();
    brightness_.reset();
    depth_pass_.reset();
    for (auto& [k, s] : samplers_) vkDestroySampler(dev_, s, nullptr);
    for (auto& [k, img] : surfaces_) destroy(*img);
    for (auto& [k, img] : textures_) destroy(*img);
    for (auto& img : retired_) destroy(*img);
    for (auto& img : fronts_) destroy(*img);
    for (auto& [k, img] : native_)
        if (img) destroy(*img);
    for (Image* img : {dummy2d_.get(), dummy3d_.get(), dummy_cube_.get(), dummy_depth_.get()})
        if (img) destroy(*img);
    for (Submission& f : in_flight_)
        for (auto& img : f.retired) destroy(*img);
    for (Frame& f : frames_)
        if (f.pool) vkDestroyDescriptorPool(dev_, f.pool, nullptr);
    if (buffer_pool_) vkDestroyDescriptorPool(dev_, buffer_pool_, nullptr);
    if (pipeline_layout_) vkDestroyPipelineLayout(dev_, pipeline_layout_, nullptr);
    if (buffer_layout_) vkDestroyDescriptorSetLayout(dev_, buffer_layout_, nullptr);
    if (texture_layout_) vkDestroyDescriptorSetLayout(dev_, texture_layout_, nullptr);
    if (queries_) vkDestroyQueryPool(dev_, queries_, nullptr);
    if (ring_) vkDestroyBuffer(dev_, ring_, nullptr);
    if (ring_memory_) vkFreeMemory(dev_, ring_memory_, nullptr);
    if (convert_) vkDestroyBuffer(dev_, convert_, nullptr);
    if (convert_memory_) vkFreeMemory(dev_, convert_memory_, nullptr);
    if (readback_) vkDestroyBuffer(dev_, readback_, nullptr);
    if (readback_memory_) vkFreeMemory(dev_, readback_memory_, nullptr);
    if (timeline_) vkDestroySemaphore(dev_, timeline_, nullptr);
    if (pool_) vkDestroyCommandPool(dev_, pool_, nullptr);
}

uint32_t Renderer::memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < memprops_.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memprops_.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}

bool Renderer::make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& b, VkDeviceMemory& m,
                           uint8_t** map, bool cached) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    if (!ok(vkCreateBuffer(dev_, &bi, nullptr, &b), "vkCreateBuffer")) return false;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev_, b, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    // What the CPU reads back wants cached memory: uncached, each byte read costs a trip over
    // the bus (reading a depth buffer back took ~0.2 s).
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    ai.memoryTypeIndex = cached ? memory_type(req.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) : UINT32_MAX;
    if (ai.memoryTypeIndex == UINT32_MAX) ai.memoryTypeIndex = memory_type(req.memoryTypeBits, host);
    if (ai.memoryTypeIndex == UINT32_MAX || !ok(vkAllocateMemory(dev_, &ai, nullptr, &m), "vkAllocateMemory"))
        return false;
    vkBindBufferMemory(dev_, b, m, 0);
    return ok(vkMapMemory(dev_, m, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(map)), "vkMapMemory");
}

std::unique_ptr<Image> Renderer::make_image(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage,
                                            VkImageAspectFlags aspect, const VkComponentMapping& swizzle,
                                            VkImageViewType view_type, uint32_t depth, uint32_t layers,
                                            uint32_t levels) {
    auto img = std::make_unique<Image>();
    img->id = ++image_ids_;
    img->format = f;
    img->aspect = aspect;
    img->width = img->real_width = w;
    img->height = img->real_height = h;
    img->layers = layers;
    img->levels = levels;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = view_type == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format = f;
    ci.extent = {w, h, depth};
    ci.mipLevels = levels;
    ci.arrayLayers = layers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (view_type == VK_IMAGE_VIEW_TYPE_CUBE) ci.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (!ok(vkCreateImage(dev_, &ci, nullptr, &img->image), "vkCreateImage")) return nullptr;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev_, img->image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX) ai.memoryTypeIndex = memory_type(req.memoryTypeBits, 0);
    if (!ok(vkAllocateMemory(dev_, &ai, nullptr, &img->memory), "vkAllocateMemory")) return nullptr;
    img->bytes = req.size;
    vkBindImageMemory(dev_, img->image, img->memory, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img->image;
    vi.viewType = view_type;
    vi.format = f;
    vi.components = swizzle;
    vi.subresourceRange = {aspect, 0, levels, 0, layers};
    if (!ok(vkCreateImageView(dev_, &vi, nullptr, &img->view), "vkCreateImageView")) return nullptr;
    return img;
}

std::unique_ptr<Image> Renderer::make_surface(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage,
                                              VkImageAspectFlags aspect, const VkComponentMapping& swizzle) {
    auto img = make_image(px(w), px(h), f, usage, aspect, swizzle);
    if (!img) return nullptr;
    img->width = w;
    img->height = h;
    return img;
}

Image* Renderer::native_size(Image& img) {
    if (img.width == img.real_width && img.height == img.real_height) return &img;
    auto& n = native_[{uint32_t(img.format), img.width, img.height}];
    if (!n) {
        const bool drawn = img.aspect != VK_IMAGE_ASPECT_COLOR_BIT && !depth_blit_;
        n = make_image(img.width, img.height, img.format,
                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                           (drawn ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : 0),
                       img.aspect);
    }
    return n.get();
}

void Renderer::resample(Image& from, Image& to) {
    if (&from == &to) return;
    if (from.aspect != VK_IMAGE_ASPECT_COLOR_BIT && !depth_blit_) {
        transition(to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkClearDepthStencilValue none{};
        const VkImageSubresourceRange all{to.aspect, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cmd(), to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &none, 1, &all);
        draw_depth(from, {0, 0, from.real_width, from.real_height}, to, {0, 0, to.real_width, to.real_height});
        return;
    }
    transition(from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {from.aspect, 0, 0, 1};
    blit.srcOffsets[1] = {int32_t(from.real_width), int32_t(from.real_height), 1};
    blit.dstOffsets[1] = {int32_t(to.real_width), int32_t(to.real_height), 1};
    // Depths are never mixed.
    vkCmdBlitImage(cmd(), from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                   from.aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
}

void Renderer::destroy(Image& img) {
    if (img.view) vkDestroyImageView(dev_, img.view, nullptr);
    if (img.image) vkDestroyImage(dev_, img.image, nullptr);
    if (img.memory) vkFreeMemory(dev_, img.memory, nullptr);
    img = Image{};
}

bool Renderer::init() {
    vkGetPhysicalDeviceMemoryProperties(ctx_.physical_device(), &memprops_);
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(ctx_.physical_device(), VK_FORMAT_D24_UNORM_S8_UINT, &fp);
    if (opt_.basic_depth || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
        depth_format_ = VK_FORMAT_D32_SFLOAT_S8_UINT;
    scale_ = opt_.scale;
    for (VkFormat f : {depth_format_, VK_FORMAT_D16_UNORM, VK_FORMAT_R8G8B8A8_UNORM}) {
        constexpr VkFormatFeatureFlags kBlit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        vkGetPhysicalDeviceFormatProperties(ctx_.physical_device(), f, &fp);
        const bool blit = (fp.optimalTilingFeatures & kBlit) == kBlit;
        if (f != VK_FORMAT_R8G8B8A8_UNORM) {
            depth_blit_ = depth_blit_ && blit && !opt_.basic_depth;
            continue;
        }
        if (scale_ == 1 || blit) continue;
        SLY4_WARN("RSX: this card cannot resize format %d: the picture keeps the size of the PS3", int(f));
        scale_ = 1;
    }

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = ctx_.queue_family();
    if (!ok(vkCreateCommandPool(dev_, &pci, nullptr, &pool_), "vkCreateCommandPool")) return false;
    VkSemaphoreTypeCreateInfo sti{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    sti.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    sci.pNext = &sti;
    if (!ok(vkCreateSemaphore(dev_, &sci, nullptr, &timeline_), "vkCreateSemaphore")) return false;
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qi.queryCount = 2 * kMaxInFlight;
    if (!ok(vkCreateQueryPool(dev_, &qi, nullptr, &queries_), "vkCreateQueryPool")) return false;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(ctx_.physical_device(), &props);
    tick_ns_ = double(props.limits.timestampPeriod);
    if (ctx_.features().wideLines) widest_line_ = props.limits.lineWidthRange[1];

    // The slack lets a uniform block that starts near the end be bound with its full range.
    static_assert(kMirrorAt >= kRingSize + kFsConstantsRange);
    if (!make_buffer(kIndicesAt + kIndicesSize,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     ring_, ring_memory_, &ring_map_))
        return false;

    const VkDescriptorType dynamic = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    const VkDescriptorSetLayoutBinding buffers[4] = {
        {0, dynamic, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
        {shader_if::kFsUniformBinding, dynamic, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {shader_if::kDrawBinding, dynamic, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
        {shader_if::kVertexBytesBinding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr}};
    VkDescriptorSetLayoutBinding units[kTextureUnits]{};
    for (uint32_t t = 0; t < kTextureUnits; ++t)
        units[t] = {t, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 4;
    li.pBindings = buffers;
    if (!ok(vkCreateDescriptorSetLayout(dev_, &li, nullptr, &buffer_layout_), "vkCreateDescriptorSetLayout")) return false;
    li.bindingCount = kTextureUnits;
    li.pBindings = units;
    if (!ok(vkCreateDescriptorSetLayout(dev_, &li, nullptr, &texture_layout_), "vkCreateDescriptorSetLayout")) return false;
    const VkDescriptorSetLayout layouts[2] = {buffer_layout_, texture_layout_};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = layouts;
    if (!ok(vkCreatePipelineLayout(dev_, &pli, nullptr, &pipeline_layout_), "vkCreatePipelineLayout")) return false;
    if (!store_->open(dev_, opt_.store_dir, {{kClearVsKey, full_target_vs()}, {kClearFsKey, ones_fs()}},
                      [this](VkPipelineCache cache, const PipelineKey& k) { return build_pipeline(cache, k); }, depth_format_))
        return false;

    const VkDescriptorPoolSize texture_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kTextureUnits * kMaxSets};
    const VkDescriptorPoolSize buffer_sizes[2] = {{dynamic, 3}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = kMaxSets;
    dpi.poolSizeCount = 1;
    dpi.pPoolSizes = &texture_size;
    for (Frame& f : frames_)
        if (!ok(vkCreateDescriptorPool(dev_, &dpi, nullptr, &f.pool), "vkCreateDescriptorPool")) return false;
    dpi.maxSets = 1;
    dpi.poolSizeCount = 2;
    dpi.pPoolSizes = buffer_sizes;
    if (!ok(vkCreateDescriptorPool(dev_, &dpi, nullptr, &buffer_pool_), "vkCreateDescriptorPool")) return false;
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = buffer_pool_;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &buffer_layout_;
    if (!ok(vkAllocateDescriptorSets(dev_, &dai, &buffer_set_), "vkAllocateDescriptorSets")) return false;
    const VkDescriptorBufferInfo infos[4] = {{ring_, 0, shader_if::kVsConstants * 16},
                                             {ring_, 0, kFsConstantsRange},
                                             {ring_, 0, shader_if::kDrawBlockSize},
                                             {ring_, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet writes[4]{};
    for (uint32_t i = 0; i < 4; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = buffer_set_;
        writes[i].dstBinding = buffers[i].binding;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = buffers[i].descriptorType;
        writes[i].pBufferInfo = &infos[i];
    }
    vkUpdateDescriptorSets(dev_, 4, writes, 0, nullptr);

    // 1x1 textures for units a program samples but the game left empty.
    const VkImageUsageFlags tex_usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    dummy2d_ = make_image(1, 1, VK_FORMAT_R8G8B8A8_UNORM, tex_usage, VK_IMAGE_ASPECT_COLOR_BIT);
    dummy3d_ = make_image(1, 1, VK_FORMAT_R8G8B8A8_UNORM, tex_usage, VK_IMAGE_ASPECT_COLOR_BIT, {},
                          VK_IMAGE_VIEW_TYPE_3D);
    dummy_cube_ = make_image(1, 1, VK_FORMAT_R8G8B8A8_UNORM, tex_usage, VK_IMAGE_ASPECT_COLOR_BIT, {},
                             VK_IMAGE_VIEW_TYPE_CUBE, 1, 6);
    // A shadow map nobody drew: far away everywhere (depth 1).
    dummy_depth_ = make_image(1, 1, VK_FORMAT_D16_UNORM, tex_usage, VK_IMAGE_ASPECT_DEPTH_BIT);
    if (!dummy2d_ || !dummy3d_ || !dummy_cube_ || !dummy_depth_) return false;
    transition(*dummy_depth_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearDepthStencilValue far_depth{1.0f, 0};
    const VkImageSubresourceRange depth_range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(cmd(), dummy_depth_->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &far_depth, 1,
                                &depth_range);
    transition(*dummy_depth_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    for (Image* img : {dummy2d_.get(), dummy3d_.get(), dummy_cube_.get()}) {
        transition(*img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue black{};
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, img->layers};
        vkCmdClearColorImage(cmd(), img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
        transition(*img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    submit_and_wait();
    SLY4_INFO("RSX/Vulkan: renderer ready (depth %s), scale %g",
              depth_format_ == VK_FORMAT_D24_UNORM_S8_UINT ? "D24S8" : "D32S8", scale_);
    return true;
}

// ---------------------------------------------------------------- commands
VkCommandBuffer Renderer::cmd() {
    if (recording_) return cmd_;
    if (free_cmds_.empty()) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool_;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkCommandBuffer fresh = VK_NULL_HANDLE;
        ok(vkAllocateCommandBuffers(dev_, &ai, &fresh), "vkAllocateCommandBuffers");
        free_cmds_.push_back(fresh);
    }
    cmd_ = free_cmds_.back();
    free_cmds_.pop_back();
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd_, &bi);  // resets it as well
    recording_ = true;
    bound_ = Bound{};
    const uint32_t q = uint32_t((submitted_ + 1) % kMaxInFlight) * 2;
    vkCmdResetQueryPool(cmd_, queries_, q, 2);
    vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries_, q);
    return cmd_;
}

// What was recorded goes to the GPU, without waiting for it.
void Renderer::submit() {
    if (!recording_) return;
    end_rendering();
    const uint64_t number = submitted_ + 1;
    vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries_, uint32_t(number % kMaxInFlight) * 2 + 1);
    vkEndCommandBuffer(cmd_);
    recording_ = false;
    draws_pending_ = 0;
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = cmd_;
    VkSemaphoreSubmitInfo done{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    done.semaphore = timeline_;
    done.value = number;
    done.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    si.signalSemaphoreInfoCount = 1;
    si.pSignalSemaphoreInfos = &done;
    {
        std::lock_guard<std::mutex> lk(ctx_.queue_lock());
        ok(vkQueueSubmit2(ctx_.queue(), 1, &si, VK_NULL_HANDLE), "vkQueueSubmit2");
    }
    submitted_ = number;
    in_flight_.push_back({number, cmd_, ring_head_, std::move(retired_)});
    retired_.clear();
    ++ring_epoch_;
    if (in_flight_.size() >= kMaxInFlight - 1) wait(in_flight_.front().number);
}

void Renderer::wait(uint64_t number) {
    VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wi.semaphoreCount = 1;
    wi.pSemaphores = &timeline_;
    wi.pValues = &number;
    ok(vkWaitSemaphores(dev_, &wi, UINT64_MAX), "vkWaitSemaphores");
    uint64_t done = 0;
    vkGetSemaphoreCounterValue(dev_, timeline_, &done);
    reclaim(std::max(done, number));
}

// Takes back what the submissions up to `done` used.
void Renderer::reclaim(uint64_t done) {
    while (!in_flight_.empty() && in_flight_.front().number <= done) {
        Submission& f = in_flight_.front();
        uint64_t t[2];
        if (vkGetQueryPoolResults(dev_, queries_, uint32_t(f.number % kMaxInFlight) * 2, 2, sizeof(t), t, 8,
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            add_gpu_time(uint64_t(double(t[1] - t[0]) * tick_ns_));
        ring_tail_ = f.ring_end;
        free_cmds_.push_back(f.cmd);
        for (auto& img : f.retired) destroy(*img);
        in_flight_.pop_front();
    }
}

void Renderer::submit_and_wait() {
    submit();
    wait(submitted_);
}

// The next set of descriptors, once the GPU is done with the frame that used it last. This
// also keeps the GPU at most kFrames - 1 frames behind.
void Renderer::next_frame() {
    submit();
    frames_[frame_].last = submitted_;
    frame_ = (frame_ + 1) % kFrames;
    ++frames_begun_;
    Frame& f = frames_[frame_];
    wait(f.last);
    if (!f.sets.empty()) vkResetDescriptorPool(dev_, f.pool, 0);
    f.sets.clear();
}

void Renderer::transition(Image& img, VkImageLayout layout) {
    if (img.layout == layout) return;
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = img.layout;
    b.newLayout = layout;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img.image;
    b.subresourceRange = {img.aspect, 0, img.levels, 0, img.layers};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd(), &dep);
    img.layout = layout;
    ++texture_epoch_;
}

VkDeviceSize Renderer::ring_alloc(VkDeviceSize size, VkDeviceSize align) {
    uint64_t at = (ring_head_ + align - 1) & ~(align - 1);
    if (at % kRingSize + size > kRingSize) at = (at / kRingSize + 1) * kRingSize;
    if (at + size - ring_tail_ > kRingSize) {
        submit();
        ++ring_epoch_;
        while (at + size - ring_tail_ > kRingSize && !in_flight_.empty()) wait(in_flight_.front().number);
    }
    ring_head_ = at + size;
    return at % kRingSize;
}

// ---------------------------------------------------------------- targets
VkFormat surface_color_format(uint32_t f) {
    switch (f) {
        case 3: return VK_FORMAT_R5G6B5_UNORM_PACK16;
        case 9: return VK_FORMAT_R8_UNORM;
        case 10: return VK_FORMAT_R8G8_UNORM;
        case 11: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case 12: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case 13: return VK_FORMAT_R32_SFLOAT;
        default: return VK_FORMAT_R8G8B8A8_UNORM;  // the 8-bit-per-channel ones
    }
}

void Renderer::drop_surface(GuestAddr ea) {
    const auto it = surfaces_.find(ea);
    if (it == surfaces_.end()) return;
    Image* img = it->second.get();
    if (img == color_ || img == depth_) end_rendering();
    if (color_ == img) color_ = nullptr;
    if (depth_ == img) depth_ = nullptr;
    forget(*img);
    retired_.push_back(std::move(it->second));
    surfaces_.erase(it);
}

bool Renderer::free_behind(GuestAddr ea, uint32_t bytes) const {
    const auto next = surfaces_.upper_bound(ea);
    return next == surfaces_.end() || next->first - ea >= bytes;
}

Image* Renderer::resize_surface(GuestMemory& mem, GuestAddr ea, uint32_t w, uint32_t h) {
    Image& old = *surfaces_.at(ea);
    const bool depth = old.aspect & VK_IMAGE_ASPECT_DEPTH_BIT;
    uint32_t o[4];
    const bool synced = old.format == VK_FORMAT_R8G8B8A8_UNORM && surface_byte_order(old.guest_format, o) && old.pitch >= w * 4;
    if (synced && old.pitch % 4 == 0) w = std::min(old.pitch / 4, 4096u);  // the whole lines, not a bit more each time
    w = std::max(w, old.width);
    h = std::max(h, old.height);
    auto img = make_surface(w, h, old.format,
                          (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) |
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                          old.aspect);
    if (!img) return nullptr;
    img->addr = ea;
    img->pitch = old.pitch;
    img->guest_format = old.guest_format;
    img->writes = old.writes + 1;
    if (synced) {  // the new part is what memory holds
        flush(mem, ea, surface_bytes(old));
        img->cpu_dirty = true;
    } else {
        end_rendering();
        transition(old, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition(*img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy region{};
        region.srcSubresource = region.dstSubresource = {old.aspect, 0, 0, 1};
        region.extent = {old.real_width, old.real_height, 1};
        vkCmdCopyImage(cmd(), old.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                       &region);
    }
    const bool drawn_to = !synced && old.gpu_dirty;
    drop_surface(ea);
    Image* p = img.get();
    surfaces_[ea] = std::move(img);
    if (drawn_to) drawn(*p);
    ++surface_epoch_;
    ++texture_epoch_;
    return p;
}

bool Renderer::bind_targets(GuestMemory& mem, const State& s) {
    apply_cpu_writes();
    if (targets_epoch_ == surface_epoch_ && surface_version_ == s.version(Group::Surface)) return true;
    const Surface sf = s.surface();
    if (targets_epoch_ == surface_epoch_ && std::memcmp(&sf, &surface_regs_, sizeof(sf)) == 0) {
        surface_version_ = s.version(Group::Surface);
        return true;
    }
    const uint32_t w = sf.x + sf.width, h = sf.y + sf.height;
    if (!w || !h || w > 4096 || h > 4096) return false;
    Image* color = nullptr;
    Image* depth = nullptr;
    // SET_SURFACE_COLOR_TARGET: 0 none, 1 A, 2 B, 0x13 A+B, ... (only the first is drawn to).
    const uint32_t t = sf.target & 0x1F;
    const int index = t == 0 ? -1 : t == 2 ? 1 : 0;
    // The size is that of the clipping region, which can be a part of the picture and change with
    // every pass: a picture keeps its contents and only grows.
    auto find = [&](GuestAddr ea, VkFormat f, uint32_t pitch, VkImageUsageFlags usage, VkImageAspectFlags aspect) -> Image* {
        if (auto it = surfaces_.find(ea); it != surfaces_.end() && it->second->format == f) {
            Image& img = *it->second;
            if (img.width == w && img.height == h) return &img;
            if (img.pitch == pitch && free_behind(ea, std::max(h, img.height) * pitch))
                return w <= img.width && h <= img.height ? &img : resize_surface(mem, ea, w, h);
        }
        drop_surface(ea);
        ++surface_epoch_;
        ++texture_epoch_;
        auto img = make_surface(w, h, f, usage, aspect);
        if (!img) return nullptr;
        Image* p = img.get();
        p->addr = ea;
        surfaces_[ea] = std::move(img);
        return p;
    };
    if (index >= 0) {
        const GuestAddr ea = location_address(sf.color_location[index], sf.color_offset[index]);
        if (ea)
            color = find(ea, surface_color_format(sf.color_format), sf.color_pitch[index],
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT);
        if (color) {
            color->pitch = sf.color_pitch[index];
            color->guest_format = sf.color_format;
            if (color->cpu_dirty) upload_surface(mem, ea, *color);
        }
    }
    if (sf.depth_format) {
        const GuestAddr ea = location_address(sf.depth_location, sf.depth_offset);
        const VkFormat f = sf.depth_format == 1 ? VK_FORMAT_D16_UNORM : depth_format_;
        const VkImageAspectFlags aspect =
            f == VK_FORMAT_D16_UNORM ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        if (ea && ea != (color ? location_address(sf.color_location[index], sf.color_offset[index]) : 0))
            depth = find(ea, f, sf.depth_pitch,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         aspect);
        if (depth) {
            depth->pitch = sf.depth_pitch;
            depth->guest_format = sf.depth_format;
        }
    }
    if (!color && !depth) return false;
    if (color != color_ || depth != depth_) {  // a new pass
        end_rendering();
        if (draws_pending_ >= kDrawsPerSubmission) submit();
        ++texture_epoch_;  // a texture may not be the target
    }
    color_ = color;
    depth_ = depth;
    surface_regs_ = sf;
    surface_version_ = s.version(Group::Surface);
    targets_epoch_ = surface_epoch_;
    target_w_ = w;
    target_h_ = h;
    return true;
}

void Renderer::begin_rendering() {
    if (rendering_) return;
    if (color_) drawn(*color_);
    if (color_) transition(*color_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (depth_) transition(*depth_, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = color_ ? color_->view : VK_NULL_HANDLE;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    da.imageView = depth_ ? depth_->view : VK_NULL_HANDLE;
    da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    da.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {px(target_w_), px(target_h_)}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = color_ ? 1 : 0;
    ri.pColorAttachments = color_ ? &ca : nullptr;
    ri.pDepthAttachment = depth_ ? &da : nullptr;
    ri.pStencilAttachment = depth_ && (depth_->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? &da : nullptr;
    vkCmdBeginRendering(cmd(), &ri);
    rendering_ = true;
}

void Renderer::end_rendering() {
    if (!rendering_) return;
    vkCmdEndRendering(cmd_);
    rendering_ = false;
}

// ---------------------------------------------------------------- clear
// CLEAR_SURFACE: Z 0x01, S 0x02, R 0x10, G 0x20, B 0x40, A 0x80.
void Renderer::clear(GuestMemory& mem, const State& s, uint32_t mask) {
    if (!bind_targets(mem, s)) return;
    VkClearAttachment att[2];
    uint32_t n = 0;
    const uint32_t v = s.reg(SetColorClearValue);
    const float color[4] = {float((v >> 16) & 0xFF) / 255.0f, float((v >> 8) & 0xFF) / 255.0f, float(v & 0xFF) / 255.0f,
                            float(v >> 24) / 255.0f};
    if (color_ && (mask & 0xF0) == 0xF0) {
        VkClearAttachment a{};
        a.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        a.colorAttachment = 0;
        std::memcpy(a.clearValue.color.float32, color, sizeof(color));
        att[n++] = a;
    } else if (color_ && (mask & 0xF0)) {
        clear_channels(s, mask & 0xF0, color);
    }
    if (depth_ && (mask & 3)) {
        const uint32_t v = s.reg(SetZstencilClearValue);
        VkClearAttachment a{};
        if (mask & 1) a.aspectMask |= VK_IMAGE_ASPECT_DEPTH_BIT;
        if ((mask & 2) && (depth_->aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) a.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
        if (depth_->format == VK_FORMAT_D16_UNORM) {
            a.clearValue.depthStencil = {float(v & 0xFFFF) / 65535.0f, 0};
        } else {
            a.clearValue.depthStencil = {float(v >> 8) / 16777215.0f, v & 0xFF};
        }
        if (a.aspectMask) att[n++] = a;
    }
    if (!n) return;
    begin_rendering();
    if (depth_ && (mask & 3)) {
        drawn(*depth_);
        ++depth_->writes;
    }
    VkClearRect rect{};
    rect.rect = scissor_of(s);
    rect.layerCount = 1;
    vkCmdClearAttachments(cmd(), n, att, 1, &rect);
}

// A clear of some color channels only. The game clears just the alpha of its frame and draws
// a mask there (how much of the searchlight is seen); clearing every channel turned the
// frame black. vkCmdClearAttachments has no write mask, so a triangle over the target
// writes the clear color (the blend constants) through one.
void Renderer::clear_channels(const State& s, uint32_t mask, const float color[4]) {
    static const std::vector<uint32_t> vs_code = full_target_vs(), fs_code = ones_fs();
    const VkShaderModule vs = module(kClearVsKey, vs_code), fs = module(kClearFsKey, fs_code);
    if (!vs || !fs) return;
    PipelineKey k;
    std::memset(&k, 0, sizeof(k));
    k.vs = vs;
    k.fs = fs;
    k.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    k.color = color_->format;
    k.depth = depth_ ? depth_->format : VK_FORMAT_UNDEFINED;
    k.blend_enable = 1;
    k.blend_sf = 0x8001 | 0x8001u << 16;  // CONSTANT_COLOR for color and alpha
    k.blend_df = 0;                       // ZERO
    k.color_mask = (mask & 0x10 ? 1u << 16 : 0) | (mask & 0x20 ? 1u << 8 : 0) | (mask & 0x40 ? 1u : 0) |
                   (mask & 0x80 ? 1u << 24 : 0);  // as SET_COLOR_MASK: B bit 0, G 8, R 16, A 24
    k.cull = VK_CULL_MODE_NONE;
    k.front_face = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    const VkPipeline p = pipeline(k);
    if (!p) return;
    begin_rendering();
    VkCommandBuffer c = cmd();
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    const VkViewport viewport{0, 0, float(px(target_w_)), float(px(target_h_)), 0.0f, 1.0f};
    vkCmdSetViewport(c, 0, 1, &viewport);
    const VkRect2D scissor = scissor_of(s);
    vkCmdSetScissor(c, 0, 1, &scissor);
    vkCmdSetBlendConstants(c, color);
    set_rules({});
    vkCmdSetStencilReference(c, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    vkCmdDraw(c, 3, 1, 0, 0);
    bound_ = Bound{};
}

void Renderer::invalidate(GuestAddr ea, uint32_t size) {
    for (auto& [addr, img] : surfaces_)
        if (!(img->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && ea < addr + surface_bytes(*img) && addr < ea + size)
            img->cpu_dirty = true;
    for (auto& [key, img] : textures_)
        if (img && ea < img->src + img->src_size && img->src < ea + size) img->hashed_flip = ~0ull;
    ++surface_epoch_;
    ++texture_epoch_;
}

bool Renderer::ensure_readback(VkDeviceSize bytes) {
    if (readback_size_ >= bytes) return true;
    if (readback_) {
        submit_and_wait();
        vkDestroyBuffer(dev_, readback_, nullptr);
        vkFreeMemory(dev_, readback_memory_, nullptr);
        readback_ = VK_NULL_HANDLE;
        readback_size_ = 0;
    }
    if (!make_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, readback_, readback_memory_, &readback_map_, true))
        return false;
    readback_size_ = bytes;
    return true;
}

// Surfaces the GPU drew in [ea, ea + size) are read back into guest memory.
// Surfaces whose GPU copy is current (drawn since, or the same as memory) have their memory
// watched: a write by anyone else (PPU, SPU, kernel) means memory now holds the truth, and
// the surface takes it again when next used (apply_cpu_writes) instead of overwriting it
// later. The game reuses such memory (Bink's video planes landed on a surface drawn
// seconds before) and has the SPUs post-process frames it copied to main memory.
void Renderer::track(Image& img) {
    if (img.tracked || !img.addr) return;
    img.tracked = true;
    track_writes(img.addr, surface_bytes(img));
}

void Renderer::drawn(Image& img) {
    if (!img.gpu_dirty) ++texture_epoch_;  // textures that share its memory need a flush
    img.gpu_dirty = true;
    track(img);
}

// A surface going away (or about to be written back): its memory is no longer watched.
void Renderer::forget(Image& img) {
    if (img.tracked) untrack_writes(img.addr, surface_bytes(img));
    img.tracked = false;
    img.gpu_dirty = false;
}

void Renderer::apply_cpu_writes() {
    std::vector<std::pair<GuestAddr, uint32_t>> written;
    if (!take_written(written)) return;
    for (const auto& [ea, size] : written) {
        for (auto& [addr, img] : surfaces_)
            if (img->tracked && ea < addr + surface_bytes(*img) && addr < ea + size) {
                img->tracked = false;  // the write ended the watch
                img->gpu_dirty = false;
                if (!(img->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) img->cpu_dirty = true;
                ++cpu_overwrites_;
            }
        invalidate(ea, size);
    }
}

void Renderer::flush(GuestMemory& mem, GuestAddr ea, uint32_t size) {
    apply_cpu_writes();
    HostWriteScope host_writes;  // writing it back: a page it shares with another surface stays watched
    for (auto& [addr, ptr] : surfaces_) {
        Image& img = *ptr;
        if (!img.gpu_dirty || !(ea < addr + surface_bytes(img) && addr < ea + size)) continue;
        forget(img);
        ++flushes_;
        struct Retrack {  // memory and GPU agree again once written back: watched again
            Renderer& r;
            Image& i;
            ~Retrack() { r.track(i); }
        } retrack{*this, img};
        for (auto& [key, tex] : textures_)  // read from these bytes before: hashed again
            if (tex && addr < tex->src + tex->src_size && tex->src < addr + surface_bytes(img)) tex->hashed_flip = ~0ull;
        if (img.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) {
            flush_depth(mem, addr, img);
            continue;
        }
        uint32_t o[4];
        if (!surface_byte_order(img.guest_format, o) || img.format != VK_FORMAT_R8G8B8A8_UNORM ||
            img.pitch < img.width * 4)
            continue;
        end_rendering();
        Image* const small = native_size(img);
        if (!small || !ensure_readback(VkDeviceSize(img.width) * img.height * 4)) return;
        resample(img, *small);
        transition(*small, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {img.width, img.height, 1};
        vkCmdCopyImageToBuffer(cmd(), small->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_, 1, &copy);
        submit_and_wait();
        for (uint32_t y = 0; y < img.height; ++y)
            rgba_to_guest(mem.host(addr + y * img.pitch), readback_map_ + size_t(y) * img.width * 4, img.width, o[0] == 1);
    }
}

// A depth surface in guest memory as the RSX keeps it: big-endian 16-bit words (Z16) or
// 32-bit words with the depth in the upper 24 bits and the stencil in the lower 8 (Z24S8).
// The game reads them back as textures: the main depth as A8R8G8B8 for the menu's
// post-processing, the shadow maps as DEPTH16 and G8B8.
void Renderer::flush_depth(GuestMemory& mem, GuestAddr addr, Image& img) {
    const bool z16 = img.format == VK_FORMAT_D16_UNORM;
    const uint32_t bpp = z16 ? 2 : 4;
    if (img.pitch < img.width * bpp) return;
    end_rendering();
    const VkDeviceSize pixels = VkDeviceSize(img.width) * img.height;
    // Depth: 2 bytes a pixel (D16), 4 (D24 in the low 24 bits, or D32 float); stencil: 1.
    Image* const small = native_size(img);
    if (!small || !ensure_readback(pixels * (z16 ? 2 : 5))) return;
    resample(img, *small);
    transition(*small, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy copies[2]{};
    copies[0].imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    copies[0].imageExtent = {img.width, img.height, 1};
    copies[1] = copies[0];
    copies[1].bufferOffset = pixels * 4;
    copies[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    vkCmdCopyImageToBuffer(cmd(), small->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_, z16 ? 1 : 2, copies);
    submit_and_wait();
    const bool d32f = img.format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    for (uint32_t y = 0; y < img.height; ++y) {
        uint8_t* p = mem.host(addr + y * img.pitch);
        const size_t row = size_t(y) * img.width;
        if (z16) {
            const uint8_t* q = readback_map_ + row * 2;
            for (uint32_t x = 0; x < img.width; ++x) {
                uint16_t d;
                std::memcpy(&d, q + 2 * x, 2);
                store_be<uint16_t>(p + 2 * x, d);
            }
            continue;
        }
        const uint8_t* q = readback_map_ + row * 4;
        const uint8_t* st = readback_map_ + pixels * 4 + row;
        for (uint32_t x = 0; x < img.width; ++x) {
            uint32_t d;
            std::memcpy(&d, q + 4 * x, 4);
            if (d32f) {
                float f;
                std::memcpy(&f, &d, 4);
                d = uint32_t(std::clamp(f, 0.0f, 1.0f) * 16777215.0f + 0.5f);
            }
            store_be<uint32_t>(p + 4 * x, (d & 0xFFFFFF) << 8 | st[x]);
        }
    }
}

// The color (or depth) surface holding ea, laid out with this pitch; x, y: where ea falls in it.
Image* Renderer::surface_holding(GuestAddr ea, uint32_t pitch, uint32_t& x, uint32_t& y, GuestAddr& base, bool depth) {
    for (auto& [addr, img] : surfaces_) {
        if (bool(img->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != depth || img->pitch != pitch || ea < addr || ea >= addr + surface_bytes(*img))
            continue;
        const uint32_t off = ea - addr;
        if (off % 4) continue;
        x = off % pitch / 4;
        y = off / pitch;
        base = addr;
        return img.get();
    }
    return nullptr;
}

// NV3089 between depth surfaces: the game makes the depth of the scene smaller, for smoke that it draws small.
bool Renderer::scaled_depth_copy(const ScaledCopy& c) {
    uint32_t sx, sy, dx, dy;
    GuestAddr sbase, dbase;
    Image* const s = surface_holding(c.src, c.src_pitch, sx, sy, sbase, true);
    Image* const d = surface_holding(c.dst, c.dst_pitch, dx, dy, dbase, true);
    if (!s || !d || s == d || s->format != depth_format_ || d->format != depth_format_) return false;
    if (sx + c.src_w > s->width || sy + c.src_h > s->height || dx + c.dst_x + c.dst_w > d->width || dy + c.dst_y + c.dst_h > d->height)
        return false;
    end_rendering();
    if (!depth_blit_) {
        const auto rect = [&](uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
            return DepthPass::Rect{px(x), px(y), px(x + w) - px(x), px(y + h) - px(y)};
        };
        if (!draw_depth(*s, rect(sx, sy, c.src_w, c.src_h), *d, rect(dx + c.dst_x, dy + c.dst_y, c.dst_w, c.dst_h))) return false;
        drawn(*d);
        ++d->writes;
        ++gpu_copies_;
        return true;
    }
    transition(*s, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(*d, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const auto at = [&](uint32_t x, uint32_t y, int32_t z) { return VkOffset3D{int32_t(px(x)), int32_t(px(y)), z}; };
    VkImageBlit blit{};
    blit.srcSubresource = {s->aspect, 0, 0, 1};
    blit.srcOffsets[0] = at(sx, sy, 0);
    blit.srcOffsets[1] = at(sx + c.src_w, sy + c.src_h, 1);
    blit.dstSubresource = {d->aspect, 0, 0, 1};
    blit.dstOffsets[0] = at(dx + c.dst_x, dy + c.dst_y, 0);
    blit.dstOffsets[1] = at(dx + c.dst_x + c.dst_w, dy + c.dst_y + c.dst_h, 1);
    vkCmdBlitImage(cmd(), s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                   VK_FILTER_NEAREST);
    drawn(*d);
    ++d->writes;
    ++gpu_copies_;
    return true;
}

bool Renderer::ready_depth_pass() {
    if (!depth_pass_ && !(depth_pass_ = DepthPass::create(dev_))) return false;
    if (!depth_pass_->room()) {
        submit_and_wait();
        depth_pass_->clear();
    }
    return true;
}

bool Renderer::draw_depth(Image& from, const DepthPass::Rect& src, Image& to, const DepthPass::Rect& dst) {
    if (!ready_depth_pass()) return false;
    transition(from, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(to, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    bound_ = Bound{};
    return depth_pass_->copy(cmd(), as_picture(from), src, as_picture(to), dst);
}

// NV3089 between color surfaces of the same format: a blit, without leaving the GPU. A
// destination that is no surface yet (the game saves the display buffer in main memory
// and copies it back later) gets one, a shadow of that memory filled from it first.
bool Renderer::scaled_copy(GuestMemory& mem, const ScaledCopy& c) {
    apply_cpu_writes();
    uint32_t sx, sy, dx, dy;
    GuestAddr sbase, dbase;
    if (opt_.smoothing_picture) {
        if (opt_.smoothing_picture(mem, c.dst)) return smooth_due_ = true;
        if (opt_.smoothing_picture(mem, c.src)) {
            // The copy back comes in parts, the first one stands for the whole picture.
            Image* d = std::exchange(smooth_due_, false) ? surface_holding(c.dst, c.dst_pitch, dx, dy, dbase) : nullptr;
            if (d && d->cpu_dirty) upload_surface(mem, dbase, *d);
            if (d && opt_.smooth) smooth(*d);
            return true;
        }
    }
    Image* s = surface_holding(c.src, c.src_pitch, sx, sy, sbase);
    if (!s) return scaled_depth_copy(c);
    if (s->format != VK_FORMAT_R8G8B8A8_UNORM || sx + c.src_w > s->width || sy + c.src_h > s->height) return false;
    Image* d = surface_holding(c.dst, c.dst_pitch, dx, dy, dbase);
    const bool local = c.dst >= kLocalBase && c.dst < kLocalBase + kLocalSize;
    // The game copies small parts of a frame into a second one, each frame elsewhere: such a
    // picture gets the height of its source at once, if nothing else is in that memory.
    const auto height_for = [&](GuestAddr base, uint32_t least) {
        const uint32_t bytes = s->height * s->pitch;
        return local && c.dst_pitch == s->pitch && base + bytes <= kLocalBase + kLocalSize && free_behind(base, bytes)
                   ? std::max(least, s->height)
                   : least;
    };
    if (d && d != s && d->format == s->format) {
        const uint32_t w = dx + c.dst_x + c.dst_w, h = dy + c.dst_y + c.dst_h;
        if ((w > d->width || h > d->height) && w <= c.dst_pitch / 4 && h <= 4096) {
            d = resize_surface(mem, dbase, w, height_for(dbase, h));
            if (!d) return false;
        }
    }
    if (!d) {
        if (c.dst_pitch % 4 || c.dst_pitch / 4 > 4096 || c.dst_y + c.dst_h > 4096 || surfaces_.count(c.dst)) return false;
        auto img = make_surface(c.dst_pitch / 4, height_for(c.dst, c.dst_y + c.dst_h), s->format,
                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                              VK_IMAGE_ASPECT_COLOR_BIT);
        if (!img) return false;
        img->pitch = c.dst_pitch;
        img->guest_format = s->guest_format;
        img->cpu_dirty = true;  // its pixels come from memory before the copy lands
        img->addr = c.dst;
        ++surface_epoch_;
        ++texture_epoch_;
        d = img.get();
        dbase = c.dst;
        dx = dy = 0;
        surfaces_[c.dst] = std::move(img);
    }
    if (d == s || d->format != s->format || dx + c.dst_x + c.dst_w > d->width || dy + c.dst_y + c.dst_h > d->height)
        return false;
    if (s->cpu_dirty) upload_surface(mem, sbase, *s);
    if (d->cpu_dirty) upload_surface(mem, dbase, *d);
    end_rendering();
    transition(*s, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(*d, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const auto at = [&](uint32_t x, uint32_t y, int32_t z) { return VkOffset3D{int32_t(px(x)), int32_t(px(y)), z}; };
    blit.srcOffsets[0] = at(sx, sy, 0);
    blit.srcOffsets[1] = at(sx + c.src_w, sy + c.src_h, 1);
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[0] = at(dx + c.dst_x, dy + c.dst_y, 0);
    blit.dstOffsets[1] = at(dx + c.dst_x + c.dst_w, dy + c.dst_y + c.dst_h, 1);
    vkCmdBlitImage(cmd(), s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                   &blit, c.linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    drawn(*d);
    ++gpu_copies_;
    // Into main memory: the game copies there for the PPU or the SPUs to read (the menu's
    // frame, post-processed on the SPUs and copied back), so the bytes go there now, before
    // the RSX goes on to the label that tells the game the copy is done.
    if (!local)
        flush(mem, dbase + (dy + c.dst_y) * d->pitch, c.dst_h * d->pitch);
    return true;
}

void Renderer::smooth(Image& img) {
    if (img.format != VK_FORMAT_R8G8B8A8_UNORM) return;
    if (!smaa_ && !(smaa_ = Smaa::create(ctx_.physical_device(), dev_, img.format))) {
        opt_.smooth = false;
        return;
    }
    end_rendering();
    transition(img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (!smaa_->fits(img.real_width, img.real_height)) submit_and_wait();
    if (smaa_->record(cmd(), img.image, img.view, img.real_width, img.real_height)) ++smoothed_;
    drawn(img);
    bound_ = Bound{};
}

void Renderer::upload_surface(GuestMemory& mem, GuestAddr ea, Image& img) {
    img.cpu_dirty = false;
    track(img);
    uint32_t o[4];
    if (!surface_byte_order(img.guest_format, o) || img.format != VK_FORMAT_R8G8B8A8_UNORM || img.pitch < img.width * 4)
        return;
    end_rendering();
    Image* const small = native_size(img);
    if (!small) return;
    const VkDeviceSize at = ring_alloc(VkDeviceSize(img.width) * img.height * 4, 16);
    for (uint32_t y = 0; y < img.height; ++y)
        guest_to_rgba(ring_map_ + at + size_t(y) * img.width * 4, mem.host(ea + y * img.pitch), img.width, o[0] == 1);
    transition(*small, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.bufferOffset = at;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {img.width, img.height, 1};
    vkCmdCopyBufferToImage(cmd(), ring_, small->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    resample(*small, img);
}

// ---------------------------------------------------------------- programs and textures
VkShaderModule Renderer::module(uint64_t key, const std::vector<uint32_t>& spirv, const std::string& recipe) {
    if (auto it = modules_.find(key); it != modules_.end()) return it->second;
    return modules_[key] = store_->module(key, spirv, recipe);
}

VkSampler Renderer::sampler(const Texture& t) {
    const bool shadow = shadow_texture(t);
    const std::array<uint32_t, 3> key{t.filter, t.address, (t.control0 & 0x7FFFFF80u) | (shadow ? 1u : 0u)};
    if (auto it = samplers_.find(key); it != samplers_.end()) return it->second;
    VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    const uint32_t mag = (t.filter >> 24) & 7, min = (t.filter >> 16) & 7;
    ci.magFilter = mag == 1 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    // MIN: 1 NEAREST, 2 LINEAR, 3 NEAREST_MIPMAP_NEAREST, 4 LINEAR_MIPMAP_NEAREST,
    // 5 NEAREST_MIPMAP_LINEAR, 6 LINEAR_MIPMAP_LINEAR; the first two sample level 0 only.
    ci.minFilter = (min == 1 || min == 3 || min == 5) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    ci.mipmapMode = min >= 5 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = address_mode(t.address & 0xF);
    ci.addressModeV = address_mode((t.address >> 8) & 0xF);
    ci.addressModeW = address_mode((t.address >> 16) & 0xF);
    // Levels between CONTROL0's min LOD (bits 19-30) and max LOD (bits 7-18), and FILTER's
    // bias (bits 0-12, signed), all fixed point with 8 fraction bits, as RPCS3 reads them.
    // Most of the menu's textures have a max LOD of 0: their base level only (sampling the
    // smaller ones, which they do not fill, made the time tunnel blurred and dark).
    if (min >= 3) {
        ci.minLod = float((t.control0 >> 19) & 0xFFF) / 256.0f;
        ci.maxLod = std::max(ci.minLod, float((t.control0 >> 7) & 0xFFF) / 256.0f);
        ci.mipLodBias = float(int32_t(t.filter << 19) >> 19) / 256.0f;
    }
    ci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    if (shadow) {
        // The RSX compares the texel with the reference, Vulkan the reference with the texel:
        // the function goes the other way round (RPCS3's get_compare_func(op, true)).
        static constexpr VkCompareOp kReversed[8] = {
            VK_COMPARE_OP_NEVER, VK_COMPARE_OP_GREATER,   VK_COMPARE_OP_EQUAL,         VK_COMPARE_OP_GREATER_OR_EQUAL,
            VK_COMPARE_OP_LESS,  VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_ALWAYS};
        ci.compareEnable = VK_TRUE;
        ci.compareOp = kReversed[(t.address >> 28) & 7];
    }
    VkSampler s = VK_NULL_HANDLE;
    ok(vkCreateSampler(dev_, &ci, nullptr, &s), "vkCreateSampler");
    samplers_[key] = s;
    return s;
}

// A shadow map: the D16 surface the game drew it into, sampled on the GPU, or a copy of the
// part the texture starts at (the menu's two 1024x1024 maps share one 1024x2048 surface).
Image* Renderer::depth_texture(const Texture& t) {
    const GuestAddr ea = location_address(t.location, t.offset);
    if (!ea || t.base_format() != 0x92) return nullptr;  // DEPTH16
    for (auto& [addr, ptr] : surfaces_) {
        Image& img = *ptr;
        if (img.format != VK_FORMAT_D16_UNORM || !img.pitch || ea < addr || ea >= addr + surface_bytes(img)) continue;
        const uint32_t off = ea - addr, y = off / img.pitch;
        if (off % img.pitch || t.width > img.width || y + t.height > img.height || &img == depth_) return nullptr;
        end_rendering();
        if (y == 0 && t.width == img.width && t.height == img.height) {
            transition(img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            return &img;
        }
        const TextureKey key{ea, t.format, t.width, t.height, t.pitch, t.control1 & 0xFFFF, t.dimension};
        auto& part = textures_[key];
        if (!part || part->format != img.format) {
            if (part) retired_.push_back(std::move(part));
            part = make_surface(t.width, t.height, img.format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                              VK_IMAGE_ASPECT_DEPTH_BIT);
            if (!part) return nullptr;
        }
        transition(img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition(*part, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        region.srcOffset = {0, int32_t(px(y)), 0};
        region.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        region.extent = {part->real_width, std::min(part->real_height, img.real_height - px(y)), 1};
        vkCmdCopyImage(cmd(), img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, part->image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        transition(*part, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        part->hash = 0;
        ++gpu_copies_;
        return part.get();
    }
    return nullptr;
}

bool Renderer::copy_depth_bits(Image& img, uint32_t y, Image& part) {
    const VkDeviceSize bytes = VkDeviceSize(part.real_width) * part.real_height * (part.format == VK_FORMAT_R8G8_UNORM ? 2 : 4);
    if (convert_size_ < bytes) {
        if (convert_) {
            submit_and_wait();
            vkDestroyBuffer(dev_, convert_, nullptr);
            vkFreeMemory(dev_, convert_memory_, nullptr);
            convert_ = VK_NULL_HANDLE;
            convert_memory_ = VK_NULL_HANDLE;
            convert_size_ = 0;
        }
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (!ok(vkCreateBuffer(dev_, &bi, nullptr, &convert_), "vkCreateBuffer")) return false;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev_, convert_, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (ai.memoryTypeIndex == UINT32_MAX ||
            !ok(vkAllocateMemory(dev_, &ai, nullptr, &convert_memory_), "vkAllocateMemory"))
            return false;
        vkBindBufferMemory(dev_, convert_, convert_memory_, 0);
        convert_size_ = bytes;
    }
    end_rendering();
    transition(img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    copy.imageOffset = {0, int32_t(px(y)), 0};
    copy.imageExtent = {part.real_width, std::min(part.real_height, img.real_height - px(y)), 1};
    vkCmdCopyImageToBuffer(cmd(), img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, convert_, 1, &copy);
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd(), &dep);
    transition(part, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageOffset = {0, 0, 0};
    vkCmdCopyBufferToImage(cmd(), convert_, part.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    return true;
}

bool Renderer::compute_depth_color(Image& img, uint32_t y, Image& part) {
    if (!ready_depth_pass()) return false;
    end_rendering();
    transition(img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(part, VK_IMAGE_LAYOUT_GENERAL);
    bound_ = Bound{};
    return depth_pass_->to_color(cmd(), as_picture(img), px(y), as_picture(part));
}

// A depth surface read as color: the main depth (D24S8) as A8R8G8B8 for the menu's
// post-processing, a shadow map (D16) as G8B8. The depth goes through a buffer into an
// RGBA8 or RG8 image, and the view's swizzle puts each byte where decoding the PS3's memory
// layout would (big-endian words, depth in the upper 24 bits); the stencil byte, B of
// A8R8G8B8, reads as 0. Before, the depth went through guest memory and the CPU, with a
// wait for the GPU each time (menu ~42 -> ~24 frames/s).
Image* Renderer::depth_as_color(const Texture& t) {
    const uint32_t f = t.base_format();
    const GuestAddr ea = location_address(t.location, t.offset);
    if (!ea || (f != 0x85 && f != 0x8B)) return nullptr;  // A8R8G8B8, G8B8
    for (auto& [addr, ptr] : surfaces_) {
        Image& img = *ptr;
        if (!(img.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || !img.pitch || ea < addr || ea >= addr + surface_bytes(img))
            continue;
        // Which component of the converted image holds A, R, G and B of the decoded texel.
        VkComponentSwizzle argb[4];
        VkFormat cf;
        if (f == 0x85 && img.format == depth_format_) {
            cf = VK_FORMAT_R8G8B8A8_UNORM;  // r = depth bits 0-7, g = 8-15, b = 16-23
            argb[0] = VK_COMPONENT_SWIZZLE_B, argb[1] = VK_COMPONENT_SWIZZLE_G, argb[2] = VK_COMPONENT_SWIZZLE_R,
            argb[3] = VK_COMPONENT_SWIZZLE_ZERO;
        } else if (f == 0x8B && img.format == VK_FORMAT_D16_UNORM) {
            cf = VK_FORMAT_R8G8_UNORM;  // r = depth bits 0-7, g = 8-15
            argb[0] = VK_COMPONENT_SWIZZLE_G, argb[1] = VK_COMPONENT_SWIZZLE_R, argb[2] = VK_COMPONENT_SWIZZLE_G,
            argb[3] = VK_COMPONENT_SWIZZLE_R;
        } else {
            return nullptr;
        }
        const uint32_t off = ea - addr, y = off / img.pitch;
        if (off % img.pitch || t.width > img.width || y + t.height > img.height) return nullptr;
        const uint32_t remap = t.control1 & 0xFFFF;
        auto map = [&](int out) {
            const uint32_t op = (remap >> (8 + 2 * out)) & 3;
            return op == 0 ? VK_COMPONENT_SWIZZLE_ZERO : op == 1 ? VK_COMPONENT_SWIZZLE_ONE : argb[(remap >> (2 * out)) & 3];
        };
        const VkComponentMapping swizzle{map(1), map(2), map(3), map(0)};
        const TextureKey key{ea, t.format, t.width, t.height, t.pitch, remap, t.dimension};
        auto& part = textures_[key];
        if (part && part->format == cf && part->src == addr && part->hash == img.writes + 1) return part.get();
        if (!part || part->format != cf) {
            if (part) retired_.push_back(std::move(part));
            const bool compute = img.format == VK_FORMAT_D32_SFLOAT_S8_UINT;
            part = make_surface(t.width, t.height, cf,
                              VK_IMAGE_USAGE_SAMPLED_BIT | (compute ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_TRANSFER_DST_BIT),
                              VK_IMAGE_ASPECT_COLOR_BIT, swizzle);
            if (!part) return nullptr;
        }
        if (!(img.format == VK_FORMAT_D32_SFLOAT_S8_UINT ? compute_depth_color(img, y, *part) : copy_depth_bits(img, y, *part))) return nullptr;
        transition(*part, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        part->src = addr;
        part->src_size = 0;  // not compared with memory: follows the surface's writes
        part->hash = img.writes + 1;
        ++gpu_copies_;
        return part.get();
    }
    return nullptr;
}

Image* Renderer::texture(GuestMemory& mem, const Texture& t, uint32_t dims) {
    apply_cpu_writes();
    if (!t.enabled() || !t.width || !t.height || dims != 2) return nullptr;
    const GuestAddr ea = location_address(t.location, t.offset);
    if (!ea) return nullptr;
    const TextureKey key{ea, t.format, t.width, t.height, t.pitch, t.control1 & 0xFFFF, t.dimension};
    // A texture that is a surface we rendered: sample the surface itself, or, when the
    // texture is a smaller rectangle at its start (a 704x396 image in a 1280x720 target),
    // a copy of that rectangle; sampling the whole surface would shrink the picture.
    // Only a texture laid out as the surface is: 32-bit color, the same pitch. Memory that
    // held a surface once may hold anything later (Bink's 8-bit video planes, at the address
    // of a frame the SPUs had post-processed), read as plain memory then.
    const bool as_surface = (t.base_format() == 0x85 || t.base_format() == 0x9E) && t.linear();  // A8R8G8B8, D8R8G8B8
    if (auto it = surfaces_.find(ea); as_surface && it != surfaces_.end() && !(it->second->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) &&
                                      it->second->format == VK_FORMAT_R8G8B8A8_UNORM && it->second->pitch == t.pitch) {
        Image* img = it->second.get();
        if (img != color_ && img->gpu_dirty && (t.width > img->width || t.height > img->height) && t.width * 4u <= t.pitch &&
            free_behind(ea, t.height * t.pitch))
            if (Image* larger = resize_surface(mem, ea, t.width, t.height)) img = larger;
        if (img != color_ && t.width <= img->width && t.height <= img->height) {
            if (img->cpu_dirty) upload_surface(mem, ea, *img);
            if (t.width == img->width && t.height == img->height) {
                if (img->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                    end_rendering();
                    transition(*img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                }
                return img;
            }
            auto& part = textures_[key];
            if (!part || part->format != img->format || part->width != t.width || part->height != t.height) {
                if (part) retired_.push_back(std::move(part));
                part = make_surface(t.width, t.height, img->format,
                                  VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
                if (!part) return nullptr;
            }
            end_rendering();
            transition(*img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            transition(*part, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkImageCopy region{};
            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.extent = {part->real_width, part->real_height, 1};
            vkCmdCopyImage(cmd(), img->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, part->image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            transition(*part, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            part->hash = 0;  // a copy of the surface, not of memory: taken again on every use
            return part.get();
        }
    }
    if (Image* conv = depth_as_color(t)) return conv;
    const uint32_t size = texture_source_size(t);
    if (!size || size > 64u << 20) return nullptr;
    flush(mem, ea, size);  // a surface drawn at another address or size, read as plain memory
    from_memory_ = true;
    auto& slot = textures_[key];
    const bool other_buttons = slot && slot->new_buttons != changes_buttons(slot->buttons);
    // Checked once per frame, and hashed when a page of it was written: the CPU rarely rewrites a texture in the middle of one, and the
    // RSX's own writes clear hashed_flip (invalidate).
    if (slot && slot->hashed_flip == flips_) return slot.get();
    if (other_buttons) slot->hash = 0;
    uint64_t rests_since = 0;
    if (slot && !other_buttons) {
        apply_touches();
        if (slot->rests_since) {
            if (rest_.untouched(ea, size, slot->rests_since)) {
                slot->hashed_flip = flips_;
                return slot.get();
            }
            slot->rests_since = 0;
            slot->alike = 0;
            if (slot->touched < 8) ++slot->touched;
        }
        // Its pages rest first, so that no write comes between this check and the rest.
        if (++slot->alike >= 8u << slot->touched && rest_pages(ea, size)) rests_since = rest_.now();
    }
    uint64_t stamp = slot ? slot->watched : 0;
    if (!write_watch_.written_since(mem, ea, size, stamp) && slot && !other_buttons) {
        slot->watched = stamp;
        slot->rests_since = rests_since;
        slot->hashed_flip = flips_;
        return slot.get();
    }
    const uint64_t hash = hash_bytes(mem.host(ea), size);
    hashed_bytes_ += size;
    if (slot && slot->hash == hash) {
        slot->watched = stamp;
        slot->alike = 0;  // written with the same again: no rest for it
        slot->hashed_flip = flips_;
        return slot.get();
    }
    TextureData data = decode_texture(mem.host(ea), t);
    const ButtonSheet buttons = data.format == VK_FORMAT_BC3_UNORM_BLOCK && data.levels == 1 ? button_sheet(data.bytes) : ButtonSheet::None;
    const bool new_buttons = changes_buttons(buttons);
    if (new_buttons) {
        data.bytes = changed_buttons(buttons, data.bytes);
        data.format = VK_FORMAT_R8G8B8A8_UNORM;
    }
    if (!slot || slot->format != data.format || slot->levels != data.levels) {
        if (slot) retired_.push_back(std::move(slot));
        slot = make_image(data.width, data.height, data.format,
                          VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                          data.swizzle, VK_IMAGE_VIEW_TYPE_2D, 1, 1, data.levels);
        if (!slot) return nullptr;
    }
    end_rendering();
    const VkDeviceSize at = ring_alloc(data.bytes.size(), 16);
    std::memcpy(ring_map_ + at, data.bytes.data(), data.bytes.size());
    transition(*slot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copies[16]{};
    for (uint32_t l = 0; l < data.levels; ++l) {
        copies[l].bufferOffset = at + data.level_offset[l];
        copies[l].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
        copies[l].imageExtent = {std::max(1u, data.width >> l), std::max(1u, data.height >> l), 1};
    }
    vkCmdCopyBufferToImage(cmd(), ring_, slot->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, data.levels, copies);
    transition(*slot, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    slot->hash = hash;
    slot->alike = 0;
    slot->buttons = buttons, slot->new_buttons = new_buttons;
    slot->watched = stamp;
    slot->hashed_flip = flips_;
    slot->src = ea;
    slot->src_size = size;
    ++texture_epoch_;
    ++texture_uploads_;
    return slot.get();
}

VkPipeline Renderer::pipeline(const PipelineKey& k) {
    if (auto it = pipelines_.find(k); it != pipelines_.end()) return it->second;
    return pipelines_[k] = store_->pipeline(k);
}

// Runs on the threads of the store too: only what is fixed after init.
VkPipeline Renderer::build_pipeline(VkPipelineCache cache, const PipelineKey& k) const {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, k.vs, "main",
                 nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, k.fs,
                 "main", nullptr};
    const VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VkPrimitiveTopology(k.topology);
    ia.primitiveRestartEnable = k.restart && (k.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
                                              k.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN ||
                                              k.topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP);
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = k.cull;
    rs.frontFace = VkFrontFace(k.front_face);
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = k.depth != VK_FORMAT_UNDEFINED && k.depth_test;
    ds.depthWriteEnable = k.depth != VK_FORMAT_UNDEFINED && k.depth_test && k.depth_write;
    ds.depthCompareOp = compare_op(k.depth_func);
    ds.stencilTestEnable = k.depth != VK_FORMAT_UNDEFINED && k.depth != VK_FORMAT_D16_UNORM && k.stencil[0];
    VkStencilOpState so{};
    so.failOp = stencil_op(k.stencil[4]);
    so.depthFailOp = stencil_op(k.stencil[5]);
    so.passOp = stencil_op(k.stencil[6]);
    so.compareOp = compare_op(k.stencil[1]);
    so.compareMask = k.stencil[2] & 0xFF;
    so.writeMask = k.stencil[3] & 0xFF;
    ds.front = ds.back = so;
    VkPipelineColorBlendAttachmentState cb{};
    cb.blendEnable = k.blend_enable;
    cb.srcColorBlendFactor = blend_factor(k.blend_sf & 0xFFFF);
    cb.srcAlphaBlendFactor = blend_factor(k.blend_sf >> 16);
    cb.dstColorBlendFactor = blend_factor(k.blend_df & 0xFFFF);
    cb.dstAlphaBlendFactor = blend_factor(k.blend_df >> 16);
    cb.colorBlendOp = blend_op(k.blend_eq & 0xFFFF);
    cb.alphaBlendOp = blend_op(k.blend_eq >> 16);
    // SET_COLOR_MASK: B bit 0, G bit 8, R bit 16, A bit 24.
    cb.colorWriteMask = ((k.color_mask >> 16) & 1 ? VK_COLOR_COMPONENT_R_BIT : 0) |
                        ((k.color_mask >> 8) & 1 ? VK_COLOR_COMPONENT_G_BIT : 0) |
                        (k.color_mask & 1 ? VK_COLOR_COMPONENT_B_BIT : 0) |
                        ((k.color_mask >> 24) & 1 ? VK_COLOR_COMPONENT_A_BIT : 0);
    VkPipelineColorBlendStateCreateInfo cbs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cbs.attachmentCount = k.color != VK_FORMAT_UNDEFINED ? 1 : 0;
    cbs.pAttachments = &cb;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                  VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
                                  VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,
                                  VK_DYNAMIC_STATE_DEPTH_BOUNDS, VK_DYNAMIC_STATE_LINE_WIDTH};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = uint32_t(std::size(dyn));
    dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo pr{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    pr.colorAttachmentCount = k.color != VK_FORMAT_UNDEFINED ? 1 : 0;
    pr.pColorAttachmentFormats = &k.color;
    pr.depthAttachmentFormat = k.depth;
    pr.stencilAttachmentFormat = (k.depth != VK_FORMAT_UNDEFINED && k.depth != VK_FORMAT_D16_UNORM) ? k.depth
                                                                                                   : VK_FORMAT_UNDEFINED;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.pNext = &pr;
    ci.stageCount = 2;
    ci.pStages = stages;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cbs;
    ci.pDynamicState = &dy;
    ci.layout = pipeline_layout_;
    VkPipeline p = VK_NULL_HANDLE;
    if (!ok(vkCreateGraphicsPipelines(dev_, cache, 1, &ci, nullptr, &p), "vkCreateGraphicsPipelines"))
        p = VK_NULL_HANDLE;
    return p;
}

// ---------------------------------------------------------------- draw
VkRect2D Renderer::scissor_of(const State& s) const {
    const uint32_t h = s.reg(SetScissorHorizontal), v = s.reg(SetScissorVertical);
    if (!(h >> 16) || !(v >> 16)) return {{0, 0}, {px(target_w_), px(target_h_)}};
    const uint32_t left = std::min(h & 0xFFFF, target_w_), top = std::min(v & 0xFFFF, target_h_);
    const uint32_t right = std::min(left + (h >> 16), target_w_), bottom = std::min(top + (v >> 16), target_h_);
    return {{int32_t(px(left)), int32_t(px(top))}, {px(right) - px(left), px(bottom) - px(top)}};
}

Renderer::Rules Renderer::rules_of(const State& s, uint32_t topology) const {
    Rules r;
    if (topology >= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST) {
        if (depth_ && (r.offset = s.reg(SetPolyOffsetFillEnable) & 1)) {
            r.offset_units = s.regf(SetPolygonOffsetBias);
            r.offset_slope = s.regf(SetPolygonOffsetScaleFactor) * float(scale_);  // a pixel is smaller here
        }
    } else if (const uint32_t eighths = s.reg(SetLineWidth)) {
        r.line_width = std::clamp(float(eighths) / 8 * float(scale_), 1.0f, widest_line_);
    }
    if (depth_ && ctx_.features().depthBounds && (r.bounds = s.reg(SetDepthBoundsTestEnable) & 1)) {
        r.nearest = std::clamp(s.regf(SetDepthBoundsMin), 0.0f, 1.0f);
        r.farthest = std::clamp(s.regf(SetDepthBoundsMax), 0.0f, 1.0f);
    }
    return r;
}

void Renderer::set_rules(const Rules& r) {
    if (bound_.any && bound_.rules == r) return;
    VkCommandBuffer c = cmd();
    vkCmdSetDepthBiasEnable(c, r.offset);
    vkCmdSetDepthBias(c, r.offset_units, 0, r.offset_slope);
    vkCmdSetDepthBoundsTestEnable(c, r.bounds);
    vkCmdSetDepthBounds(c, r.nearest, r.farthest);
    vkCmdSetLineWidth(c, r.line_width);
    bound_.rules = r;
}

const Renderer::FragmentCode& Renderer::fragment_code(GuestAddr ea, const uint8_t* bytes) {
    FragmentCode& f = fragment_code_[ea];
    f.used_flip = flips_;
    bool same = !f.bytes.empty();
    for (size_t i = 0; same && i < f.parts.size(); ++i)
        same = std::memcmp(bytes + f.parts[i].first, f.bytes.data() + f.parts[i].first, f.parts[i].second) == 0;
    if (same) return f;
    f.info = scan_fragment_program(bytes, 32768);
    f.bytes.assign(bytes, bytes + f.info.size);
    f.parts.clear();
    uint32_t at = 0;
    for (uint32_t c : f.info.constant_offsets) {
        f.parts.push_back({at, c - at});
        at = c + 16;
    }
    if (at < f.info.size) f.parts.push_back({at, f.info.size - at});
    return f;
}

VkDescriptorSet Renderer::texture_set(uint32_t used) {
    uint64_t key[2 * kTextureUnits];
    uint32_t n = 0;
    for (uint32_t left = used; left; left &= left - 1) {
        const Unit& unit = units_[std::countr_zero(left)];
        key[n++] = unit.image_id;
        key[n++] = reinterpret_cast<uint64_t>(unit.info.sampler);
    }
    TextureSet& before = texture_set_;
    const uint32_t bytes = n * uint32_t(sizeof(key[0]));
    if (before.set && before.used == used && before.frame == frames_begun_ && before.bytes == bytes &&
        std::memcmp(before.key, key, bytes) == 0)
        return before.set;
    const auto keep = [&](VkDescriptorSet set) {
        std::memcpy(before.key, key, bytes);
        before.bytes = bytes;
        before.used = used;
        before.frame = frames_begun_;
        return before.set = set;
    };
    const uint64_t hash = hash_bytes(key, n * sizeof(key[0]), used);
    if (auto it = frames_[frame_].sets.find(hash); it != frames_[frame_].sets.end()) return keep(it->second);
    if (frames_[frame_].sets.size() >= kMaxSets) next_frame();
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = frames_[frame_].pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &texture_layout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!ok(vkAllocateDescriptorSets(dev_, &ai, &set), "vkAllocateDescriptorSets")) return VK_NULL_HANDLE;
    VkWriteDescriptorSet writes[kTextureUnits]{};
    uint32_t nw = 0;
    for (uint32_t left = used; left; left &= left - 1) {
        const uint32_t t = uint32_t(std::countr_zero(left));
        VkWriteDescriptorSet& w = writes[nw++];
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = set;
        w.dstBinding = t;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = &units_[t].info;
    }
    vkUpdateDescriptorSets(dev_, nw, writes, 0, nullptr);
    frames_[frame_].sets[hash] = set;
    return keep(set);
}

VertexFormats Renderer::vertex_formats(const VertexArray (&arrays)[kVertexAttributes], uint32_t base, bool inlined, uint32_t inputs) {
    VertexFormats f;
    for (uint32_t i = 0; i < 16; ++i) {
        const VertexArray& a = arrays[i];
        if (!(inputs & (1u << i)) || !a.size) continue;
        const uint32_t type = uint32_t(a.type) < 8 ? uint32_t(a.type) : 0;
        const bool unaligned = !inlined && (((a.offset + base) | a.stride) & 3);
        f.code[i] = VertexFormats::make(type, std::min(a.size, 4u), unaligned);
    }
    return f;
}

// The indices of a draw as 16 or 32 bits of the host's byte order; lo and hi are the smallest
// and largest one.
bool Renderer::gather_indices(GuestMemory& mem, const State& s, const DrawCommand& d, VkPrimitiveTopology topology,
                              Geometry& g, uint32_t& lo, uint32_t& hi) {
    const bool indexed = d.kind == DrawCommand::Kind::Indexed;
    const GuestAddr ib = indexed ? location_address(d.index_location, d.index_offset) : 0;
    if (indexed && !ib) return false;
    const uint32_t width = d.index_16bit ? 2 : 4, all_ones = d.index_16bit ? 0xFFFF : UINT32_MAX;
    const bool restart = indexed && (s.reg(SetRestartIndexEnable) & 1);
    const uint32_t restart_index = s.reg(SetRestartIndex);
    const bool strip = topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN ||
                       topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    const Primitive prim = d.primitive;
    const bool as_is = prim != Primitive::Quads && prim != Primitive::LineLoop;
    // A draw comes in pieces of at most 256; most follow each other.
    std::pair<uint32_t, uint32_t> ranges[64];
    uint32_t n = 0, total = 0;
    bool fits = true;
    for (const auto& [f, c] : d.ranges) {
        total += c;
        if (n && ranges[n - 1].first + ranges[n - 1].second == f) ranges[n - 1].second += c;
        else if (n < 64) ranges[n++] = {f, c};
        else fits = false;
    }
    if (!indexed && as_is && n == 1 && fits) {
        lo = ranges[0].first;
        hi = lo + total - 1;
        g.count = total;
        return total != 0;
    }
    g.indexed = true;
    if (indexed && as_is && fits && (!restart || restart_index == all_ones || restart_index > all_ones)) {
        const bool marks = restart && restart_index == all_ones;
        const auto convert = [&](const uint8_t* src, uint32_t count, uint8_t* out, IndexRange& r) {
            if (width == 2) swap_indices(src, count, marks, reinterpret_cast<uint16_t*>(out), r);
            else swap_indices(src, count, marks, reinterpret_cast<uint32_t*>(out), r);
        };
        IndexRange r;
        const GuestAddr ea = ib + ranges[0].first * width;
        KeptIndices& kept = kept_indices_[(ea / 2 * 0x9E3779B1u ^ total * 0x85EBCA77u) >> 18];
        if (n == 1 && kept.ea == ea && kept.count == total && kept.wide == (width == 4) && kept.marks == marks &&
            rest_.untouched(ea, total * width, kept.since)) {
            g.index_at = kept.at;
            r = {kept.lo, kept.hi, kept.restarts};
        } else {
            g.index_at = ring_alloc(VkDeviceSize(total) * width, 4);
            uint32_t at = 0;
            for (uint32_t i = 0; i < n; ++i) {
                convert(mem.host(ib + ranges[i].first * width), ranges[i].second, ring_map_ + g.index_at + VkDeviceSize(at) * width, r);
                at += ranges[i].second;
            }
            if (n == 1 && mirror_.holds(ea, total * width)) {
                const VkDeviceSize bytes = (VkDeviceSize(total) * width + 3) & ~3ull;
                if (kept_indices_end_ + bytes > kIndicesSize) {  // full, for example after many levels: start again
                    submit_and_wait();
                    ++ring_epoch_;
                    std::fill(kept_indices_.begin(), kept_indices_.end(), KeptIndices{});
                    kept_indices_end_ = 0;
                }
                if (bytes <= kIndicesSize) {
                    IndexRange same;
                    kept = {ea, total, width == 4, marks, false, 0, 0, rest_.now(), kIndicesAt + kept_indices_end_};
                    convert(mem.host(ea), total, ring_map_ + kept.at, same);
                    kept.lo = same.lo, kept.hi = same.hi, kept.restarts = same.restarts;
                    kept_indices_end_ += bytes;
                }
            } else if (n == 1) {
                mirror_.used(ea, total * width, flips_, work_done());
            }
        }
        if (!r.restarts || strip) {
            g.index_type = width == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            g.restart = r.restarts;
            g.count = total;
            lo = r.lo;
            hi = r.hi;
            return lo <= hi;
        }
    }
    // Everything else as a list of 32-bit indices made here.
    std::vector<uint32_t> src;
    src.reserve(total);
    lo = UINT32_MAX;
    hi = 0;
    for (const auto& [f, c] : d.ranges)
        for (uint32_t i = 0; i < c; ++i) {
            const uint32_t v = !indexed          ? f + i
                               : d.index_16bit ? load_be<uint16_t>(mem.host(ib + (f + i) * 2))
                                               : load_be<uint32_t>(mem.host(ib + (f + i) * 4));
            if (restart && v == restart_index) {
                if (strip) src.push_back(UINT32_MAX);
                g.restart |= strip;
                continue;
            }
            src.push_back(v);
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
    if (d.kind == DrawCommand::Kind::Inline)
        for (uint32_t i = 0; i < g.count; ++i) src.push_back(i);
    if (prim == Primitive::LineLoop && !src.empty()) src.push_back(src[0]);
    if (prim == Primitive::Quads) {
        std::vector<uint32_t> quads = std::move(src);
        src.clear();
        for (size_t q = 0; q + 3 < quads.size(); q += 4)
            for (size_t k : {0, 1, 2, 0, 2, 3}) src.push_back(quads[q + k]);
    }
    if (src.empty()) return false;
    g.index_type = VK_INDEX_TYPE_UINT32;
    g.index_at = ring_alloc(src.size() * 4, 4);
    std::memcpy(ring_map_ + g.index_at, src.data(), src.size() * 4);
    g.count = uint32_t(src.size());
    return true;
}

bool Renderer::gather(GuestMemory& mem, const State& s, const DrawCommand& d, const VertexProgramInfo& vpi,
                      VkPrimitiveTopology topology, Geometry& g) {
    const VertexArray(&arrays)[kVertexAttributes] = vertex_stage_.array;
    g.formats = vertex_stage_.formats;
    if (!mirror_started_) {
        mirror_.start(mem, ring_map_ + kMirrorAt);
        mirror_started_ = true;
    }
    apply_touches();
    uint32_t attr[16][4] = {};
    for (uint32_t i = 0; i < 16; ++i)
        if (!g.formats.code[i]) std::memcpy(attr[i], &s.vertex_data[i * 4], 16);

    if (d.kind == DrawCommand::Kind::Inline) {
        // The enabled arrays' formats, interleaved, from the FIFO data.
        uint32_t stride = 0;
        for (uint32_t i = 0; i < 16; ++i) {
            const VertexArray& a = arrays[i];
            attr[i][0] = g.formats.code[i] ? stride : attr[i][0];
            if (a.size) stride += (attribute_bytes(a) + 3) & ~3u;
        }
        g.count = stride ? uint32_t(d.inline_data.size() * 4 / stride) : 0;
        if (!g.count) return false;
        const VkDeviceSize at = ring_alloc(d.inline_data.size() * 4 + 16, 16);
        for (size_t w = 0; w < d.inline_data.size(); ++w) store_be<uint32_t>(ring_map_ + at + 4 * w, d.inline_data[w]);
        for (uint32_t i = 0; i < 16; ++i) {
            if (!g.formats.code[i]) continue;
            attr[i][0] += uint32_t(at);
            attr[i][1] = stride;
        }
        if (d.primitive == Primitive::Quads || d.primitive == Primitive::LineLoop) {
            uint32_t lo, hi;
            if (!gather_indices(mem, s, d, topology, g, lo, hi)) return false;
        }
    } else {
        uint32_t lo = 0, hi = 0;
        if (!gather_indices(mem, s, d, topology, g, lo, hi) || hi - lo > (1u << 22)) return false;
        const uint32_t count = hi - lo + 1;
        const uint32_t first = lo + (d.kind == DrawCommand::Kind::Indexed ? s.reg(SetVertexDataBaseIndex) : 0);
        const uint32_t numbered_from = g.indexed ? lo : 0;  // the shader's number of the first vertex copied
        // Arrays that interleave in memory are copied once.
        struct Span {
            GuestAddr from, to;  // of the first vertex
            uint32_t stride, inputs;
        } spans[16];
        GuestAddr bases[16] = {};
        uint32_t n = 0;
        for (uint32_t i = 0; i < 16; ++i) {
            if (!g.formats.code[i]) continue;
            const VertexArray& a = arrays[i];
            const GuestAddr base = bases[i] = location_address(a.location, a.offset + s.reg(SetVertexDataBaseOffset));
            if (!base) return false;
            const GuestAddr end = base + attribute_bytes(a);
            uint32_t k = 0;
            for (; k < n; ++k)
                if (spans[k].stride == a.stride && std::max(spans[k].to, end) - std::min(spans[k].from, base) <= a.stride) break;
            if (k == n) spans[n++] = {base, end, a.stride, 0};
            spans[k].from = std::min(spans[k].from, base);
            spans[k].to = std::max(spans[k].to, end);
            spans[k].inputs |= 1u << i;
        }
        for (uint32_t k = 0; k < n; ++k) {
            const Span& p = spans[k];
            const GuestAddr from = (p.from + first * p.stride) & ~3u;
            const uint32_t bytes = (p.to + first * p.stride - from) + (count - 1) * p.stride;
            VkDeviceSize at;
            if (mirror_.holds(from, bytes)) {
                at = kMirrorAt + (from - kLocalBase);
            } else {
                at = ring_alloc(VkDeviceSize(bytes) + 16, 16);
                std::memcpy(ring_map_ + at, mem.host(from), bytes);
                vertex_bytes_ += bytes;
                mirror_.used(from, bytes, flips_, work_done());
            }
            for (uint32_t i = 0; i < 16; ++i) {
                if (!(p.inputs & (1u << i))) continue;
                attr[i][0] = uint32_t(at) + (bases[i] + first * p.stride - from) - numbered_from * p.stride;
                attr[i][1] = p.stride;
            }
        }
    }

    // Vertex constants, unless the ring holds these already.
    const uint32_t constants = std::max(vpi.constants, 1u);
    if (constants_version_ != s.constants_version || constants_epoch_ != ring_epoch_ || constants_count_ < constants) {
        constants_at_ = ring_alloc(constants * 16, 256);
        std::memcpy(ring_map_ + constants_at_, s.transform_constants.data(), constants * 16);
        constants_version_ = s.constants_version;
        constants_count_ = constants;
        constants_epoch_ = ring_epoch_;
    }
    g.constants_at = constants_at_;

    float draw[12];
    for (int i = 0; i < 4; ++i) {
        draw[i] = s.regf(SetViewportScale + 4 * i);
        draw[4 + i] = s.regf(SetViewportOffset + 4 * i);
    }
    draw[8] = float(target_w_);
    draw[9] = float(target_h_);
    const uint32_t branch_bits = s.reg(SetTransformBranchBits);  // read as bits by BRB/CLB
    std::memcpy(&draw[10], &branch_bits, 4);
    draw[11] = s.reg(SetUserClipPlaneControl) ? 1.0f : 0.0f;  // the game uses all six planes or none
    g.draw_at = ring_alloc(shader_if::kDrawBlockSize, 256);
    std::memcpy(ring_map_ + g.draw_at, draw, sizeof(draw));
    std::memcpy(ring_map_ + g.draw_at + sizeof(draw), attr, sizeof(attr));
    return true;
}

bool topology_of(Primitive p, VkPrimitiveTopology& t) {
    switch (p) {
        case Primitive::Points: t = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; return true;
        case Primitive::Lines: t = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; return true;
        case Primitive::LineStrip: case Primitive::LineLoop: t = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; return true;
        // Vulkan has no quads: gather_indices makes triangles of them.
        case Primitive::Triangles: case Primitive::Quads: t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; return true;
        case Primitive::TriangleStrip: case Primitive::QuadStrip: t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; return true;
        case Primitive::TriangleFan: case Primitive::Polygon: t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; return true;
        default: return false;
    }
}

void Renderer::draw(GuestMemory& mem, const State& s, const DrawCommand& d) {
    ++draws_;
    auto skip = [&] { ++skipped_; };
    VkPrimitiveTopology topology;
    if (!topology_of(d.primitive, topology) || !bind_targets(mem, s)) return skip();

    // Vertex program: one shader for each layout of its arrays.
    const uint32_t vp_start = s.vertex_program_start();
    if (vp_version_ != s.program_version || vp_start_ != vp_start) {
        vp_info_ = scan_vertex_program(s.transform_program.data(), vp_start);
        vp_version_ = s.program_version;
        vp_start_ = vp_start;
    }
    const VertexProgramInfo& vpi = vp_info_;
    VertexStage& vx = vertex_stage_;
    const bool inlined = d.kind == DrawCommand::Kind::Inline;
    if (!vx.module || vx.arrays != s.version(Group::Arrays) || vx.program != vp_version_ || vx.start != vp_start || vx.inlined != inlined) {
        vx.module = VK_NULL_HANDLE;
        for (uint32_t i = 0; i < kVertexAttributes; ++i) vx.array[i] = s.vertex_array(i);
        vx.formats = vertex_formats(vx.array, s.reg(SetVertexDataBaseOffset), inlined, vpi.inputs);
        const uint64_t vs_key = hash_bytes(&vx.formats, sizeof(vx.formats), vpi.hash ^ 0x5653);
        if (failed_.count(vs_key)) return skip();
        if (auto it = modules_.find(vs_key); it != modules_.end()) {
            vx.module = it->second;
        } else {
            const ShaderResult r = translate_vertex_program(s.transform_program.data(), vp_start, vx.formats);
            if (!r.ok) {
                SLY4_WARN("RSX: %s", r.error.c_str());
                failed_.insert(vs_key);
                return skip();
            }
            vx.module = module(vs_key, r.spirv, effect_recipe(vpi.hash, vx.formats));
        }
        if (!vx.module) return skip();
        vx.arrays = s.version(Group::Arrays);
        vx.program = vp_version_;
        vx.start = vp_start;
        vx.inlined = inlined;
    }
    const VkShaderModule vs = vx.module;

    // Fragment program (compared with guest memory every draw: its constants change in place).
    const GuestAddr fp_ea = location_address(s.fragment_program_location(), s.fragment_program_offset());
    if (!fp_ea) return skip();
    const uint8_t* fp = mem.host(fp_ea);
    const FragmentProgramInfo& fpi = fragment_code(fp_ea, fp).info;
    FragmentProgramKey fk{};
    fk.shader_control = s.reg(SetShaderControl);
    if (s.reg(SetAlphaTestEnable)) fk.alpha_func = s.reg(SetAlphaFunc);
    for (uint32_t left = fpi.textures; left; left &= left - 1) {
        const uint32_t t = uint32_t(std::countr_zero(left));
        Unit& unit = units_[t];
        if (unit.version != s.texture_version(t)) {
            unit.version = s.texture_version(t);
            const Texture tex = s.texture(t);
            if (std::memcmp(&unit.regs, &tex, sizeof(tex)) != 0) {
                unit.regs = tex;
                unit.epoch = 0;
            }
            unit.dims = tex.cubemap ? 6 : tex.dimension == 3 ? 3 : 2;
            unit.shadow = unit.dims == 2 && shadow_texture(tex);
        }
        fk.texture_dims[t] = uint8_t(unit.dims);
        if (unit.shadow) fk.shadow |= 1u << t;
    }
    FragmentStage& fr = fragment_stage_;
    if (!fr.module || fr.program != fpi.hash || std::memcmp(&fr.key, &fk, sizeof(fk)) != 0) {
        fr.module = VK_NULL_HANDLE;
        uint64_t fs_key = hash_bytes(&fk, sizeof(fk), fpi.hash);
        if (fpi.position) fs_key = hash_bytes("scaled", 6, fs_key);  // stored programs from before --scale do not know the size of a pixel
        if (failed_.count(fs_key)) return skip();
        if (auto it = modules_.find(fs_key); it != modules_.end()) {
            fr.module = it->second;
        } else {
            const ShaderResult r = translate_fragment_program(fp, fpi, fk);
            if (!r.ok) {
                SLY4_WARN("RSX: %s", r.error.c_str());
                failed_.insert(fs_key);
                return skip();
            }
            fr.module = module(fs_key, r.spirv, effect_recipe(fpi.hash, fk));
        }
        if (!fr.module) return skip();
        fr.program = fpi.hash;
        std::memcpy(&fr.key, &fk, sizeof(fk));
    }
    const VkShaderModule fs = fr.module;

    // Textures (uploads happen outside of rendering).
    apply_cpu_writes();
    for (uint32_t left = fpi.textures; left; left &= left - 1) {
        const uint32_t t = uint32_t(std::countr_zero(left));
        Unit& unit = units_[t];
        if (unit.epoch == texture_epoch_) continue;
        const Texture& tex = unit.regs;
        Image* img;
        from_memory_ = false;
        if (unit.shadow) {
            img = depth_texture(tex);
            if (!img) img = dummy_depth_.get();
        } else {
            img = texture(mem, tex, unit.dims);
            if (!img) img = unit.dims == 6 ? dummy_cube_.get() : unit.dims == 3 ? dummy3d_.get() : dummy2d_.get();
        }
        img->used_flip = flips_;
        unit.image_id = img->id;
        unit.info = {sampler(tex), img->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        unit.epoch = from_memory_ ? texture_epoch_ : 0;
    }
    const VkDescriptorSet texture_descriptors = fpi.textures ? texture_set(fpi.textures) : VK_NULL_HANDLE;

    // Vertices and constants. If the ring was full, what was gathered before may be gone.
    Geometry g;
    VkDeviceSize fs_at = 0;
    const uint32_t nconst = uint32_t(fpi.constant_offsets.size());
    for (int attempt = 0;; ++attempt) {
        const uint64_t epoch = ring_epoch_;
        g = Geometry{};
        if (attempt == 3 || !gather(mem, s, d, vpi, topology, g)) return skip();
        fs_at = ring_alloc(VkDeviceSize((nconst ? nconst : 1) + 1) * 16, 256);
        if (epoch == ring_epoch_) break;
    }
    auto* fc = reinterpret_cast<uint32_t*>(ring_map_ + fs_at);
    for (uint32_t c = 0; c < nconst; ++c) {
        // Big-endian words with their halves swapped.
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(fp + fpi.constant_offsets[c]));
        const __m128i order = _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
        _mm_store_si128(reinterpret_cast<__m128i*>(fc + 4 * c), _mm_shuffle_epi8(v, order));
    }
    if (capturing()) {  // --rsx-capture: the inline constants, which live in memory, not in methods
        char buf[48];
        std::snprintf(buf, sizeof(buf), "  # fp 0x%08X constants:", fp_ea);
        std::string line = buf;
        for (uint32_t c = 0; c < nconst * 4; ++c) {
            float f;
            std::memcpy(&f, &fc[c], 4);
            std::snprintf(buf, sizeof(buf), "%s%g", c % 4 ? " " : " | ", double(f));
            line += buf;
        }
        capture_note(line);
    }
    const float alpha[4] = {float(s.reg(SetAlphaRef) & 0xFF) / 255.0f, float(1 / scale_), 0, 0};
    std::memcpy(fc + (nconst ? nconst : 1) * 4, alpha, sizeof(alpha));

    // Pipeline.
    PipelineKey& k = pipeline_key_;
    const VkFormat color_format = color_ ? color_->format : VK_FORMAT_UNDEFINED, depth_format = depth_ ? depth_->format : VK_FORMAT_UNDEFINED;
    if (!pipeline_ || pipeline_version_ != s.version(Group::Pipeline) || k.vs != vs || k.fs != fs || k.topology != topology ||
        k.color != color_format || k.depth != depth_format || bool(k.restart) != g.restart) {
        std::memset(&k, 0, sizeof(k));  // compared and hashed as bytes, padding included
        k.vs = vs;
        k.fs = fs;
        k.topology = topology;
        k.color = color_format;
        k.depth = depth_format;
        k.blend_enable = s.reg(SetBlendEnable) & 1;
        if (k.blend_enable) {
            k.blend_sf = s.reg(SetBlendFuncSfactor);
            k.blend_df = s.reg(SetBlendFuncDfactor);
            k.blend_eq = s.reg(SetBlendEquation);
        }
        k.color_mask = s.reg(SetColorMask);
        k.depth_test = s.reg(SetDepthTestEnable) & 1;
        k.depth_write = s.reg(SetDepthMask) & 1;
        k.depth_func = s.reg(SetDepthFunc);
        k.stencil[0] = s.reg(SetStencilTestEnable) & 1;
        if (k.stencil[0]) {
            k.stencil[1] = s.reg(SetStencilFunc);
            k.stencil[2] = s.reg(SetStencilFuncMask);
            k.stencil[3] = s.reg(SetStencilMask);
            k.stencil[4] = s.reg(SetStencilOpFail);
            k.stencil[5] = s.reg(SetStencilOpZfail);
            k.stencil[6] = s.reg(SetStencilOpZpass);
        }
        k.restart = g.restart;
        if (s.reg(SetCullFaceEnable) & 1) {
            switch (s.reg(SetCullFace)) {
                case 0x404: k.cull = VK_CULL_MODE_FRONT_BIT; break;           // GL_FRONT
                case 0x405: k.cull = VK_CULL_MODE_BACK_BIT; break;            // GL_BACK
                case 0x408: k.cull = VK_CULL_MODE_FRONT_AND_BACK; break;      // GL_FRONT_AND_BACK
                default: break;
            }
        }
        // SET_FRONT_FACE: 0x900 GL_CW, 0x901 GL_CCW, in window coordinates with y up (GL). Our
        // window y grows downwards (the VP's viewport transform), which mirrors the winding.
        k.front_face = (s.reg(SetFrontFace) == 0x900) != kMirroredWinding ? VK_FRONT_FACE_CLOCKWISE
                                                                          : VK_FRONT_FACE_COUNTER_CLOCKWISE;
        pipeline_ = pipeline(k);
        if (!pipeline_) return skip();
        pipeline_version_ = s.version(Group::Pipeline);
    }
    const VkPipeline p = pipeline_;

    // Record. Depth counts as drawn only when written: the menu samples its depth buffer
    // (as A8R8G8B8) while it stays bound, and each read would otherwise read it back again.
    begin_rendering();
    if (depth_ && ((k.depth_test && k.depth_write) || k.stencil[0])) {
        drawn(*depth_);
        ++depth_->writes;
    }
    VkCommandBuffer c = cmd();
    if (bound_.pipeline != p) vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_.pipeline = p);
    if (!bound_.any || bound_.raster != s.version(Group::Raster) || bound_.topology != topology || bound_.depth != depth_ ||
        bound_.width != target_w_ || bound_.height != target_h_) {
        bound_.raster = s.version(Group::Raster);
        bound_.topology = topology;
        bound_.depth = depth_;
        if (!bound_.any || bound_.width != target_w_ || bound_.height != target_h_) {
            const VkViewport viewport{0, 0, float(px(target_w_)), float(px(target_h_)), 0.0f, 1.0f};
            vkCmdSetViewport(c, 0, 1, &viewport);
            bound_.width = target_w_;
            bound_.height = target_h_;
        }
        const VkRect2D scissor = scissor_of(s);
        if (!bound_.any || std::memcmp(&bound_.scissor, &scissor, sizeof(scissor)) != 0) {
            vkCmdSetScissor(c, 0, 1, &scissor);
            bound_.scissor = scissor;
        }
        const uint32_t bc = s.reg(SetBlendColor);
        if (!bound_.any || bound_.blend != bc) {
            const float blend_constants[4] = {float((bc >> 16) & 0xFF) / 255.0f, float((bc >> 8) & 0xFF) / 255.0f,
                                              float(bc & 0xFF) / 255.0f, float(bc >> 24) / 255.0f};
            vkCmdSetBlendConstants(c, blend_constants);
            bound_.blend = bc;
        }
        const uint32_t stencil = s.reg(SetStencilFuncRef) & 0xFF;
        if (!bound_.any || bound_.stencil != stencil)
            vkCmdSetStencilReference(c, VK_STENCIL_FACE_FRONT_AND_BACK, bound_.stencil = stencil);
        set_rules(rules_of(s, topology));
    }
    bound_.any = true;
    const uint32_t offsets[3] = {uint32_t(g.constants_at), uint32_t(fs_at), uint32_t(g.draw_at)};
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &buffer_set_, 3, offsets);
    if (texture_descriptors && bound_.textures != texture_descriptors)
        vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1,
                                &(bound_.textures = texture_descriptors), 0, nullptr);
    if (g.indexed) {
        if (bound_.index_type != g.index_type) vkCmdBindIndexBuffer(c, ring_, 0, bound_.index_type = g.index_type);
        vkCmdDrawIndexed(c, g.count, 1, uint32_t(g.index_at >> (g.index_type == VK_INDEX_TYPE_UINT16 ? 1 : 2)), 0, 0);
    } else {
        vkCmdDraw(c, g.count, 1, 0, 0);
    }
    ++draws_pending_;
}

// ---------------------------------------------------------------- flip
void Renderer::present_from(Image* src, GuestMemory& mem, const DisplayBuffer& db) {
    const uint32_t w = db.width, h = db.height;
    std::lock_guard<std::mutex> lk(front_lock_);
    Image* front = fronts_.empty() ? nullptr : fronts_.back().get();
    if (!front || front->width != w || front->height != h) {
        auto img = make_surface(w, h, VK_FORMAT_R8G8B8A8_UNORM,
                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
                              VK_IMAGE_ASPECT_COLOR_BIT);
        if (!img) return;
        front = img.get();
        fronts_.push_back(std::move(img));
    }
    transition(*front, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (src) {
        transition(*src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {int32_t(px(std::min(w, src->width))), int32_t(px(std::min(h, src->height))), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstOffsets[1] = blit.srcOffsets[1];
        vkCmdBlitImage(cmd(), src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, front->image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
    } else {
        // Nothing rendered there: the display buffer as the CPU left it (A8R8G8B8).
        Image* const small = native_size(*front);
        if (!small) return;
        transition(*small, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkDeviceSize at = ring_alloc(VkDeviceSize(w) * h * 4, 16);
        const uint8_t* p = mem.host(kLocalBase + db.offset);
        uint8_t* o = ring_map_ + at;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const uint8_t* px = p + size_t(y) * db.pitch + x * 4;
                uint8_t* q = o + (size_t(y) * w + x) * 4;
                q[0] = px[1];
                q[1] = px[2];
                q[2] = px[3];
                q[3] = 255;
            }
        VkBufferImageCopy copy{};
        copy.bufferOffset = at;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {w, h, 1};
        vkCmdCopyBufferToImage(cmd(), ring_, small->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        resample(*small, *front);
    }
    if (const float exponent = gamma(); exponent != 1 && (brightness_ || (brightness_ = Brightness::create(dev_)))) {
        if (!brightness_->fits(front->view)) submit_and_wait();
        transition(*front, VK_IMAGE_LAYOUT_GENERAL);
        brightness_->record(cmd(), front->view, front->real_width, front->real_height, exponent);
    }
    transition(*front, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    submit();  // under the lock: the window only gets an image the queue has already
    front_source_ = {front->image, front->real_width, front->real_height};
}

// A new level brings other textures at other places, and the old ones would stay for ever.
void Renderer::limit_textures() {
    VkDeviceSize bytes = 0;
    std::vector<std::pair<uint64_t, const TextureKey*>> old;
    for (const auto& [key, img] : textures_) {
        if (!img) continue;
        bytes += img->bytes;
        if (img->used_flip + kTextureRest < flips_) old.push_back({img->used_flip, &key});
    }
    most_textures_ = std::max(most_textures_, textures_.size());
    most_texture_bytes_ = std::max(most_texture_bytes_, bytes);
    if (textures_.size() <= kMostTextures && bytes <= kMostTextureBytes) return;
    std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [used, key] : old) {
        if (textures_.size() <= kMostTextures * 3 / 4 && bytes <= kMostTextureBytes * 3 / 4) break;
        const auto it = textures_.find(*key);
        bytes -= it->second->bytes;
        retired_.push_back(std::move(it->second));
        textures_.erase(it);
        ++textures_dropped_;
    }
    ++texture_epoch_;
}

// A number here that grows with the time and not with the places visited is a leak.
void Renderer::log_memory() const {
    PROCESS_MEMORY_COUNTERS_EX memory{};
    K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
    VkDeviceSize bytes = 0;
    for (const auto& [key, img] : textures_) bytes += img ? img->bytes : 0;
    SLY4_INFO("memory: %.0f MiB, %zu textures of %.0f MiB, %zu pipelines, %zu programs, %zu samplers, %zu surfaces, %zu command buffers", double(memory.PrivateUsage) / double(1u << 20),
              textures_.size(), double(bytes) / double(1u << 20), pipelines_.size(), modules_.size(), samplers_.size(), surfaces_.size(), free_cmds_.size() + in_flight_.size());
}

void Renderer::flip(GuestMemory& mem, const State&, uint32_t buffer) {
    ++flips_;
    if (flips_ % 3600 == 0) log_memory();
    if (flips_ % 60 == 0) {
        limit_textures();
        most_fragment_code_ = std::max(most_fragment_code_, fragment_code_.size());
        if (fragment_code_.size() > kMostFragmentCode)
            std::erase_if(fragment_code_, [&](const auto& f) { return f.second.used_flip + kTextureRest < flips_; });
    }
    ++texture_epoch_;  // the bytes of every texture are checked again
    end_rendering();
    const DisplayBuffer db = display_buffer(buffer);
    if (!db.width || !db.height) return;
    Image* src = nullptr;
    if (auto it = surfaces_.find(kLocalBase + db.offset); it != surfaces_.end()) {
        src = it->second.get();
        if (src->cpu_dirty) upload_surface(mem, it->first, *src);
    }
    present_from(src, mem, db);

    const std::string asked = opt_.dump_dir.empty() ? std::string() : asked_picture();
    const bool dump = !asked.empty() || (!opt_.dump_dir.empty() && opt_.dump_every && flips_ >= opt_.dump_first && flips_ % opt_.dump_every == 0);
    const uint32_t shown_w = front_source_.width, shown_h = front_source_.height;
    const VkDeviceSize bytes = VkDeviceSize(shown_w) * shown_h * 4;
    if (dump && ensure_readback(bytes)) {
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {shown_w, shown_h, 1};
        vkCmdCopyImageToBuffer(cmd(), front_source_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_, 1, &copy);
        submit_and_wait();
    }
    next_frame();
    if (dump && readback_size_ >= bytes) {
        std::error_code ec;
        std::filesystem::create_directories(opt_.dump_dir, ec);
        char name[64];
        std::snprintf(name, sizeof(name), "/frame_%06" PRIu64 ".png", flips_);
        std::vector<uint8_t> px(readback_map_, readback_map_ + bytes);
        // On another thread, so that the picture does not make the next frame late.
        std::erase_if(png_writes_, [](const std::future<void>& w) { return w.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
        png_writes_.push_back(std::async(std::launch::async, [px = std::move(px), file = opt_.dump_dir + (asked.empty() ? name : "/" + asked + ".png"), shown_w, shown_h]() mutable {
            for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
            write_png(file, px.data(), shown_w, shown_h);
        }));
    }
}

void Renderer::summary() {
    SLY4_INFO("RSX/Vulkan: %" PRIu64 " draws (%" PRIu64 " not drawn), %zu pipelines, %zu programs, %" PRIu64
              " textures uploaded, %zu surfaces, %" PRIu64 " reads from the GPU, %" PRIu64 " copies on the GPU, %" PRIu64
              " surfaces overwritten by the CPU; %.1f GiB of textures checked, %.1f GiB of vertices copied",
              draws_, skipped_, pipelines_.size(), modules_.size(), texture_uploads_, surfaces_.size(), flushes_, gpu_copies_,
              cpu_overwrites_, double(hashed_bytes_) / double(1u << 30), double(vertex_bytes_) / double(1u << 30));
    SLY4_INFO("RSX/Vulkan: at most %zu textures and %.0f MiB of them on the card at a time, %" PRIu64 " old ones removed; at most %zu fragment programs", most_textures_,
              double(most_texture_bytes_) / double(1u << 20), textures_dropped_, most_fragment_code_);
    SLY4_INFO("RSX/Vulkan: %u pages of vertices in the copy of the video memory, %" PRIu64 " left it after a write", mirror_.pages(), mirror_.dropped());
    SLY4_INFO("RSX/Vulkan: %s", store_->summary().c_str());
    if (smoothed_) SLY4_INFO("RSX/Vulkan: edges smoothed in %" PRIu64 " pictures", smoothed_);
    store_->save_driver_cache();
}

}  // namespace

std::unique_ptr<VulkanRenderer> create_vulkan_renderer(VulkanContext& ctx, const VulkanRendererOptions& opt) {
    auto r = std::make_unique<Renderer>(ctx, opt);
    if (!r->init()) return nullptr;
    return r;
}

}  // namespace sly4::rsx
