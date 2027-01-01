#!/bin/bash
# picspeed.sh NAME PLACE[,PLACE...] SPEED... : the same key presses at the same places with several speeds and a picture each EVERY (1) seconds of game time, then picspeed.py.
# A SPEED is in frames per second, "60b" is a second run at 60 and shows what differs by chance. PRESS has the key presses, at seconds since each place began.
. "$(dirname "$0")/../env.sh"; n=$1; w="${2//,/@+${LENGTH:-20},}@+${LENGTH:-20}"; w="${w/@+${LENGTH:-20}/@title}"; shift 2
for hz; do
  rm -rf "out/pic_${n}_$hz"; mkdir -p "out/pic_${n}_$hz"
  tools/play/run.sh "pic_run_${n}_$hz" ${LIMIT:-110} --goal-log --vblank "${hz%b}" --warp "$w,end@+${LENGTH:-20}" --dump-frames "out/pic_${n}_$hz,s${EVERY:-1}" \
    --press "start@8,start@10${PRESS:+,$PRESS}" > /dev/null || exit 1
done
python tools/play/picspeed.py "$n" "$@"
