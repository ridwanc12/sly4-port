#!/bin/bash
# run.sh NAME SECONDS [extra args] : one hidden run; log in out/NAME/log.txt, pictures in out/NAME/frames
# Its saves are in out/data, or in the folder DATA. The folder data belongs to the player.
. "$(dirname "$0")/../env.sh"; n=$1; s=$2; shift 2
# One game at a time: several together reset the graphics driver and spoil the measurement.
while ! mkdir "$RUN_LOCK" 2>/dev/null; do
  kill -0 "$(cat "$RUN_LOCK/pid" 2>/dev/null)" 2>/dev/null || { sleep 1; kill -0 "$(cat "$RUN_LOCK/pid" 2>/dev/null)" 2>/dev/null || rm -rf "$RUN_LOCK"; }
  sleep 1
done
echo $$ > "$RUN_LOCK/pid"; trap 'rm -rf "$RUN_LOCK"' EXIT
while tasklist //fo csv //nh 2>/dev/null | grep -qiE '^"(Sly4-Release|sly4_[a-z0-9]+|sly4|rpcs3)\.exe'; do sleep 2; done
if [ -n "$RUN_CHECK" ] && ! why=$($RUN_CHECK); then echo "not run: $why" >&2; exit 1; fi
low=; case "$why" in *busy*) low="nice -n 10"; echo "$n: a game is open, so the speed of this run does not count" >&2;; esac
rm -rf out/$n; mkdir -p out/$n/frames
$low build/rel/${EXE:-sly4_play.exe} --game "$SLY4_GAME" --eboot "$SLY4_EBOOT" --firmware work/firmware --data ${DATA:-out/data} --no-window --render --no-audio --freeze-dump out/$n/freeze --seconds $s "$@" > out/$n/log.txt 2>&1 &
pid=$!
# The check goes on during the run, because a game can start after it. RUN_CHECK knows with "running" that this copy is no reason.
for ((i = 1; ; i++)); do
  sleep 1; kill -0 $pid 2>/dev/null || break
  [ -z "$RUN_CHECK" ] || ((i % 10)) || why=$(nice -n 19 $RUN_CHECK running) || { kill -9 $pid; echo "stopped during the run: $why" >&2; wait $pid 2>/dev/null; exit 1; }
done
wait $pid
echo "rc $?"
