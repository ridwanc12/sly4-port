#!/bin/bash
# walk.sh NAME JOB... : all goals of each job in order, scenes play to their end, each goal is completed after STAY (240) frames of play
# One run for each job. Results: out/NAME.txt, logs in out/NAME_JOB
. "$(dirname "$0")/../env.sh"; n=$1; shift; : > out/$n.txt
for j; do
  bash tools/play/run.sh ${n}_$j ${LIMIT:-1500} --goal-log --scale 1.5 --goal-walk "$j,$j,${STAY:-240},1,0,${PARTS:-0}" --goal-trace out/${n}_$j/goals.txt $OPTS > out/${n}_$j.rc 2>&1
  l=out/${n}_$j/log.txt
  { grep -aE "^\[info\] (place|walk: goal|walk: .* (jumps|begins))" $l | sed 's/^\[info\] //; s/, other programs.*//'
    echo "job $j: $(tail -1 out/${n}_$j.rc), $(grep -a 'dev: .* goal 0/' $l | head -1 | grep -oE '/[0-9]+' | tr -d /) goals, $(grep -aq 'walk: over' $l && echo over || echo "NOT over")$(grep -aE 'invalid access|exception|frozen' $l | head -1 | cut -c1-120 | sed 's/^/, /')"; } >> out/$n.txt
done
