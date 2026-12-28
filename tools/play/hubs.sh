#!/bin/bash
# hubs.sh NAME PLACE... : 20 s in the free world ("14:hub") or the hideout ("14:hideout") of the episode of a job. The player walks, jumps and strikes.
# Pictures, one each 5 s: out/pic_NAME. A saved picture makes its frame late, so PICS= gives the speed.
. "$(dirname "$0")/../env.sh"; n=$1; shift; w=; p=
for j in "$@"; do [ -z "$w" ] && w="$j@title" || w="$w,$j@+20"; done
for ((t = 0; t < 20; t += 5)); do p="$p,lup@p$t.2:2.6,cross@p$((t + 1)),cross@p$((t + 2)),lright@p$((t + 2)).2:0.9,square@p$((t + 3)),ldown@p$((t + 3)).2:0.8,lleft@p$((t + 4)):0.7,cross@p$((t + 4)).3"; done
[ -n "${PICS-1}" ] && { rm -rf "out/pic_$n"; mkdir -p "out/pic_$n"; OPTS="${OPTS---scale 1.5} --dump-frames out/pic_$n,300"; }
tools/play/run.sh "$n" $((60 + $# * 45)) --goal-log --warp "$w,end@+20" --press "start@8,start@10$p" ${OPTS---scale 1.5} > /dev/null || exit 1
grep -aE "place |FIFO em|exce|Potential|fix:" "out/$n/log.txt" | sort -u | sort -V | sed "s/^\[info\] //; s/, [0-9]* pictures//"
