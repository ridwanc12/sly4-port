# walkreport.py NAME... : one row for each job from the results of walk.sh, then every goal that needs a look
import os, re, sys
rows, bad = {}, []

def completed(path):  # some goals only start a scene: they begin and end within a frame or two
    if not os.path.exists(path): return set()
    lines = (l.split() for l in open(path, encoding='utf8', errors='replace'))
    return {int(w[2]) for w in lines if len(w) > 4 and w[1] in 'Ss' and w[2].isdigit() and w[4] == '5'}

for name in sys.argv[1:]:
    how, seen = {}, {}
    for l in open(f'out/{name}.txt', encoding='utf8', errors='replace'):
        if m := re.match(r'walk: goal (\d+):(\d+) (\w+) after (\d+)', l):
            how[int(m[1]), int(m[2])] = m[3]
        elif m := re.match(r'place (\d+):(\d+): (\d+) frames, ([\d.]+) fps.*?worst ([\d.]+) ms, (\d+) late, (\d+) at 30 fps.*?(\d+) loading.*?([\d.]+) ms worst outside', l):
            j, g, frames, late, film, load, worst = int(m[1]), int(m[2]), int(m[3]), int(m[6]), int(m[7]), int(m[8]), float(m[9])
            s = seen.setdefault((j, g), [0, 0, 0, 0, 0.0])
            for i, v in enumerate((frames, late, film, load)): s[i] += v
            s[4] = max(s[4], worst)
        elif m := re.match(r'job (\d+): rc (\d+), (\d*) goals, (NOT over|over)(.*)', l):
            j = int(m[1]); mine = {g: v for (a, g), v in seen.items() if a == j}
            rows[j] = (int(m[3] or 0), mine, {g for (a, g) in how if a == j} | completed(f'out/{name}_{j}/goals.txt'), m[4], m[2], m[5])
print('job  goals  reached  frames  play%  late  late/1000  worst  end')
total = [0] * 4
for j, (n, mine, how, end, rc, why) in sorted(rows.items()):
    frames, late, film = (sum(v[i] for v in mine.values()) for i in range(3))
    worst = max((v[4] for v in mine.values()), default=0)
    print(f'{j:3} {n:6} {len(mine.keys() | how):8} {frames:7} {100 * (frames - film) / max(frames, 1):6.0f} {late:5} {1000 * late / max(frames, 1):10.1f} {worst:6.0f}  {end}{" rc " + rc if rc != "0" else ""}{why[:70]}')
    for i, v in enumerate((n, len(mine.keys() | how), frames, late)): total[i] += v
    missing = [g for g in range(n) if g not in mine and g not in how]
    if missing: bad.append(f'{j}: never active: {" ".join(map(str, missing))}')
    bad += [f'{j}:{g}  {v[1]} late of {v[0]}, worst {v[4]:.0f} ms' for g, v in sorted(mine.items()) if v[1] > max(1, v[0] * 0.01) or v[4] > 60]
print(f'all  goals {total[0]}, reached {total[1]}, frames {total[2]}, late {total[3]}')
print('\n'.join(bad))
