#!/bin/bash
# motion.sh NAME PLACE HZ... : the same key presses at one place with several speed limits. motion.py compares how the player moves.
# PRESS has other key presses, at seconds since the place began. Records: out/motion_NAME_HZ.csv
. "$(dirname "$0")/../env.sh"; n=$1; place=$2; shift 2
keys=${PRESS:-lup@p0.5:2,cross@p4,cross@p6.5:0.7,cross@p9,cross@p9.35,lright@p12:2,cross@p13,ldown@p16:1.5,square@p19,lleft@p21:1,circle@p23.5}
for hz; do
  tools/play/run.sh "motion_${n}_$hz" 110 --goal-log --scale 1.5 --vblank "$hz" --warp "$place@title,end@+${LENGTH:-26}" --motion-log "out/motion_${n}_$hz.csv" \
    --press "start@8,start@10,$keys" > /dev/null || exit 1
done
python tools/play/motion.py "$n" "$@"
