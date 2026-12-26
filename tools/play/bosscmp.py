# bosscmp.py ORIGINAL.csv REWRITE.csv [LIMIT] [--all] : compares two boss traces (--boss-trace and SLY4_BOSS_TRACE).
# Lines up the start of the second state, because the first one loses some frames while the level loads.
# Prints only the states and events that differ by more than one frame, or all of them with --all.
import sys

NAMES = {0: 'Idle', 1: 'IdleToCombat', 2: 'TowerIdle', 3: 'FireStartup', 4: 'FireIdle', 5: 'Fire', 6: 'LargeRing', 7: 'SmallRing',
         8: 'SweepStart', 9: 'Sweep', 10: 'State10', 11: 'Swipe', 12: 'LawnMower', 13: 'GridStart', 14: 'GridLoop', 15: 'GridEnd',
         16: 'Traverse', 17: 'Paired', 18: 'Stunned', 19: 'Recover', 20: 'Defeated', 21: 'Victory'}


def load(path):
    rows, cols = [], None
    for line in open(path):
        line = line.rstrip('\n')
        if line.startswith('#'):
            cols, rows = line[2:].split(','), []  # a new setup starts again
            continue
        if line.startswith('!'):
            continue
        v = line.split(',')
        if len(v) != len(cols):
            continue
        r = dict(zip(cols, v))
        for k in cols:
            if k not in ('stage', 'clip', 'rings', 'swords', 'cells', 'flags', 'pad'):
                r[k] = float(r[k])
        rows.append(r)
    return rows


def states(rows):
    out = []
    for r in rows:
        key = (int(r['state']), r['clip'])
        if not out or out[-1]['key'] != key or r['pattern'] != out[-1]['pattern']:
            out.append({'key': key, 'pattern': r['pattern'], 't': r['t'] - r['dt'], 'row': r})
        out[-1]['end'] = r['t']
    return out


def events(rows):
    out, prev = [], None
    for r in rows:
        if prev:
            a, b = prev['rings'].split(), r['rings'].split()
            if len(b) > len(a):
                out.append((r['t'], 'ring ' + b[-1][0]))
            if len(b) < len(a):
                out.append((r['t'], 'ring ends'))
            if r['swords'] != prev['swords']:
                out.append((r['t'], 'swords ' + r['swords']))
            if len(r['cells'].split()) != len(prev['cells'].split()):
                c = r['cells'].split()
                out.append((r['t'], 'grid %d %s' % (len(c), c[-1].split(':', 2)[2] if len(c) > len(prev['cells'].split()) else '')))
            if r['phealth'] < prev['phealth'] - 0.01:
                out.append((r['t'], 'player -%.0f' % (prev['phealth'] - r['phealth'])))
            if r['health'] != prev['health']:
                out.append((r['t'], 'boss %.0f' % r['health']))
            if r['hits'] != prev['hits']:
                out.append((r['t'], 'hits %d' % r['hits']))
            if r['cine'] != prev['cine']:
                out.append((r['t'], 'cine %d' % r['cine']))
            if r.get('armour') != prev.get('armour'):
                out.append((r['t'], 'armour %d' % r['armour']))
            if r['flags'] != prev['flags']:
                out.append((r['t'], 'started ' + r['flags']))
        prev = r
    return out


def side(a, b, form, limit):
    for i in range(min(limit, max(len(a), len(b)))):
        print('%-62s | %s' % (form(a[i]) if i < len(a) else '', form(b[i]) if i < len(b) else ''))


def state_text(s):
    r = s['row']
    return '%7.2f %-12s %-8s p%-2d %6.3f  yaw(%5.2f %5.2f)' % (s['t'], NAMES.get(s['key'][0], s['key'][0]), s['key'][1], s['pattern'], s['end'] - s['t'], r['fx'], r['fz'])


FRAME = 0.034
show_all = '--all' in sys.argv
args = [x for x in sys.argv[1:] if x != '--all']
a, b = load(args[0]), load(args[1])
limit = int(args[2]) if len(args) > 2 else 60
for name, rows in (('original', a), ('rewrite', b)):
    r = rows[0]
    print('%-8s %5d rows %5.1f s  boss %.2f %.2f %.2f  player %.2f %.2f %.2f  stage %s slot %d traverse %d' % (name, len(rows), rows[-1]['t'], r['bx'], r['by'], r['bz'], r['px'], r['py'], r['pz'], r['stage'], r['slot'], r['traverse']))
sa, sb = states(a), states(b)
shift = sb[1]['t'] - sa[1]['t'] if len(sa) > 1 and len(sb) > 1 else 0
for x in sb:
    x['t'] -= shift
    x['end'] -= shift
if show_all:
    side(sa, sb, state_text, limit)
end = min(sa[-1]['end'], sb[-1]['end'])
same, worst = 0, 0
for i, (x, y) in enumerate(zip(sa, sb)):
    if x['key'] != y['key']:
        print('state %d differs: %s | %s' % (i, state_text(x), state_text(y)))
        break
    same += 1
    if 0 < i < min(len(sa), len(sb)) - 1:
        d = (y['end'] - y['t']) - (x['end'] - x['t'])
        worst = max(worst, abs(d))
        if abs(d) > FRAME:
            print('state %d lasts %+.3f s in the rewrite: %s' % (i, d, state_text(x)))
ea, eb = [e for e in events(a) if e[0] <= end], [(t - shift, n) for t, n in events(b) if t - shift <= end]
if show_all:
    print('-- events')
    side(ea, eb, lambda e: '%7.2f %s' % e, limit)
left, pairs = list(eb), []
for t, n in ea:
    near = [e for e in left if e[1] == n and abs(e[0] - t) < 0.5]
    best = min(near, key=lambda e: abs(e[0] - t)) if near else None
    if best:
        left.remove(best)
    pairs.append((t, n, best))
for t, n, best in pairs:
    if not best:
        print('only in the original: %7.2f %s' % (t, n))
    elif abs(best[0] - t) > FRAME:
        print('moved by %+.3f s: %7.2f %s' % (best[0] - t, t, n))
for t, n in left:
    print('only in the rewrite:  %7.2f %s' % (t, n))
good = sum(1 for t, n, best in pairs if best and abs(best[0] - t) <= FRAME)
print('-- rewrite starts %.3f s later. States in the same order: %d of %d and %d, largest difference in duration %.3f s. Events within one frame: %d of %d and %d.' % (shift, same, len(sa), len(sb), worst, good, len(ea), len(eb)))
