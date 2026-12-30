// RSX vertex and fragment programs -> SPIR-V (docs/GPU.md).
//
// Vertex programs (NV40 VP) are 128-bit instructions in the transform program memory;
// fragment programs (NV40 FP) are 128-bit instructions in guest memory, each 32-bit word
// with its halves swapped, and constants inline after the instruction that uses them.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sly4::rsx {

// Shader interface shared by both translators and the Vulkan backend.
namespace shader_if {
// Vertex shader, set 0. Binding 0: vec4 c[468]. Binding 2: vec4 scale; vec4 offset; vec4
// target (surface width, height, branch bits, 1 with clip planes); uvec4 attr[16]. Binding 3: the raw bytes of the vertex
// arrays as words. The input v[i] of vertex n is decoded from the bytes at
// attr[i].x + n * attr[i].y, or is attr[i] itself when it is a constant (VertexFormats).
// Outputs at these locations:
constexpr uint32_t kCol0 = 1, kCol1 = 2, kFog = 3, kTex0 = 4;  // TEX0..TEX9 at 4..13
constexpr uint32_t kVsConstants = 468;
constexpr uint32_t kDrawBinding = 2, kVertexBytesBinding = 3;
constexpr uint32_t kDrawBlockSize = (3 + 16) * 16;
// Fragment shader: uniform block (set 0, binding 1): vec4 fc[N] (the inline constants, in
// order) followed by vec4 alpha_ref; textures in set 1 at binding `unit`.
constexpr uint32_t kFsUniformBinding = 1, kTextureSet = 1;
}  // namespace shader_if

struct ShaderResult {
    bool ok = false;
    std::string error;
    std::vector<uint32_t> spirv;
};

// ---------------------------------------------------------------- vertex program
struct VertexProgramInfo {
    uint32_t instructions = 0;
    uint32_t inputs = 0;   // bitmask of v[i] read
    uint32_t constants = 0;  // c[0, constants) may be read
    uint64_t hash = 0;     // of the instructions, for caching
    bool clips = false;    // writes distances to clip planes: o5.yzw and o6.yzw
};
// Decodes from `start` (instruction index) up to the instruction with END set.
VertexProgramInfo scan_vertex_program(const uint32_t* program, uint32_t start);
// How each input is laid out in memory: 0 for a constant, else make().
struct VertexFormats {
    uint8_t code[16] = {};
    // type: SET_VERTEX_DATA_ARRAY_FORMAT's (VertexType), size: 1 to 4 components.
    static uint8_t make(uint32_t type, uint32_t size, bool unaligned) {
        return uint8_t((type & 7) | (size & 7) << 3 | (unaligned ? 0x40 : 0));
    }
};
ShaderResult translate_vertex_program(const uint32_t* program, uint32_t start, const VertexFormats& formats = {});

// ---------------------------------------------------------------- fragment program
// Texture dimensions the fragment program samples, per unit (2 = 2D, 3 = 3D, 6 = cube).
struct FragmentProgramInfo {
    uint32_t instructions = 0;    // 128-bit slots, constants included
    uint32_t size = 0;            // bytes
    std::vector<uint32_t> constant_offsets;  // byte offsets of the inline constants
    uint32_t textures = 0;        // bitmask of units sampled
    uint64_t hash = 0;            // of the code without the constant values
    bool position = false;        // reads the position in the window
};
// `code` points at the guest bytes of the program (big-endian words); at most `max` bytes.
FragmentProgramInfo scan_fragment_program(const uint8_t* code, uint32_t max);

struct FragmentProgramKey {
    uint32_t shader_control = 0;  // SET_SHADER_CONTROL (32-bit exports, depth replace)
    uint32_t texture_dims[16] = {};
    uint32_t alpha_func = 0;      // 0 = no alpha test, else the GL compare function
    uint32_t shadow = 0;          // units holding depth textures sampled with a comparison
};
ShaderResult translate_fragment_program(const uint8_t* code, const FragmentProgramInfo& info,
                                        const FragmentProgramKey& key);

}  // namespace sly4::rsx
