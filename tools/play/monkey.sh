#!/bin/bash
# monkey.sh NAME SEED SECONDS PLACE... : random play in each place ("14:hub", "14:hideout", "14", and ":5" for a goal of the job before it), the same buttons for the same SEED.
# MENU=1 also opens the menus of the game. Use at most 400 SECONDS, the list of buttons has to fit into one command. Pictures, one each 10 s: out/pic_NAME
. "$(dirname "$0")/../env.sh"; n=$1; s=$2; t=$3; shift 3; w=
for j; do [ -z "$w" ] && w="$j@title" || w="$w,$j@+$t"; done
p=$(python - "$s" "$t" "${MENU:-0}" <<'PY'
import random, sys
seed, seconds, menu = int(sys.argv[1]), float(sys.argv[2]), sys.argv[3] == '1'
r, out = random.Random(seed), []
def press(button, at, held=0):
    if at + held < seconds: out.append('%s@p%.1f' % (button, at) + (':%.1f' % held if held else ''))
press('ldown', 0.5, 5)  # away from the door of the hideout, where free worlds start
t = 6
while t < seconds:  # walks somewhere for a while and does something on the way
    held = r.uniform(0.6, 3)
    press(r.choices(['lup', 'lleft', 'lright', 'ldown'], [5, 3, 3, 2])[0], t, held)
    if r.random() < 0.3: press(r.choice(['lleft', 'lright']), t, held / 2)
    if r.random() < 0.3: press(r.choices(['rleft', 'rright', 'rup', 'rdown'], [4, 4, 1, 1])[0], t, r.uniform(0.3, 1.2))
    if r.random() < 0.25: press(r.choice(['r1', 'l1']), t, held)
    a = t
    while a < t + held:
        a += r.uniform(0.25, 1.2)
        press(r.choices(['cross', 'square', 'circle', 'triangle', 'r2', 'l2', 'l3', 'r3', 'up', 'down', 'left', 'right'], [30, 20, 10, 5, 4, 4, 2, 2, 1, 1, 1, 1])[0], a)
    if menu and r.random() < 0.06:
        press(r.choice(['start', 'select']), t + held)
        for k in range(r.randint(2, 7)): press(r.choice(['down', 'up', 'left', 'right', 'cross', 'circle', 'l1', 'r1']), t + held + 0.8 + k * 0.5)
        for k in range(3): press('circle', t + held + 5 + k * 0.6)
        held += 7
    t += held
print(','.join(out))
PY
)
rm -rf "out/pic_$n"; mkdir -p "out/pic_$n"
tools/play/run.sh "$n" $((60 + $# * (t + 45))) --goal-log --warp "$w,end@+$t" --press "start@8,start@10,$p" --dump-frames "out/pic_$n,${EVERY:-600}" ${OPTS---scale 1.5} > /dev/null; rc=$?
l=out/$n/log.txt; echo "$n rc $rc, $(grep -ac 's start ' "$l") starts, $(grep -ac 'teleport to goal .* called' "$l") goals"
grep -aE "place |FIFO at|exception|invalid access|frozen|fix:|Potential" "$l" | sort | uniq -c | sort -k3 -V | sed "s/\[info\] //; s/, [0-9]* pictures//" | cut -c1-230 | head -40
