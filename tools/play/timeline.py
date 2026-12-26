# timeline.py FILE [summary | slow N | chain N | waits NAME T0 T1 MIN | thread NAME T0 T1]: reads a --timeline file (runtime/core/timeline.h)
import struct, sys, collections
import numpy as np

EV = np.dtype([("t", "<u8"), ("kind", "<u4"), ("a", "<u4"), ("b", "<u8"), ("c", "<u8")])
K = dict(call=1, end=2, wait=3, wake=4, dma=5, line=6, rwait=7, rwake=8, label=9, flip=10, work=11, ridle=12, frame=13, mark=14)

def load(path):
    d = open(path, "rb").read()
    assert d[:8] == b"SLY4TL01"
    hz, = struct.unpack_from("<d", d, 8); n, = struct.unpack_from("<I", d, 16); at = 20
    def s():
        nonlocal at
        k, = struct.unpack_from("<I", d, at); at += 4 + k
        return d[at - k:at].decode("latin1")
    threads = {}
    for i in range(n):
        name = s(); m, = struct.unpack_from("<Q", d, at); at += 8
        ev = np.frombuffer(d, EV, m, at).copy(); at += m * 32
        threads[name if name and name not in threads else f"{name}#{i}"] = ev
    names = {}
    k, = struct.unpack_from("<I", d, at); at += 4
    for _ in range(k):
        key, = struct.unpack_from("<Q", d, at); at += 8
        names[key] = s()
    t0 = min(int(e["t"][0]) for e in threads.values() if len(e))
    ms = {}
    for name, e in threads.items():
        ms[name] = (e["t"].astype(np.int64) - t0) / hz * 1e3
        w = e["kind"] == K["work"]
        e["b"][w] = np.maximum((e["b"][w].astype(np.int64) - t0) / hz * 1e6, 0).astype(np.uint64)  # begin, microseconds
    return threads, ms, names

def frames(threads, ms):
    for n, e in threads.items():
        if (e["kind"] == K["frame"]).any(): return n, ms[n][e["kind"] == K["frame"]]

def busy_spu(e, t, t0, t1):  # busy intervals of an SPU between t0 and t1: outside wait..wake
    out, start = [], t0
    asleep = False
    for k, x in zip(e["kind"], t):
        if k == K["wait"]:
            if not asleep and x > t0 and start < t1: out.append((max(start, t0), min(x, t1)))
            asleep = True
        elif k == K["wake"]:
            asleep, start = False, x
    if not asleep and start < t1: out.append((max(start, t0), t1))
    return [(a, b) for a, b in out if b > a]

