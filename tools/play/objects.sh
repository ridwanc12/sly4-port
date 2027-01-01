#!/bin/bash
# objects.sh NAME PLACE[,PLACE...] SPEED... : the same key presses at the same places with several speeds, then objects.py compares how every object moves.
# A SPEED is in frames per second, "60b" is a second run at 60 and shows what differs by chance. PRESS has the key presses, at seconds since each place began.
. "$(dirname "$0")/../env.sh"; n=$1; w="${2//,/@+${LENGTH:-20},}@+${LENGTH:-20}"; w="${w/@+${LENGTH:-20}/@title}"; shift 2
for hz; do
  tools/play/run.sh "objects_${n}_$hz" ${LIMIT:-110} --goal-log --scale 1.5 --vblank "${hz%b}" --warp "$w,end@+${LENGTH:-20}" --object-log "out/objects_${n}_$hz.csv" \
    --press "start@8,start@10${PRESS:+,$PRESS}" > /dev/null || exit 1
done
python tools/play/objects.py "$n" "$@"
