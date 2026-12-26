# bosscmp.py ORIGINAL.csv REWRITE.csv [LIMIT] : compares two boss traces (--boss-trace and SLY4_BOSS_TRACE).
# Prints the states of both side by side with their durations, then ring, sword, grid and damage events.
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
            if k not in ('stage', 'clip', 'rings', 'swords', 'cells', 'flags'):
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


a, b = load(sys.argv[1]), load(sys.argv[2])
limit = int(sys.argv[3]) if len(sys.argv) > 3 else 60
print('ORIGINAL %d rows, %.1f s | REWRITE %d rows, %.1f s' % (len(a), a[-1]['t'], len(b), b[-1]['t']))
for name, rows in (('original', a), ('rewrite', b)):
    r = rows[0]
    print('%-8s first: boss %.2f %.2f %.2f  player %.2f %.2f %.2f  stage %s slot %d traverse %d' % (name, r['bx'], r['by'], r['bz'], r['px'], r['py'], r['pz'], r['stage'], r['slot'], r['traverse']))
sa, sb = states(a), states(b)
side(sa, sb, state_text, limit)
print('-- events')
side(events(a), events(b), lambda e: '%7.2f %s' % e, limit)
same = 0
for x, y in zip(sa, sb):
    if x['key'] != y['key']:
        break
    same += 1
worst = max((abs((x['end'] - x['t']) - (y['end'] - y['t'])) for x, y in list(zip(sa, sb))[:max(0, same - 1)]), default=0)
print('-- same states in order: %d of %d and %d, largest difference in duration %.3f s' % (same, len(sa), len(sb), worst))