def main():
    threads, ms, names = load(sys.argv[1])
    cmd = sys.argv[2] if len(sys.argv) > 2 else "summary"
    owner, fr = frames(threads, ms)
    if cmd == "summary":
        d = np.diff(fr)
        print(f"{len(d)} frames of {owner}, median {np.median(d):.2f} ms, min {d.min():.2f}, max {d.max():.2f}")
        t0, t1 = fr[0], fr[-1]
        for n, e in sorted(threads.items()):
            if n.startswith("SPU"):
                b = sum(y - x for x, y in busy_spu(e, ms[n], t0, t1))
                print(f"  {n}: busy {100 * b / (t1 - t0):.1f}%, dma {int((e['kind'] == K['dma']).sum())}")
            elif n == "RSX":
                w = e["kind"] == K["work"]
                for kind, what in enumerate(("draw", "clear", "copy", "flip")):
                    s = w & (e["a"] == kind)
                    print(f"  RSX {what}: {s.sum() / len(d):.0f} per frame, {(ms[n][s] - e['b'][s] / 1000).sum() / len(d):.2f} ms per frame")
            else:
                tot = collections.Counter(); cnt = collections.Counter(); stack = []
                for ev, t in zip(e, ms[n]):
                    if ev["kind"] == K["call"]:
                        if "." not in names[int(ev["b"])]: stack.append((names[int(ev["b"])], int(ev["a"]), t))  # firmware calls have no end
                    elif ev["kind"] == K["end"] and stack:
                        nm, lr, s = stack.pop(); tot[(nm, lr)] += t - s; cnt[(nm, lr)] += 1
                print(f"  {n}: {len(e)} events")
                for (nm, lr), v in tot.most_common(7):
                    if v / len(d) > 0.05: print(f"      {v / len(d):7.2f} ms/frame {cnt[(nm, lr)] / len(d):8.1f}x {nm} <- {lr:08X}")
    elif cmd == "slow":  # slow [N]: the N longest frames, with what each thread did in them
        d = np.diff(fr)
        for i in sorted(np.argsort(-d)[:int(sys.argv[3]) if len(sys.argv) > 3 else 12]):
            t0, t1 = fr[i], fr[i + 1]
            print(f"{t0:10.3f} {d[i]:6.2f} ms")
            for n in (owner, "AglRenderThread"):
                e, t = threads[n], ms[n]; stack = []; tot = collections.Counter()
                a, b = np.searchsorted(t, t0 - 50), np.searchsorted(t, t1 + 50)
                for ev, x in zip(e[a:b], t[a:b]):
                    if ev["kind"] == K["call"] and "." not in names[int(ev["b"])]: stack.append((names[int(ev["b"])], int(ev["a"]), x))
                    elif ev["kind"] == K["end"] and stack:
                        nm, lr, begin = stack.pop(); tot[(nm, lr)] += max(0, min(x, t1) - max(begin, t0))
                print(f"    {n[:8]}: waits {min(sum(tot.values()), d[i]):5.1f} of {d[i]:.1f} ms:", ", ".join(f"{v:.1f} {lr:06X}" for (nm, lr), v in tot.most_common(5)))
            e, t = threads["RSX"], ms["RSX"]
            w = e["kind"] == K["work"]
            begin, end = np.clip(e["b"][w] / 1000, t0, t1), np.clip(t[w], t0, t1)
            idle = (e["kind"] == K["ridle"]) & (t >= t0) & (t < t1)
            print(f"    RSX: works {(end - begin).sum():5.1f} ms, {((begin > t0) & (e['a'][w] == 0) & (end < t1)).sum()} draws, idle polls {idle.sum()}")
            print("    SPU:", " ".join(f"{100 * sum(y - x for x, y in busy_spu(threads[n], ms[n], t0, t1)) / d[i]:3.0f}%" for n in sorted(threads) if n.startswith("SPU")))
    elif cmd == "chain":  # chain N: work and waits of the N-th slowest frame, and the one before it
        d = np.diff(fr); i = max(1, int(np.argsort(-d)[int(sys.argv[3]) - 1])); t0, t1 = fr[i - 1], fr[i + 1]
        print(f"{t0:.3f}: {d[i - 1]:.2f} ms, then {d[i]:.2f} ms")
        for n in (owner, "AglRenderThread"):
            e, t = threads[n], ms[n]; a, b = np.searchsorted(t, t0 - 50), np.searchsorted(t, t1 + 50); stack = []; runs = []
            for ev, x in zip(e[a:b], t[a:b]):
                if ev["kind"] == K["call"] and "." not in names[int(ev["b"])]: stack.append((names[int(ev["b"])], int(ev["a"]), x))
                elif ev["kind"] == K["end"] and stack:
                    nm, lr, begin = stack.pop()
                    if x < t0 or begin > t1: continue
                    if runs and runs[-1][1] == lr and begin - runs[-1][3] < 0.1: runs[-1][3] = x
                    elif x - begin > 0.02 or not runs or runs[-1][1] != lr: runs.append([nm, lr, begin, x])
            print(n); prev = t0
            for nm, lr, begin, x in runs:
                if x - begin < 0.12: continue
                print(f"  {begin - prev:6.2f} work, then {x - begin:6.2f} wait until {x - t0:7.2f}  {nm} <- {lr:08X}"); prev = x
        e, t = threads["RSX"], ms["RSX"]; last = t0
        print("RSX labels")
        for ev, x in zip(e[(t >= t0) & (t <= t1)], t[(t >= t0) & (t <= t1)]):
            if ev["kind"] in (K["label"], K["flip"], K["rwake"]) and (x - last > 0.4 or ev["kind"] != K["label"]): print(f"  {x - t0:7.2f}  {[q for q, v in K.items() if v == ev['kind']][0]} {int(ev['a']):08X}")
            if ev["kind"] in (K["label"], K["flip"], K["rwake"]): last = x
    elif cmd == "waits":  # waits NAME T0 T1 MIN: what a thread waited for, longer than MIN ms
        name, t0, t1, least = sys.argv[3], float(sys.argv[4]), float(sys.argv[5]), float(sys.argv[6])
        e, t = threads[name], ms[name]; stack = []; run = None
        def flush():
            if run and run[3] - run[2] >= least: print(f"{run[2]:10.3f} .. {run[3]:10.3f} {run[3] - run[2]:7.3f} ms {run[4]:4d}x {run[0]} <- {run[1]:08X} ({run[5]:X})")
        for ev, x in zip(e, t):
            if ev["kind"] == K["call"] and "." not in names[int(ev["b"])]: stack.append((names[int(ev["b"])], int(ev["a"]), x, int(ev["c"]) >> 32))
            elif ev["kind"] == K["end"] and stack:
                nm, lr, s, r3 = stack.pop()
                if s < t0 or s > t1: continue
                if run and run[0] == nm and run[1] == lr and s - run[3] < 0.2: run[3] = x; run[4] += 1
                else: flush(); run = [nm, lr, s, x, 1, r3]
            elif ev["kind"] == K["frame"] and t0 <= x <= t1: flush(); run = None; print(f"{x:10.3f} ---- frame")
        flush()
    elif cmd == "thread":
        name, t0, t1 = sys.argv[3], float(sys.argv[4]), float(sys.argv[5])
        e, t = threads[name], ms[name]
        for ev, x in zip(e[(t >= t0) & (t < t1)], t[(t >= t0) & (t < t1)]):
            k = int(ev["kind"]); a, b, c = int(ev["a"]), int(ev["b"]), int(ev["c"])
            if k == K["call"]: s = f"call {names[b]}({c >> 32:X}, {c & 0xFFFFFFFF:X}) <- {a:08X}"
            elif k == K["end"]: s = f"  end r3={c:X}"
            elif k == K["dma"]: s = f"dma pc {a:05X} cmd {b >> 32:02X} size {b & 0xFFFFFFFF:X} ls {c >> 32:05X} ea {c & 0xFFFFFFFF:08X}"
            elif k == K["work"]: s = f"work {('draw', 'clear', 'copy', 'flip')[a]} {x - b / 1000:.3f} ms"
            else: s = f"{[q for q, v in K.items() if v == k][0]} {a:X} {b:X} {c:X}"
            print(f"{x:10.3f} {s}")

if __name__ == "__main__":
    main()
