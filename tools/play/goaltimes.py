# goaltimes.py REFERENCE OTHER [LIMIT] : compares two records of --goal-trace for the same job (walk.sh), for example at 60 and at 120 fps.
# Lists scenes, goals and timers whose time differs by more than LIMIT seconds (0.25). All times are in seconds of the game clock.
import re
import sys


def read(path):
    time, scene, goal = 0.0, None, '-'
    scenes, goals, begun, timers = {}, {}, {}, {}
    for line in open(path, encoding='utf8', errors='replace'):
        w = line.split()
        if len(w) < 3:
            continue
        kind = w[1]
        if kind == 'T':
            time = float(w[2])
        elif kind == 'Q':
            if w[2] != '0' and scene is None:
                scene = time
            elif w[2] == '0' and scene is not None:
                scenes.setdefault(goal, []).append(time - scene)
                scene = None
        elif kind in 'sS' and '.' not in w[2] and len(w) > 4:
            if w[4] == '4' and w[2] not in begun:
                goal, begun[w[2]] = w[2], time
            elif w[4] in '56' and w[2] in begun:
                goals.setdefault(w[2], []).append((time - begun.pop(w[2]), w[4]))
        elif kind == 'V' and len(w) > 3:
            timers.setdefault(w[2], []).append((time, float(w[3])))
    return scenes, goals, timers, time


def slopes(values):
    """Change of a timer for each second, where it runs evenly for at least one second."""
    out, k = [], 0
    while k < len(values) - 1:
        e = k + 1
        up = values[e][1] > values[k][1]
        while e + 1 < len(values) and (values[e + 1][1] > values[e][1]) == up and values[e + 1][0] - values[e][0] < 0.2:
            e += 1
        if values[e][0] - values[k][0] > 1:
            out.append((values[e][1] - values[k][1]) / (values[e][0] - values[k][0]))
        k = e
    return out


a, b = read(sys.argv[1]), read(sys.argv[2])
limit = float(sys.argv[3]) if len(sys.argv) > 3 else 0.25
number = lambda g: (0, int(g)) if re.fullmatch(r'\d+', g) else (-1, 0)
same = compared = 0
for title, x, y, seconds in (('scene at goal', a[0], b[0], lambda v: v), ('goal', a[1], b[1], lambda v: v[0])):
    for key in sorted(x.keys() | y.keys(), key=number):
        p, q = x.get(key, []), y.get(key, [])
        if len(p) != len(q):
            print(f'{title} {key}: {len(p)} and {len(q)} times')
        for u, v in zip(p, q):
            compared += 1
            if abs(seconds(u) - seconds(v)) <= limit and (title != 'goal' or u[1] == v[1]):
                same += 1
            else:
                print(f'{title} {key}: {seconds(u):.2f} s and {seconds(v):.2f} s' + (f', state {u[1]} and {v[1]}' if title == 'goal' and u[1] != v[1] else ''))
for key in sorted(a[2].keys() & b[2].keys()):
    for u, v in zip(slopes(a[2][key]), slopes(b[2][key])):
        compared += 1
        if abs(u - v) <= 0.02 * max(abs(u), 0.05):
            same += 1
        else:
            print(f'timer {key}: {u:.3f} and {v:.3f} for each second')
print(f'{same} of {compared} equal within {limit} s, records of {a[3]:.0f} s and {b[3]:.0f} s')
