#!/usr/bin/env bash
# Compiles the shaders that are written by hand into the arrays that the build uses. Needs glslang.
set -euo pipefail
cd "$(dirname "$0")/../runtime/gpu/smaa"
tmp=$(mktemp -d)
echo "// Written by tools/shaders.sh from smaa.glsl." > smaa_spv.inl
for pass in 0 1 2; do
    for stage in vert frag; do
        define=$([ $stage = vert ] && echo -DVERTEX || echo -DFRAGMENT)
        glslang -V -g0 --target-env vulkan1.3 -S $stage $define -DPASS=$pass --vn smaa_${stage}_$pass -o "$tmp/out.h" smaa.glsl > "$tmp/log" || { cat "$tmp/log"; exit 1; }
        grep -v '^[[:space:]]*//' "$tmp/out.h" | grep -v '#pragma once' | tr -d '\r' >> smaa_spv.inl
    done
done
wc -c smaa_spv.inl
