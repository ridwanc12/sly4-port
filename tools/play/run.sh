#!/bin/bash
# run.sh NAME SECONDS [extra args] : one hidden run; log in out/NAME/log.txt, pictures in out/NAME/frames
cd /d/workplace/_research/recomp/s4port; n=$1; s=$2; shift 2
rm -rf out/$n; mkdir -p out/$n/frames
G="D:/PS3_games/Sly Cooper - Thieves in Time (USA) (En,Fr,Es,Pt)/PS3_GAME"
build/rel/${EXE:-sly4_play.exe} --game "$G" --eboot D:/workplace/_research/sly4/EBOOT.elf --firmware work/firmware --data D:/workplace/_research/recomp/s4port/data --no-window --render --no-audio --seconds $s "$@" > out/$n/log.txt 2>&1
echo "rc $?"
