# allocs.py PROGRAM.exe FOLDER A B [ROWS]: what the program holds more in minute B than in minute A, by the code that asked for it.
# The folder comes from a run of sly4_alloc.exe with SLY4_ALLOC_OUT=FOLDER (tests/alloctrace).
import bisect, subprocess, sys

exe, folder, a, b = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
rows = int(sys.argv[5]) if len(sys.argv) > 5 else 15


def load(minute):
    sites, heaps, head = {}, {}, {}
    for line in open(f'{folder}/{minute:04d}.txt'):
        w = line.split()
        if w[0] == 'site': sites[tuple(w[4:])] = (int(w[1]), int(w[2]), int(w[3]))
        elif w[0] == 'heap': heaps[w[1]] = (int(w[3]), int(w[5]))
        else: head[w[0]] = int(w[1])
    return head, heaps, sites


symbols = []
base = 0
for line in subprocess.run(['llvm-nm', '-C', '--defined-only', exe], capture_output=True, text=True, errors='replace').stdout.splitlines():
    w = line.split(' ', 2)
    if len(w) == 3 and w[0]: symbols.append((int(w[0], 16), w[2]))
symbols.sort()
starts = [s[0] for s in symbols]
base = next((s[0] for s in symbols if s[1] == '__ImageBase'), 0x140000000)


def name(rva):
    i = bisect.bisect_right(starts, base + int(rva, 16)) - 1
    return symbols[i][1] if i >= 0 and base + int(rva, 16) - starts[i] < 1 << 20 else '?'


(h0, p0, s0), (h1, p1, s1) = load(a), load(b)
mb = lambda x: f'{x / 2**20:+.2f} MB'
print('private', mb(h1['private'] - h0['private']), 'of', h1['private'] >> 20, '| our C++ code', mb(h1['ours'] - h0['ours']), 'of', h1['ours'] >> 20)
for k in p1:
    used, committed = (y - x for x, y in zip(p0.get(k, (0, 0)), p1[k]))
    if abs(used) + abs(committed) > 1 << 18: print('heap', k, 'used', mb(used), 'committed', mb(committed))
change = sorted(((v[0] - s0.get(k, (0, 0, 0))[0], v[1] - s0.get(k, (0, 0, 0))[1], v[2] - s0.get(k, (0, 0, 0))[2], k) for k, v in s1.items()), key=lambda x: -x[0])
print('all that grew', mb(sum(c[0] for c in change if c[0] > 0)), ', all that shrank', mb(sum(c[0] for c in change if c[0] < 0)))
for size, blocks, requests, frames in change[:rows]:
    if size <= 0: break
    names = [n[:70] for n in map(name, frames) if not n.startswith(('std::', 'operator new', 'void std::', 'auto std::'))]
    print(f'{size / 1024:9.0f} KB {blocks:+7d} blocks, {requests} requests: ' + ' < '.join(names[:4]))
