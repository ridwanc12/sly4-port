#!/bin/bash
# minigames.sh NAME JOB... : 18 s of play in each entry of the job list after the story (42 to 67), all in one run. The player starts the game
# from the table of scores, moves and shoots. Pictures, one each 5 s: out/pic_NAME. A saved picture makes its frame late, so PICS= gives the speed.
. "$(dirname "$0")/../env.sh"; n=$1; shift; w=; p=
for j in "$@"; do [ -z "$w" ] && w="$j@title" || w="$w,$j@+18"; done
for ((t = 3; t < 18; t += 2)); do p="$p,lup@p$t:0.7,lright@p$t.6:0.7,ldown@p$((t + 1)).2:0.4,lleft@p$((t + 1)).5:0.4,rup@p$t:0.8,rright@p$t.6:0.6,rleft@p$((t + 1)).2:0.7,cross@p$t.4,r1@p$((t + 1)):0.4,square@p$((t + 1)).6"; done
[ -n "${PICS-1}" ] && { rm -rf "out/pic_$n"; mkdir -p "out/pic_$n"; OPTS="${OPTS---scale 1.5} --dump-frames out/pic_$n,300"; }
tools/play/run.sh "$n" $((40 + $# * 30)) --goal-log --warp "$w,end@+18" --press "start@8,start@10,cross@p0.5,cross@p1.5$p" ${OPTS---scale 1.5} > /dev/null || exit 1
grep -aE "place |FIFO em|exce|Potential|fix:" "out/$n/log.txt" | sort -u | sort -V | sed "s/^\[info\] //; s/, [0-9]* pictures//"
