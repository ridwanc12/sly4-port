#!/bin/bash
# restarts.sh NAME JOB COUNT PLACE... : jumps COUNT times to the places in turn (goal numbers, percentages or "restart") while the player moves and
# strikes, each time after a different wait. Finds crashes when a scene starts again. Result: jumps done and the crash, if any. OPTS as in tourplaces.sh.
# MOVES replaces the buttons, WAIT adds seconds to each wait. After "restart" the next jump comes at once, before the player strikes.
# The place "job" starts the job again: strikes can end the job at its last goal, and then a jump finds no goal and does not count.
# Job 14 with "14 19 9" crashed at jump 4 until runtime/kernel/game_fixes.cpp.
. "$(dirname "$0")/../env.sh"; n=$1; j=$2; count=$3; shift 3; places=("$@")
w="$j@title"; before=
for ((i = 0; i < count; i++)); do
  p=${places[i % ${#places[@]}]}; t=$((${WAIT:-0} + i % 5 / 2)).$((i * 37 % 10)); [ "$before" = restart ] && t=0
  if [ "$p" = job ]; then w="$w,$j@+$t"; else w="$w,:$p@+$t"; fi; before=$p
done
tools/play/run.sh "$n" $((60 + count * 8)) --goal-log --warp "$w,end@+1" ${OPTS---scale 1.5} \
  --press "start@8,start@10,${MOVES-lup@p0.1:0.6,cross@p0.2,square@p0.5,square@p0.9,lright@p1:0.6,cross@p1.3,square@p1.6,circle@p1.9,square@p2.2}" > /dev/null || exit 1
echo "$n ${EXE:-sly4_play.exe}: $(grep -acE 's (teleport to goal.*: called|restart|start job)' "out/$n/log.txt") of $((count + 1)) starts and jumps, $(grep -ac 'fix: ' "out/$n/log.txt" || true) fixes, $(grep -aoE 'exception 0x[0-9A-F]+.*' "out/$n/log.txt" | head -1 || true)"
