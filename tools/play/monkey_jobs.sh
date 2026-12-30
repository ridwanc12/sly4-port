#!/bin/bash
# monkey_jobs.sh NAME SEED SECONDS STEP JOB... : random play in every STEP-th goal of each job, one run for each job. Results: out/NAME.txt, logs in out/NAME_JOB
# GOALS=FILE has the number of goals of each job as JSON. COVER=1 records the functions that ran (needs a build with SLY4_GEN_COVER).
. "$(dirname "$0")/../env.sh"; n=$1; s=$2; t=$3; step=$4; shift 4; : >> "out/$n.txt"
for j; do
  g=$(python -c "import json,sys; print(json.load(open(sys.argv[1])).get(sys.argv[2], 1))" "${GOALS:-out/goals_per_job.json}" "$j")
  p="$j $(for ((i = step; i < g; i += step)); do echo -n ":$i "; done)"
  c=; [ -z "$COVER" ] || c="--cover out/${n}_$j.cover"
  OPTS="--scale 1.5 $c" tools/play/monkey.sh "${n}_$j" $((s + j)) "$t" $p >> "out/$n.txt"
done
