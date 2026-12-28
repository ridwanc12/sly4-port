#!/bin/bash
# bench.sh NAME JOB[:h_HASH] [RUNS] [run.sh options]: frame times of 12 s of play, 6 s after the load, player at rest.
# Prints one line per run and the median run. Nothing else may use the processor meanwhile.
. "$(dirname "$0")/../env.sh"; n=$1; job=$2; runs=${3:-3}; shift; shift; shift
for i in $(seq $runs); do
  tools/play/run.sh $n.$i 75 --goal-log --press "start@8,start@10" --warp "$job@title" --bench 6,12 "$@" > /dev/null
  grep -aE "bench: [0-9]+ frames" out/$n.$i/log.txt | sed "s/^\[info\] bench: /$n.$i /" || echo "$n.$i no result"
done | tee out/$n.bench
[ $runs -gt 1 ] && sort -t, -k2 -g out/$n.bench | awk '{l[NR]=$0} END{print "median run: " l[int((NR+1)/2)]}'
