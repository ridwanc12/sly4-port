#!/bin/bash
# story.sh NAME [LAST] : the whole story in order with one save, from "New Game" to job LAST (41). After a crash it goes on from the save.
# The save is in out/NAME_data, so a second call with the same NAME goes on too. Logs: out/NAME_1, out/NAME_2, ... Summary: out/NAME.txt
. "$(dirname "$0")/../env.sh"; n=$1; last=${2:-41}; d=out/${n}_data
[ -d $d ] || { mkdir -p $d && cp -r out/data/shaders $d/; }
part=0; while [ -d out/${n}_$((part + 1)) ]; do part=$((part + 1)); done
for ((stuck = 0; stuck < 2;)); do
  part=$((part + 1)); r=out/${n}_$part
  if [ -d $d/hdd0/home/00000001/savedata ]; then press=start@28,start@34,down@40,cross@42,cross@48,cross@54; else press=start@28,start@34,cross@40,circle@50,cross@60; fi
  tools/play/run.sh ${n}_$part ${LIMIT:-25000} --data $d --goal-log --scale 1.5 --press "$press" --goal-walk "0,$last,240,1,1,${PARTS:-0}" --goal-trace $r/goals.txt --dump-mem "0x30000000,0x10000000,${r}_heap.bin" $OPTS > $r.rc 2>&1
  l=$r/log.txt; [ -f $l ] || { cat $r.rc; exit 1; }
  { echo "part $part"; grep -aE "^\[info\] (place|story:|walk: goal|walk: .* (jumps|begins|job))|^\[error\]" $l | grep -av "cutscene stays" | sed 's/^\[info\] //; s/, other programs.*//'; } >> out/$n.txt
  echo "part $part: $(tail -1 $r.rc), $(grep -ac 'walk: goal' $l) goals, $(grep -a 'story:.*done' $l | tail -1 | cut -d' ' -f3-) $(grep -aE 'exception|frozen' $l | head -1 | cut -c1-120)"
  if grep -aq "walk: over" $l; then rm -f ${r}_heap.bin; echo over; exit 0; fi
  now=$(grep -a 'story:.*done' $l | tail -1 | tr -dc 0-9 | tail -c 42); [ "$now" = "$before" ] && stuck=$((stuck + 1)) || stuck=0; before=$now
done
echo "no more progress"; exit 1
