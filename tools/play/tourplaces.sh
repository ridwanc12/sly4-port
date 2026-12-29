#!/bin/bash
# tourplaces.sh NAME JOB... : frame times in each job, one run for each: its start, then 20, 45, 70 and 95 % of its goals, 5 s each.
# The player runs, jumps and strikes. New SPU blocks go to work/spu_cache_NAME_JOB.bin (merge_cache.py). Results: out/NAME.txt,
# hard gaps in the sound: out/NAME.sound.txt (out/NAME_JOB.wav stays only if there are any). OPTS has more options for the program,
# without it the picture is 1920x1080.
. "$(dirname "$0")/../env.sh"; n=$1; shift
for j in "$@"; do
  tools/play/run.sh ${n}_$j 200 --goal-log --warp "$j@title,:20%@+5,:45%@+5,:70%@+5,:95%@+5,end@+5" --spu-cache work/spu_cache_${n}_$j.bin --dump-audio out/${n}_$j.wav \
    --press "start@8,start@10,lup@p0.3:1.2,cross@p0.8,square@p1.5,lright@p1.8:0.8,cross@p2.3,ldown@p2.8:0.9,square@p3.2,lleft@p3.8:0.9,cross@p4.2" ${OPTS---scale 1.5} > /dev/null || exit 1
  { echo "== job $j $(grep -aoE "[0-9]+ new interpreted blocks" out/${n}_$j/log.txt | tail -1)"
    grep -aE "place |FIFO at|exce|Potential" out/${n}_$j/log.txt | sort -u | sort -V | sed "s/^\[info\] //; s/, [0-9]* pictures//"; } | tee -a out/$n.txt
  gaps=$(python tools/play/soundgaps.py out/${n}_$j.wav); echo "== job $j $gaps" >> out/$n.sound.txt
  case $gaps in *" 0 hard gaps"*) rm out/${n}_$j.wav;; esac
done
