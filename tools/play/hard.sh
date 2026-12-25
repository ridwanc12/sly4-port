#!/bin/bash
# hard.sh NAME JOB:GOAL... : jumps to each goal (numbers of goals.py), 35 s after the job start, then presses buttons for 40 s
cd /d/workplace/_research/recomp/s4port; n=$1; shift
w=""; p="start@41,start@44"; t=47; prev=-1
for i in "$@"; do j=${i%%:*}; g=${i#*:}
  if [ "$j" != "$prev" ]; then w="$w${w:+,}$j@$t"; t=$((t+35)); fi
  w="$w,:$g@$t"; for k in 28 34 40; do p="$p,lup@$((t+k)):1.2,square@$((t+k+2)),cross@$((t+k+3)),circle@$((t+k+4))"; done
  t=$((t+50)); prev=$j
done
tools/play/run.sh $n $t --goal-log --dump-frames out/$n/frames,60,1400 --spu-cache work/spu_cache_$n.bin --press "$p" --warp "$w"
grep -a "dev:" out/$n/log.txt | grep -E "start job|teleport|state [2-9]" | tail -n 40
