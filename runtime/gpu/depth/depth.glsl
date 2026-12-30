#version 460
#extension GL_EXT_samplerless_texture_functions : require
#ifdef VERTEX
void main() { gl_Position = vec4(vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1) * 4.0 - 1.0, 0.0, 1.0); }
#endif

#ifdef FRAGMENT
layout(set = 0, binding = 0) uniform texture2D depth;
layout(push_constant) uniform Push { vec2 scale, offset; };

void main() {
    ivec2 at = clamp(ivec2(floor(gl_FragCoord.xy * scale + offset)), ivec2(0), textureSize(depth, 0) - 1);
    gl_FragDepth = texelFetch(depth, at, 0).r;
}
#endif

#ifdef COMPUTE
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform texture2D depth;
layout(set = 0, binding = 1, rgba8) uniform writeonly image2D color;
layout(push_constant) uniform Push { int first_line; };

void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(at, imageSize(color)))) return;
    ivec2 from = min(at + ivec2(0, first_line), textureSize(depth, 0) - 1);
    uint bits = uint(round(clamp(texelFetch(depth, from, 0).r, 0.0, 1.0) * 16777215.0));
    imageStore(color, at, vec4(bits & 255u, bits >> 8 & 255u, bits >> 16, 0u) / 255.0);
}
#endif
