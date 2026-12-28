#!/bin/bash
# freeze.sh NAME PLACE RUNS [options]: stays 60 s at a place ("10:27") with a fast display clock and looks for a freeze.
# After a freeze the thread states are in the log, with the memory in out/crash/NAME.RUN.* (see DUMP).
. "$(dirname "$0")/../env.sh"; n=$1; place=$2; runs=$3; shift 3
mkdir -p out/crash; mv="lup@p0.3:1.2,cross@p0.8,square@p1.5,lright@p1.8:0.8,cross@p2.3,ldown@p2.8:0.9,square@p3.2,lleft@p3.8:0.9,cross@p4.2"
for i in $(seq "$runs"); do
  tools/play/run.sh "$n.$i" ${LIMIT:-125} --goal-log --warp "${place%%:*}@title,:${place#*:}@+3,end@+60" --vblank ${HZ:-480} --press "start@8,start@10,$mv" \
    --dump-mem "${DUMP-0x11E0000,0x4000,out/crash/$n.$i.queue.bin}" "$@" > /dev/null
  log=out/$n.$i/log.txt
  echo "$n.$i $(grep -aq 'tempo esgotado' "$log" && echo "FROZEN after $(grep -aE 'dev: [0-9.]+ s [0-9.]+ fps' "$log" | tail -1 | grep -oE '[0-9.]+ s ' | head -1)" || echo "ok $(grep -aE "place ${place%%:*}:" "$log" | grep -oE '[0-9]+ frames, [0-9.]+ fps' | tail -1)")"
done
