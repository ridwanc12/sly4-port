# motion.py NAME SPEED... : compares the records out/motion_NAME_SPEED.csv of --motion-log. The first speed is the reference.
# One place: each jump and walk. Several places: one row for each place. Times are in seconds of real time, distances in metres.
import math
import statistics
import sys

AIR, UP = 2, 3  # physics state, column of the height
WINDOW = 0.25   # seconds over which a speed is measured


def load(path):
    places = {}
    for line in open(path):
        v = line.strip().split(',')
        if len(v) in (8, 14):
            places.setdefault(v[0], []).append((float(v[1]), float(v[2]), *map(float, v[3:6]), int(v[6]), v[7], *map(float, v[8:])))
    return places


def flat(a, b):
    return math.hypot(a[2] - b[2], a[4] - b[4])


def jumps(rows):
    """Each time in the air: start, seconds, height and distance."""
    out, first = [], None
    for k in range(1, len(rows)):
        if rows[k][5] == AIR and rows[k - 1][5] != AIR:
            first = k - 1
        elif rows[k][5] != AIR and rows[k - 1][5] == AIR and first is not None:
            a, b = rows[first], rows[k]
            out.append((a[0], b[0] - a[0], max(r[UP] for r in rows[first:k + 1]) - a[UP], flat(a, b)))
            first = None
    return out


def speeds(rows):
    out, j = [], 0
    for r in rows:
        while r[0] - rows[j][0] > WINDOW:
            j += 1
        out.append(flat(rows[j], r) / max(r[0] - rows[j][0], 0.1))
    return out


def walks(rows):
    """Each time the player moves: start, seconds, distance and top speed."""
    out, k, speed = [], 0, speeds(rows)
    while k < len(rows):
        e = k
        while e < len(rows) and speed[e] > 0.5:
            e += 1
        if e > k and rows[e - 1][0] - rows[k][0] > 0.4:
            out.append((rows[k][0], rows[e - 1][0] - rows[k][0], flat(rows[max(k - 1, 0)], rows[e - 1]), max(speed[k:e])))
        k = max(e, k + 1)
    return out


def clock(rows):
    return sum(r[1] for r in rows[1:]) / max(rows[-1][0] - rows[0][0], 1e-3)


def one_place(records):
    for hz, rows in records.items():
        print(f'{hz:>4}: {len(rows) / (rows[-1][0] - rows[0][0]):6.1f} frames a second, game clock {clock(rows):.4f} x real time, '
              f'at the end {rows[-1][2]:.0f}/{rows[-1][3]:.0f}/{rows[-1][4]:.0f}')
    for title, find, names in (('jumps', jumps, ('start', 'seconds', 'height', 'distance')), ('walks', walks, ('start', 'seconds', 'distance', 'top speed'))):
        found = {hz: find(rows) for hz, rows in records.items()}
        print(f'{title}: ' + ', '.join(f'{len(v)} at {hz}' for hz, v in found.items()))
        for k in range(max(len(v) for v in found.values())):
            for i, what in enumerate(names):
                print(f'  {k + 1} {what:10}' + ' '.join(f'{found[hz][k][i]:9.3f}' if k < len(found[hz]) else '        -' for hz in found))


def many_places(records):
    first, *others = records
    print('place         ' + ''.join(f'| {hz:>4}: clock  path  top  air  high  ' for hz in records) + '| furthest apart from ' + first)
    for place, reference in records[first].items():
        line = f'{place:13} '
        for hz in records:
            rows = records[hz].get(place)
            if not rows:
                line += '| -' + ' ' * 34
                continue
            path = sum(flat(a, b) for a, b in zip(rows, rows[1:]) if flat(a, b) < 3)
            up = jumps(rows)
            high = statistics.median(j[2] for j in up) if up else 0
            line += f'| {clock(rows):11.3f} {path:5.1f} {max(speeds(rows)):4.1f} {sum(j[1] for j in up):4.1f} {high:5.2f}  '
        for hz in others:
            rows, j, far = records[hz].get(place, []), 0, 0
            for r in rows:
                while j + 1 < len(reference) and reference[j + 1][0] <= r[0]:
                    j += 1
                far = max(far, math.dist(reference[j][2:5], r[2:5]))
            line += f'| {far:5.1f} '
        print(line)


records = {hz: load(f'out/motion_{sys.argv[1]}_{hz}.csv') for hz in sys.argv[2:]}
if max(len(v) for v in records.values()) == 1:
    one_place({hz: next(iter(v.values())) for hz, v in records.items()})
else:
    many_places(records)
