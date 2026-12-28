#!/bin/bash
# pics.sh TAG EXE JOB... : pictures at five places of each job with the player at rest. OPTS has more options, for example OPTS="--scale 1.5"
. "$(dirname "$0")/../env.sh"; t=$1; e=$2; shift 2
for j in "$@"; do
  rm -rf out/pic_${t}_$j; mkdir -p out/pic_${t}_$j
  EXE=$e tools/play/run.sh pr_${t}_$j 90 --goal-log --press "start@8,start@10" --warp "$j@title,:20%@+5,:45%@+5,:70%@+5,:95%@+5,end@+5" --dump-frames out/pic_${t}_$j,30 $OPTS > /dev/null || exit 1
  echo "$t $j $(ls out/pic_${t}_$j | wc -l) pictures, $(grep -a 'place ' out/pr_${t}_$j/log.txt | wc -l) places"
done
