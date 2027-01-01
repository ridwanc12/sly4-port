#!/bin/bash
# motion.sh NAME PLACE[,PLACE...] SPEED... : the same key presses at the same places with several speeds, then motion.py compares how the player moves.
# A SPEED is in frames per second, "60b" is a second run at 60 and shows what differs by chance. PRESS has other key presses, at seconds since each place began.
. "$(dirname "$0")/../env.sh"; n=$1; w="${2//,/@+${LENGTH:-26},}"; w="${w/@+${LENGTH:-26}/@title}"; shift 2; [[ $w == *@title* ]] && w="$w@+${LENGTH:-26}" || w="$w@title"
keys=${PRESS:-lup@p0.5:2,cross@p4,cross@p6.5:0.7,cross@p9,cross@p9.35,lright@p12:2,cross@p13,ldown@p16:1.5,square@p19,lleft@p21:1,circle@p23.5}
for hz; do
  tools/play/run.sh "motion_${n}_$hz" ${LIMIT:-110} --goal-log --scale 1.5 --vblank "${hz%b}" --warp "$w,end@+${LENGTH:-26}" --motion-log "out/motion_${n}_$hz.csv" \
    --press "start@8,start@10,$keys" > /dev/null || exit 1
done
python tools/play/motion.py "$n" "$@"
