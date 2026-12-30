#!/usr/bin/env bash
# Compiles the shaders that are written by hand into the arrays that the build uses. Needs glslang (GLSLANG names the program).
set -euo pipefail
cd "$(dirname "$0")/../runtime/gpu"
tmp=$(mktemp -d)
compile() {  # OUTPUT NAME STAGE SOURCE [options]
    local out=$1 name=$2 stage=$3 source=$4; shift 4
    "${GLSLANG:-glslang}" -V -g0 --target-env vulkan1.3 -S "$stage" "$@" --vn "$name" -o "$tmp/out.h" "$source" > "$tmp/log" || { cat "$tmp/log"; exit 1; }
    grep -v '^[[:space:]]*//' "$tmp/out.h" | grep -v '#pragma once' | tr -d '\r' >> "$out"
}
echo "// Written by tools/shaders.sh from smaa.glsl." > smaa/smaa_spv.inl
for pass in 0 1 2; do
    compile smaa/smaa_spv.inl smaa_vert_$pass vert smaa/smaa.glsl -DVERTEX -DPASS=$pass
    compile smaa/smaa_spv.inl smaa_frag_$pass frag smaa/smaa.glsl -DFRAGMENT -DPASS=$pass
done
echo "// Written by tools/shaders.sh from brightness.glsl." > brightness/brightness_spv.inl
compile brightness/brightness_spv.inl brightness_comp comp brightness/brightness.glsl
wc -c smaa/smaa_spv.inl brightness/brightness_spv.inl
