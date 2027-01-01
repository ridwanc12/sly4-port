# motion.py NAME HZ... : compares the records of motion.sh. The first speed is the reference.
# Times are in seconds of real time, distances in metres.
import math
import sys

AIR = 2


def load(path):
    rows = []
    for line in open(path):
        v = line.strip().split(',')
        if len(v) == 7:
            rows.append((float(v[0]), float(v[1]), *map(float, v[2:5]), int(v[5]), v[6]))
    return rows


def jumps(rows):
    """Each time in the air: start, length in seconds, height and distance."""
    out, first = [], None
    for k in range(1, len(rows)):
        if rows[k][5] == AIR and rows[k - 1][5] != AIR:
            first = k - 1
        elif rows[k][5] != AIR and rows[k - 1][5] == AIR and first is not None:
            a, b = rows[first], rows[k]
            top = max(r[UP] for r in rows[first:k + 1])
            out.append((a[0], b[0] - a[0], top - a[UP], flat(a, b)))
            first = None
    return out


def flat(a, b):
    return math.dist([a[i] for i in (2, 3, 4) if i != UP], [b[i] for i in (2, 3, 4) if i != UP])


def moves(rows):
    """Each walk on the ground: start, length, distance and the highest speed over 0.25 s."""
    out, k = [], 0
    step = 0.25
    speeds = []
    j = 0
    for i, r in enumerate(rows):
        while r[0] - rows[j][0] > step:
            j += 1
        speeds.append(flat(rows[j], r) / max(r[0] - rows[j][0], 0.1))
    moving = [s > 0.5 for s in speeds]
    while k < len(rows):
        if moving[k]:
            e = k
            while e + 1 < len(rows) and moving[e + 1]:
                e += 1
            if rows[e][0] - rows[k][0] > 0.4:
                out.append((rows[k][0], rows[e][0] - rows[k][0], flat(rows[max(k - 1, 0)], rows[e]), max(speeds[k:e + 1])))
            k = e + 1
        else:
            k += 1
    return out


UP = 3
name, rates = sys.argv[1], sys.argv[2:]
records = {hz: load(f'out/motion_{name}_{hz}.csv') for hz in rates}
for hz, rows in records.items():
    real, game = rows[-1][0] - rows[0][0], sum(r[1] for r in rows[1:])
    print(f'{hz:>4} Hz: {len(rows) / real:6.1f} frames a second, game clock {game / real:.4f} x real time, at the end {rows[-1][2]:.0f}/{rows[-1][3]:.0f}/{rows[-1][4]:.0f}')
for title, find, names in (('jumps', jumps, ('start', 'seconds', 'height', 'distance')), ('walks', moves, ('start', 'seconds', 'distance', 'top speed'))):
    found = {hz: find(rows) for hz, rows in records.items()}
    print(f'{title}: ' + ', '.join(f'{len(v)} at {hz}' for hz, v in found.items()))
    for k in range(max(len(v) for v in found.values())):
        for i, what in enumerate(names):
            values = [found[hz][k][i] if k < len(found[hz]) else float('nan') for hz in rates]
            print(f'  {k + 1} {what:10}' + ' '.join(f'{v:9.3f}' for v in values))
