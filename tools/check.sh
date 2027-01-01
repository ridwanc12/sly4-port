#!/bin/bash
# check.sh [SEED]: the tests and all accuracy checks side by side, about a minute. Not during a measurement.
. "$(dirname "$0")/env.sh" || exit 1
B=build/rel O=out/check S=${1:-1}
mkdir -p $O; rm -f $O/*.txt
run() { local name=$1; shift; "$@" > "$O/$name.txt" 2>&1; echo "$name: exit $?, $(grep -E 'ok,|different|diferentes|ok$|equal' "$O/$name.txt" | tail -1)"; }
run tests $B/sly4_tests.exe &
run spu_vector $B/sly4_spu_vector.exe 200000 "$S" &
run ppu_vector $B/sly4_ppu_vector.exe &
run ppu_translated $B/sly4_ppu_vector_translated.exe &
run ppu_float $B/sly4_ppu_float.exe &
for k in 1 2 3; do run "spudiff$k" $B/sly4_spudiff.exe --cases 6 --seed "$S" --part $k/3 & done
wait
