# objects.py NAME SPEED... [-v] : compares the records out/objects_NAME_SPEED.csv of --object-log. The first speed is the reference, "60b" is a second
# run at the same speed and shows what differs by chance. An object that moves the same in both runs at 60 but not at the other speed is a suspect.
import bisect
import collections
import math
import sys

NEAR, FAR = 0.3, 0.6  # metres


def load(path):
    places = collections.defaultdict(lambda: collections.defaultdict(list))
    for line in open(path):
        v = line.strip().split(',')
        if len(v) == 7:
            places[v[0]][v[2], v[3]].append((float(v[1]), *map(float, v[4:])))
    return places


def at(track, t):
    k = bisect.bisect(track, (t, math.inf))
    if k == 0:
        return track[0][1:]
    if k == len(track) or track[k][0] - track[k - 1][0] > 0.15:  # it stood still until the next line
        return track[k - 1][1:]
    a, b = track[k - 1], track[k]
    f = (t - a[0]) / (b[0] - a[0])
    return tuple(p + (q - p) * f for p, q in zip(a[1:], b[1:]))


def length(track, end):
    steps = [math.dist(a[1:], b[1:]) for a, b in zip(track, track[1:]) if b[0] <= end]
    return sum(s for s in steps if s < 5)  # more is a jump to another place


def apart(a, b, end):
    return max((math.dist(at(a, t / 10), at(b, t / 10)) for t in range(int(max(a[0][0], b[0][0]) * 10) + 1, int(end * 10))), default=0)


def matches(reference, other):
    """The same object in another run: the same name, and the nearest start when several have it."""
    named = collections.defaultdict(list)
    for (address, name), track in other.items():
        named[name].append(track)
    out = {}
    for key, track in sorted(reference.items(), key=lambda kv: kv[1][0][0]):
        free = named[key[1]]
        if free:
            best = min(range(len(free)), key=lambda i: abs(free[i][0][0] - track[0][0]) * 5 + math.dist(free[i][0][1:], track[0][1:]))
            out[key] = free.pop(best)
    return out


def main():
    verbose = '-v' in sys.argv
    name, *speeds = [a for a in sys.argv[1:] if a != '-v']
    runs = {hz: load(f'out/objects_{name}_{hz}.csv') for hz in speeds}
    first, *others = speeds
    print(f'place      moving | like {first}, path in parts of {first}: ' + ' | '.join(f'{hz:>12}' for hz in others) + ' | suspects')
    for place, objects in runs[first].items():
        end = min(max((t[-1][0] for t in runs[hz][place].values()), default=0) for hz in speeds)
        moving = {k: t for k, t in objects.items() if length(t, end) > 0.5}
        found = {hz: matches(objects, runs[hz][place]) for hz in others}
        far = {hz: {k: apart(t, found[hz][k], end) for k, t in moving.items() if k in found[hz]} for hz in others}
        line = f'{place:10} {len(moving):6} |' + ' ' * 32
        for hz in others:
            same = sum(d < NEAR for d in far[hz].values())
            path = sum(length(found[hz][k], end) for k in far[hz]) / max(sum(length(moving[k], end) for k in far[hz]), 1e-3)
            line += f'| {same:4} {path:6.3f}  '
        suspects = []
        if '60b' in others:
            for hz in others:
                if hz != '60b':
                    suspects += [(d, k[1], hz, length(moving[k], end), length(found[hz][k], end)) for k, d in far[hz].items() if d > FAR and far['60b'].get(k, 9) < NEAR]
        print(line + f"| {len(suspects) if '60b' in others else 'needs 60b'}")
        for d, k, hz, a, b in sorted(suspects, reverse=True)[:None if verbose else 4]:
            print(f'             {k} at {hz}: up to {d:.2f} m apart, path {a:.1f} m and {b:.1f} m')


main()
