#!/bin/bash
# episode.sh NAME JOB... : frame times of several jobs in one run: the start of each and the places in PLACES, 5 s each.
# The player runs, jumps and strikes. Result: out/NAME.txt. OPTS has more options, without it the picture is 1920x1080.
. "$(dirname "$0")/../env.sh"; n=$1; shift; w=; c=1
for j in "$@"; do
  [ -z "$w" ] && w="$j@title" || w="$w,$j@+5"
  for p in ${PLACES-35 75}; do w="$w,:$p%@+5"; c=$((c + 1)); done
done
tools/play/run.sh "$n" $((60 + ($# + c) * 25)) --goal-log --warp "$w,end@+5" --spu-cache "work/spu_cache_$n.bin" \
  --press "start@8,start@10,lup@p0.3:1.2,cross@p0.8,square@p1.5,lright@p1.8:0.8,cross@p2.3,ldown@p2.8:0.9,square@p3.2,lleft@p3.8:0.9,cross@p4.2" ${OPTS---scale 1.5} > /dev/null || exit 1
grep -aE "place |FIFO em|exce|Potential|fix:|edges smoothed" "out/$n/log.txt" | sort -u | sort -V | sed "s/^\[info\] //; s/, [0-9]* pictures//" | tee "out/$n.txt"
