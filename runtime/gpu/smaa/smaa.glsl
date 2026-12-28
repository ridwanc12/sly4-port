#version 450
// The three passes of SMAA 1x for Vulkan. tools/shaders.sh compiles them into smaa_spv.inl.
#extension GL_GOOGLE_include_directive : require

layout(push_constant) uniform Push { vec4 metrics; };  // 1 / width, 1 / height, width, height
#define SMAA_RT_METRICS metrics
#define SMAA_GLSL_4
#define SMAA_PRESET_ULTRA
#ifdef VERTEX
#define SMAA_INCLUDE_PS 0
#define SMAA_INCLUDE_VS 1
#define IO out
#else
#define SMAA_INCLUDE_PS 1
#define SMAA_INCLUDE_VS 0
#define IO in
#endif
#include "SMAA.hlsl"

layout(location = 0) IO vec2 uv;
#if PASS == 0
layout(location = 1) IO vec4 offset[3];
#elif PASS == 1
layout(location = 1) IO vec2 pixel;
layout(location = 2) IO vec4 offset[3];
#else
layout(location = 1) IO vec4 offset;
#endif

#ifdef VERTEX
void main() {
    uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
#if PASS == 0
    SMAAEdgeDetectionVS(uv, offset);
#elif PASS == 1
    SMAABlendingWeightCalculationVS(uv, pixel, offset);
#else
    SMAANeighborhoodBlendingVS(uv, offset);
#endif
}
#else
layout(binding = 0) uniform sampler2D picture;
layout(binding = 1) uniform sampler2D edges;
layout(binding = 2) uniform sampler2D area;
layout(binding = 3) uniform sampler2D search;
layout(binding = 4) uniform sampler2D weights;
layout(location = 0) out vec4 color;
void main() {
#if PASS == 0
    color = vec4(SMAAColorEdgeDetectionPS(uv, offset, picture), 0.0, 0.0);
#elif PASS == 1
    color = SMAABlendingWeightCalculationPS(uv, pixel, offset, edges, area, search, vec4(0.0));
#else
    color = SMAANeighborhoodBlendingPS(uv, offset, picture, weights);
#endif
}
#endif
