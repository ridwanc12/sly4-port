"""spu_prof.py LOG FRAMES [LINES]: SPU time for each original program, from --ppu-profile SPU1,...,SPU6 with --bench (needs llvm-nm in PATH).

A translated block holds the bytes of its SPU code. This looks for them in the EBOOT and in libsre, joins neighbours to one
program and prints how long all SPUs together spend in it for each frame. FRAMES: number of frames in the bench line."""
import bisect, collections, glob, os, re, subprocess, sys

EXE, BASE = "build/rel/" + os.environ.get("EXE", "sly4_play.exe"), 0x140000000  # EXE as for run.sh
FILES = {"eboot": os.environ.get("SLY4_EBOOT", "work/EBOOT.elf"), "libsre": "work/firmware/libsre.prx"}
SLEEP = ("NtWaitFor", "NtDelayExecution", "NtYieldExecution")
GAP = 0x400  # code further apart than this belongs to another program

log, frames = open(sys.argv[1], encoding="utf-8", errors="replace").read(), int(sys.argv[2])
lines = int(sys.argv[3]) if len(sys.argv) > 3 else 12
seconds = float(re.search(r"bench: \d+ frames, ([\d.]+) fps", log).group(1)) ** -1 * frames

names, starts = [], []
for line in subprocess.run(["llvm-nm", "-nC", EXE], capture_output=True, text=True).stdout.splitlines():
    part = line.split(" ", 2)
    if len(part) == 3 and part[1] in "tT":
        starts.append(int(part[0], 16) - BASE)
        names.append(part[2].replace("sly4::", "").replace("(anonymous namespace)::", ""))

hits, total, thread = collections.Counter(), collections.Counter(), ""
for line in log.splitlines():
    if m := re.search(r"profile of (\S+): (\d+) samples", line):
        thread = m.group(1) if m.group(1).startswith("SPU") else ""
        total[thread] = int(m.group(2))
    elif thread and (m := re.match(r"  0x([0-9A-F]{8,}) +(\d+) (.*)$", line)):
        name = m.group(3).strip() or names[bisect.bisect_right(starts, int(m.group(1), 16)) - 1]
        hits[thread, name] += int(m.group(2))
total.pop("", None)
ms = {t: seconds * 1000 / frames / n for t, n in total.items()}  # of one frame, for each sample

wanted = {m.group(1) for _, n in hits if (m := re.match(r"spugen::b_(\w+)\(", n))}
code = {}
for path in glob.glob("generated/spu/spu_*.cpp"):
    text = open(path, encoding="utf-8").read()
    for m in re.finditer(r"uint8_t c_(\w+)\[\] = \{([^}]*)\}", text):
        if m.group(1) in wanted:
            code[m.group(1)] = bytes(int(x, 16) for x in m.group(2).replace("\n", "").split(",") if x.strip())
data = {k: open(p, "rb").read() for k, p in FILES.items()}

place, cost, other = {}, collections.Counter(), collections.Counter()
for (thread, name), n in hits.items():
    if any(s in name for s in SLEEP):
        other["(asleep)"] += n * ms[thread]
        continue
    m = re.match(r"spugen::b_(\w+)\(", name)
    if not m:
        other[name[:70]] += n * ms[thread]
        continue
    b = m.group(1)
    if b not in place:
        place[b] = ("not found", 0)
        for k, d in data.items():
            if (at := d.find(code[b])) >= 0:
                place[b] = (k, at)
                break
    cost[b] += n * ms[thread]

programs, last = [], None
for b in sorted(cost, key=lambda b: place[b]):
    file, at = place[b]
    if not last or last[0] != file or at - last[1] > GAP:
        programs.append([file, at, []])
    last = (file, max(at + len(code[b]), last[1] if last and last[0] == file and at - last[1] <= GAP else 0))
    programs[-1][2].append(b)

busy = sum(cost.values()) + sum(v for k, v in other.items() if k != "(asleep)")
print(f"{frames} frames of {1000 * seconds / frames:.2f} ms, all SPUs together: busy {busy:.1f} ms, asleep {other.pop('(asleep)', 0):.1f} ms for each frame")
for file, at, blocks in sorted(programs, key=lambda p: -sum(cost[b] for b in p[2])):
    ms_all = sum(cost[b] for b in blocks)
    if ms_all < 0.1:
        continue
    print(f"{ms_all:7.2f} ms  {file} from {at:06X}, {len(blocks)} blocks")
    for b in sorted(blocks, key=lambda b: -cost[b])[:lines]:
        if cost[b] >= 0.05:
            print(f"      {cost[b]:7.2f} ms  {place[b][1]:06X}  {len(code[b]) // 4:4d} instructions  b_{b}")
print(f"{sum(other.values()):7.2f} ms  outside translated code")
for name, v in other.most_common(lines):
    if v >= 0.05:
        print(f"      {v:7.2f} ms  {name}")
