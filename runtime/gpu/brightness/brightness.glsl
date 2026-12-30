#version 460
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0, rgba8) uniform image2D picture;
layout(push_constant) uniform Push { float gamma; };

void main() {
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(at, imageSize(picture)))) return;
    vec4 color = imageLoad(picture, at);
    imageStore(picture, at, vec4(pow(color.rgb, vec3(gamma)), color.a));
}
