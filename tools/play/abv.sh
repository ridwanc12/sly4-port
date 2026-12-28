#!/bin/bash
# abv.sh PLACE NAME=EXE[;options]... : speed limit of each variant at a place ("9@title,:2@25"), fast display clock
. "$(dirname "$0")/../env.sh"; w=$1; shift
for v in "$@"; do n=${v%%=*}; r=${v#*=}; e=${r%%;*}; o=""; [ "$r" != "$e" ] && o=${r#*;}
  EXE=$e tools/play/run.sh ab_$n 70 --warp "$w" --vblank 480 --bench 5,8 $o > /dev/null
  echo "$n $(grep -a 'bench: [0-9]* frames' out/ab_$n/log.txt | sed 's/.*bench: //')"
done
