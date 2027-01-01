// RSX state tracker (docs/GPU.md): every register the FIFO writes, plus the memories
// that are loaded through registers (vertex program, vertex constants), with decoders for
// what the backend needs.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>

#include "rsx/rsx_methods.h"

namespace sly4::rsx {

constexpr uint32_t kTransformProgramSize = 512;    // 128-bit instructions
constexpr uint32_t kTransformConstants = 468;      // vec4
constexpr uint32_t kVertexAttributes = 16;
constexpr uint32_t kTextureUnits = 16;

// Primitive types of SET_BEGIN_END.
enum class Primitive : uint32_t {
    None = 0, Points = 1, Lines = 2, LineLoop = 3, LineStrip = 4, Triangles = 5, TriangleStrip = 6,
    TriangleFan = 7, Quads = 8, QuadStrip = 9, Polygon = 10,
};

// Vertex attribute formats (SET_VERTEX_DATA_ARRAY_FORMAT bits 0-3).
enum class VertexType : uint32_t { S1 = 1, F = 2, SF = 3, UB = 4, S32K = 5, CMP = 6, UB256 = 7 };

struct VertexArray {
    VertexType type;
    uint32_t size;    // components, 0 = disabled
    uint32_t stride;
    uint32_t frequency;
    uint32_t offset;  // in its location
    uint32_t location;
};

struct Surface {
    uint32_t color_format, depth_format, type, antialias;  // SET_SURFACE_FORMAT fields
    uint32_t width, height, x, y;                          // clip
    uint32_t target;                                       // SET_SURFACE_COLOR_TARGET
    uint32_t color_offset[4], color_pitch[4], color_location[4];
    uint32_t depth_offset, depth_pitch, depth_location;
};

struct Texture {
    uint32_t offset, location, format, mipmaps, dimension, width, height, depth, pitch;
    uint32_t address, control0, control1, filter, border, control3;
    // format: the 8-bit CELL_GCM_TEXTURE_* value, with the LN (0x20) and UN (0x40) flags.
    bool enabled() const { return (control0 >> 31) & 1; }
    bool linear() const { return format & 0x20; }  // otherwise swizzled
    bool normalized() const { return !(format & 0x40); }
    uint32_t base_format() const { return format & ~0x60u; }
    bool cubemap = false;
};

// Registers that belong together. A group's version changes with every new value in it, so a reader can keep
// what it made of the group.
enum class Group : uint8_t { Other, Surface, Arrays, Fragment, Pipeline, Raster, Texture0, Count = Texture0 + kTextureUnits };

constexpr std::array<Group, 0x10000 / 4> register_groups() {
    using namespace nv4097;
    std::array<Group, 0x10000 / 4> g{};
    const auto put = [&](Group to, uint32_t first, uint32_t count = 1) {
        for (uint32_t i = 0; i < count; ++i) g[first / 4 + i] = to;
    };
    for (uint32_t r : {SetContextDmaColorA, SetContextDmaColorB, SetContextDmaColorC, SetContextDmaColorD, SetContextDmaZeta, SetSurfacePitchC,
                       SetSurfacePitchD, SetSurfaceColorCOffset, SetSurfaceColorDOffset})
        put(Group::Surface, r);
    put(Group::Surface, SetSurfaceClipHorizontal, (SetSurfacePitchZ - SetSurfaceClipHorizontal) / 4 + 1);
    put(Group::Arrays, SetVertexDataArrayOffset, kVertexAttributes);
    put(Group::Arrays, SetVertexDataArrayFormat, kVertexAttributes);
    put(Group::Arrays, SetVertexDataBaseOffset);
    for (uint32_t r : {SetShaderControl, SetAlphaTestEnable, SetAlphaFunc}) put(Group::Fragment, r);
    for (uint32_t r : {SetBlendEnable, SetBlendFuncSfactor, SetBlendFuncDfactor, SetBlendEquation, SetColorMask, SetDepthTestEnable, SetDepthMask,
                       SetDepthFunc, SetStencilTestEnable, SetStencilFunc, SetStencilFuncMask, SetStencilMask, SetStencilOpFail,
                       SetStencilOpZfail, SetStencilOpZpass, SetCullFaceEnable, SetCullFace, SetFrontFace})
        put(Group::Pipeline, r);
    for (uint32_t r : {SetScissorHorizontal, SetScissorVertical, SetBlendColor, SetStencilFuncRef, SetPolyOffsetFillEnable, SetPolygonOffsetBias,
                       SetPolygonOffsetScaleFactor, SetLineWidth, SetDepthBoundsTestEnable, SetDepthBoundsMin, SetDepthBoundsMax})
        put(Group::Raster, r);
    for (uint32_t t = 0; t < kTextureUnits; ++t) {
        put(Group(uint32_t(Group::Texture0) + t), SetTextureOffset + 0x20 * t, 8);
        put(Group(uint32_t(Group::Texture0) + t), SetTextureControl3 + 4 * t);
    }
    return g;
}
inline constexpr std::array<Group, 0x10000 / 4> kRegisterGroups = register_groups();

class State {
public:
    uint32_t reg(uint32_t method) const { return regs_[(method & 0xFFFF) >> 2]; }
    float regf(uint32_t method) const {
        float f;
        std::memcpy(&f, &regs_[(method & 0xFFFF) >> 2], 4);
        return f;
    }
    void set(uint32_t method, uint32_t v) {
        const uint32_t i = (method & 0xFFFF) >> 2;
        versions_[size_t(kRegisterGroups[i])] += regs_[i] != v;
        regs_[i] = v;
    }
    uint64_t version(Group g) const { return versions_[size_t(g)]; }
    uint64_t texture_version(uint32_t unit) const { return versions_[size_t(Group::Texture0) + unit]; }

    // Memories written through registers.
    std::array<uint32_t, kTransformProgramSize * 4> transform_program{};
    uint32_t transform_program_load = 0;
    std::array<float, kTransformConstants * 4> transform_constants{};
    // Counted up by every write to the two memories above.
    uint64_t program_version = 1, constants_version = 1;
    // Attribute values used when an attribute has no array (SET_VERTEX_DATA*_M).
    std::array<float, kVertexAttributes * 4> vertex_data{};

    // Decoded views.
    Surface surface() const;
    VertexArray vertex_array(uint32_t i) const;
    Texture texture(uint32_t i) const;
    uint32_t vertex_program_start() const { return reg(nv4097::SetTransformProgramStart); }
    // SET_SHADER_PROGRAM: offset of the fragment program and its location (1 local, 2 main).
    uint32_t fragment_program_offset() const { return reg(nv4097::SetShaderProgram) & ~3u; }
    uint32_t fragment_program_location() const { return (reg(nv4097::SetShaderProgram) & 3) - 1; }

private:
    std::array<uint32_t, 0x10000 / 4> regs_{};
    std::array<uint64_t, size_t(Group::Count)> versions_ = [] {
        std::array<uint64_t, size_t(Group::Count)> v;
        v.fill(1);  // 0 = never read
        return v;
    }();
};

// Location of a context DMA handle (SET_CONTEXT_DMA_*): local or main memory.
inline uint32_t dma_location(uint32_t handle) {
    return handle == 0xFEED0001 || handle == 0xBAD68000 ? 1u : 0u;
}

}  // namespace sly4::rsx
