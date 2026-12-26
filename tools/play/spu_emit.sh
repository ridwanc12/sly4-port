#!/bin/bash
# spu_emit.sh [NAME...]: adds the new SPU blocks of tourplaces.sh NAME to work/spu_all.bin and generates the SPU code. Build after it.
cd "$(dirname "$0")/../.." || exit 1
in=(); for n in "$@"; do in+=(work/spu_cache_${n}_*.bin); done
python tools/play/merge_cache.py work/spu_all.new work/spu_all.bin "${in[@]}" | tail -1 && mv work/spu_all.new work/spu_all.bin
rm -f generated/spu/spu_*.cpp
elfs=(); for f in work/spu/*.elf; do elfs+=(--elf "$f"); done
build/rel/sly4_recomp.exe spu-emit --cache work/spu_all.bin --search D:/workplace/_research/sly4/EBOOT.elf --search work/firmware/libsre.prx "${elfs[@]}" --out-dir generated/spu 2>&1 | grep -v "work/spu/"
cmake -S . -B build/rel | tail -1
