#!/bin/bash
# visit.sh NAME EXE SECONDS JOB... : all jobs in one run, SECONDS each with a moving player. Known crashes: job 13 after 8 to 12, job 31 after 24 to 30.
. "$(dirname "$0")/../env.sh"; n=$1; e=$2; t=$3; shift 3; w=; for j; do [ -z "$w" ] && w="$j@title" || w="$w,$j@+$t"; done
EXE=$e tools/play/run.sh $n $((60 + $# * 22)) --goal-log --warp "$w,end@+$t" --scale 1.5 $OPTS --press "start@8,start@10,lup@p0.3:1.2,cross@p0.8,square@p1.5,lright@p1.8:0.8,cross@p2.3,ldown@p2.8:0.9,square@p3.2,lleft@p3.8:0.9,cross@p4.2,square@p5" > /dev/null; rc=$?
echo "$n rc $rc: $(grep -acE 's start job' out/$n/log.txt) starts, $(grep -acE 'place [0-9]+ ' out/$n/log.txt) places"; grep -aE "exce|acesso inv|FIFO em|frozen|fix:|inválid" out/$n/log.txt | sort | uniq -c | head -8 | cut -c1-200
