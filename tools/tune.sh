#!/bin/bash
# tune.sh : makes the program about a tenth faster, after the setup. Builds a copy that counts which way the code goes, lets it
# play some places hidden and silent, and builds the program again with these counts in work/play.profdata.
# Run it again after a change of the generated code: old counts do no harm, but they help less.
. "$(dirname "$0")/env.sh" || exit 1
conf() { cmake -S . -B "$1" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/llvm-mingw.cmake" -DCMAKE_BUILD_TYPE=Release -DSLY4_PROFILE="$2" > out/tune.txt 2>&1 || { tail -5 out/tune.txt; exit 1; }; }
mkdir -p out; rm -rf out/counts; mkdir -p out/counts
echo "building the copy that counts"
conf build/count record
ninja -C build/count -j 9 sly4 > out/tune.txt 2>&1 || { grep -E "error|FAILED" out/tune.txt | head; exit 1; }
cp build/count/sly4.exe build/rel/sly4_count.exe
export LLVM_PROFILE_FILE="$(cygpath -m "$PWD")/out/counts/%p.profraw"
keys="start@8,start@10,lup@p0.3:1.2,cross@p0.8,square@p1.5,lright@p1.8:0.8,cross@p2.3,ldown@p2.8:0.9,square@p3.2,lleft@p3.8:0.9,cross@p4.2"
n=0
for place in ${PLACES:-28@title,:5@+5 8@title,:7@+5 20@title 37@title 4@title 46@title}; do
  n=$((n + 1)); echo "playing place $n"
  EXE=sly4_count.exe bash tools/play/run.sh tune 90 --scale 1.5 --vblank 480 --warp "$place" --bench 5,25 --press "$keys" > /dev/null ||
    { rm -f build/rel/sly4_count.exe; echo "a run was stopped, nothing is changed: start tools/tune.sh again later"; exit 1; }
done
rm -f build/rel/sly4_count.exe
"$SLY4_LLVM_MINGW/bin/llvm-profdata" merge -o work/play.profdata out/counts/*.profraw || exit 1
rm -rf out/counts
echo "building the program with the counts"
conf build/rel use
exec tools/build.sh
