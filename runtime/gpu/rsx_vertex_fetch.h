// The value of a vertex program input, decoded in the shader from the raw big-endian bytes
// of its vertex array (rsx_shaders.h, shader_if). Missing components are 0, 0, 0, 1.
#pragma once

#include <algorithm>

#include "gpu/rsx_shader_util.h"
#include "gpu/rsx_shaders.h"
#include "rsx/rsx_state.h"

namespace sly4::rsx {

class VertexFetch {
    using Id = spv::Id;

public:
    VertexFetch(spv::Builder& builder, Vec& vec) : b(builder), v(vec), u(b.t_uint()) {
        const Id words = b.t_runtime_array(u);
        b.decorate(words, spv::ArrayStride, {4});
        const Id block = b.t_struct({words});
        b.decorate(block, spv::BufferBlock);
        b.member_decorate(block, 0, spv::NonWritable);
        b.member_decorate(block, 0, spv::Offset, {0});
        bytes_ = b.variable(b.t_pointer(spv::Uniform, block), spv::Uniform);
        b.decorate(bytes_, spv::DescriptorSet, {0});
        b.decorate(bytes_, spv::Binding, {shader_if::kVertexBytesBinding});
        index_ = b.variable(b.t_pointer(spv::Input, v.i32), spv::Input);
        b.decorate(index_, spv::BuiltIn, {spv::VertexIndex});
    }
    Id index_variable() const { return index_; }

    // `format` is one of VertexFormats, `attr` the input's uvec4 (offset, stride) or value.
    Id value(uint8_t format, Id attr) {
        if (!format) return b.op(spv::OpBitcast, v.v4, {attr});
        if (!vertex_) vertex_ = b.op(spv::OpBitcast, u, {b.op(spv::OpLoad, v.i32, {index_})});
        const auto type = VertexType(format & 7);
        const uint32_t size = std::min((format >> 3) & 7u, 4u);
        unaligned_ = format & 0x40;
        at_ = b.op(spv::OpIAdd, u, {part(attr, 0), b.op(spv::OpIMul, u, {vertex_, part(attr, 1)})});
        Id c[4] = {b.c_float(0), b.c_float(0), b.c_float(0), b.c_float(1)};
        switch (type) {
            case VertexType::F:
                for (uint32_t i = 0; i < size; ++i) c[i] = b.op(spv::OpBitcast, v.f, {swap32(word(i))});
                break;
            case VertexType::S1:
            case VertexType::SF: {
                const bool half = type == VertexType::SF;
                for (uint32_t i = 0; i < size; i += 2) {
                    const Id w = swap16(word(i / 2));
                    const Id two = b.ext(b.t_vec(v.f, 2), half ? spv::UnpackHalf2x16 : spv::UnpackSnorm2x16,
                                         {half ? finite_halves(w) : w});
                    for (uint32_t k = 0; k < 2 && i + k < size; ++k)
                        c[i + k] = b.op(spv::OpCompositeExtract, v.f, {two, k});
                }
                break;
            }
            case VertexType::S32K:
                for (uint32_t i = 0; i < size; ++i) c[i] = signed_field(swap16(word(i / 2)), i % 2 * 16, 16);
                break;
            case VertexType::UB: {
                const Id four = b.ext(v.v4, spv::UnpackUnorm4x8, {word(0)});
                for (uint32_t i = 0; i < size; ++i) c[i] = v.comp(four, i);
                break;
            }
            case VertexType::UB256: {
                const Id w = word(0);
                for (uint32_t i = 0; i < size; ++i)
                    c[i] = b.op(spv::OpConvertUToF, v.f,
                                {b.op(spv::OpBitFieldUExtract, u, {w, b.c_uint(8 * i), b.c_uint(8)})});
                break;
            }
            case VertexType::CMP: {
                const Id w = swap32(word(0));
                c[0] = v.fdiv(signed_field(w, 0, 11), b.c_float(1023));
                c[1] = v.fdiv(signed_field(w, 11, 11), b.c_float(1023));
                c[2] = v.fdiv(signed_field(w, 22, 10), b.c_float(511));
                break;
            }
            default: break;
        }
        return v.vec4(c[0], c[1], c[2], c[3]);
    }

private:
    spv::Builder& b;
    Vec& v;
    Id u, bytes_ = 0, index_ = 0, vertex_ = 0, at_ = 0;
    bool unaligned_ = false;

    Id part(Id uvec4, uint32_t i) { return b.op(spv::OpCompositeExtract, u, {uvec4, i}); }
    Id shr(Id a, Id n) { return b.op(spv::OpShiftRightLogical, u, {a, n}); }
    Id shl(Id a, Id n) { return b.op(spv::OpShiftLeftLogical, u, {a, n}); }
    Id masked(Id a, uint32_t mask) { return b.op(spv::OpBitwiseAnd, u, {a, b.c_uint(mask)}); }
    Id either(Id a, Id c) { return b.op(spv::OpBitwiseOr, u, {a, c}); }
    Id load(Id index) {
        return b.op(spv::OpLoad, u, {b.op(spv::OpAccessChain, b.t_pointer(spv::Uniform, u), {bytes_, b.c_int(0), index})});
    }
    // The i-th word from at_, as a little-endian load.
    Id word(uint32_t i) {
        const Id index = b.op(spv::OpIAdd, u, {shr(at_, b.c_uint(2)), b.c_uint(i)});
        const Id low = load(index);
        if (!unaligned_) return low;
        const Id shift = shl(masked(at_, 3), b.c_uint(3));
        // The high part in two shifts, because a shift by 32 is undefined.
        const Id high = shl(shl(load(b.op(spv::OpIAdd, u, {index, b.c_uint(1)})), b.c_uint(1)),
                            b.op(spv::OpISub, u, {b.c_uint(31), shift}));
        return either(shr(low, shift), high);
    }
    Id swap16(Id w) { return either(shl(masked(w, 0x00FF00FF), b.c_uint(8)), masked(shr(w, b.c_uint(8)), 0x00FF00FF)); }
    Id swap32(Id w) {
        const Id s = swap16(w);
        return either(shl(s, b.c_uint(16)), shr(s, b.c_uint(16)));
    }
    Id signed_field(Id w, uint32_t offset, uint32_t bits) {
        const Id i = b.op(spv::OpBitcast, v.i32, {w});
        return b.op(spv::OpConvertSToF, v.f, {b.op(spv::OpBitFieldSExtract, v.i32, {i, b.c_uint(offset), b.c_uint(bits)})});
    }
    // The RSX has no infinity or NaN in a half float: they become 65504 and 0.
    Id finite_halves(Id w) {
        for (uint32_t s : {0u, 16u}) {
            const Id special = b.op(spv::OpIEqual, v.bl, {masked(w, 0x7C00u << s), b.c_uint(0x7C00u << s)});
            const Id infinite = b.op(spv::OpIEqual, v.bl, {masked(w, 0x3FFu << s), b.c_uint(0)});
            const Id cleared = masked(w, ~(0x7FFFu << s));
            const Id fixed = b.op(spv::OpSelect, u, {infinite, either(cleared, b.c_uint(0x7BFFu << s)), cleared});
            w = b.op(spv::OpSelect, u, {special, fixed, w});
        }
        return w;
    }
};

}  // namespace sly4::rsx
