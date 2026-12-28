#!/bin/bash
# build.sh [conf] : builds the program and its checks, prints errors only, then copies it to sly4_play.exe for the test scripts.
# LIGHT=1: 3 jobs at the lowest priority, for when a game runs on the PC.
. "$(dirname "$0")/env.sh" || exit 1
mkdir -p out
[ "$1" = conf ] || [ ! -f build/rel/build.ninja ] && cmake -S . -B build/rel -G Ninja -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/llvm-mingw.cmake" -DCMAKE_BUILD_TYPE=Release 2>&1 | tail -2
${LIGHT:+nice -n 19} ninja -C build/rel -j $([ -n "$LIGHT" ] && echo 3 || echo 9) > out/build.txt 2>&1; rc=$?
grep -E "error:|FAILED|undefined" out/build.txt | cut -c1-240 | head -30; tail -1 out/build.txt | cut -c1-200
[ $rc = 0 ] && cp build/rel/sly4.exe build/rel/sly4_play.exe
exit $rc
