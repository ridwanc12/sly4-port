#!/bin/bash
# places.sh NAME JOB FIRST LAST [run.sh options]: frame times at goals FIRST to LAST of a job, 4 s each, 3 s after the jump.
cd "$(dirname "$0")/../.."; n=$1; job=$2; a=$3; b=$4; shift 4
w="$job@11.5"; t=30
for g in $(seq $a $b) $b; do w="$w,:$g@$t"; t=$((t + 7)); done
tools/play/run.sh $n $((t - 5)) --goal-log --press "start@8,start@10" --warp "$w" "$@" > /dev/null
grep -aE "place |FIFO em|exce" out/$n/log.txt | sed "s/^\[info\] //"
