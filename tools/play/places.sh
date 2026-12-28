#!/bin/bash
# places.sh NAME JOB FIRST LAST [run.sh options]: frame times at goals FIRST to LAST of a job, 4 s each, 3 s after the jump.
# JOB can be "JOB:h_HASH", to start at a goal of another level. MOVE=1: the player runs, jumps and strikes meanwhile.
. "$(dirname "$0")/../env.sh"; n=$1; job=$2; a=$3; b=$4; shift 4
w="$job@title"; t=42; p="start@8,start@10"
for g in $(seq $a $b) $b; do
  w="$w,:$g@$t"
  [ -n "$MOVE" ] && p="$p,lup@$((t + 3)):1.2,cross@$((t + 3)).5,square@$((t + 4)),lright@$((t + 4)).3:0.8,square@$((t + 4)).5,cross@$((t + 5)),ldown@$((t + 5)).2:0.9,square@$((t + 5)).5,circle@$((t + 6)),lleft@$((t + 6)).2:0.7"
  t=$((t + 7))
done
tools/play/run.sh $n $((t - 5)) --goal-log --press "$p" --warp "$w" "$@" > /dev/null
grep -aE "place |FIFO em|exce|Potential" out/$n/log.txt | sort -u | sort -V | sed "s/^\[info\] //"
