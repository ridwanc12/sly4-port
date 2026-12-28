#!/bin/bash
# restarts.sh NAME JOB COUNT PLACE... : jumps COUNT times to the places in turn (goal numbers, percentages or "restart") while the player moves and
# strikes, each time after a different wait. Finds crashes when a scene starts again. Result: jumps done and the crash, if any. OPTS as in tourplaces.sh.
# MOVES replaces the buttons, WAIT adds seconds to each wait.
. "$(dirname "$0")/../env.sh"; n=$1; j=$2; count=$3; shift 3; places=("$@")
w="$j@11.5"; for ((i = 0; i < count; i++)); do w="$w,:${places[i % ${#places[@]}]}@+$((${WAIT:-0} + i % 5 / 2)).$((i * 37 % 10))"; done
tools/play/run.sh "$n" $((60 + count * 8)) --goal-log --warp "$w,end@+1" ${OPTS---scale 1.5} \
  --press "start@8,start@10,${MOVES-lup@p0.1:0.6,cross@p0.2,square@p0.5,square@p0.9,lright@p1:0.6,cross@p1.3,square@p1.6,circle@p1.9,square@p2.2}" > /dev/null || exit 1
echo "$n ${EXE:-sly4_play.exe}: $(grep -acE 's (teleport to goal|restart)' "out/$n/log.txt") of $count jumps, $(grep -aoE 'exceção 0x[0-9A-F]+.*' "out/$n/log.txt" | head -1 || true)"
