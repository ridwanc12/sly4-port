#!/bin/bash
# tour.sh NAME STEP JOB... : one run that visits the given jobs, STEP seconds each
cd /d/workplace/_research/recomp/s4port; n=$1; step=$2; shift 2
w=""; t=47; for j in "$@"; do w="$w${w:+,}$j@$t"; t=$((t+step)); done
tools/play/run.sh $n $t --goal-log --dump-frames out/$n/frames,150,1400 --spu-cache work/spu_cache_$n.bin --press "start@41,start@44" --warp "$w"
grep -a "dev:" out/$n/log.txt | grep -E "start job|state [45]" | head -200
