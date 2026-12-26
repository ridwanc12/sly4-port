"""prof.py LOG [LINES]: sums the samples of --ppu-profile per function (needs llvm-nm in PATH)."""
import bisect, re, subprocess, sys

EXE = "build/rel/sly4_play.exe"
BASE = 0x140000000

log = open(sys.argv[1], encoding="utf-8", errors="replace").read()
lines = int(sys.argv[2]) if len(sys.argv) > 2 else 40
total = int(re.search(r"perfil PPU: (\d+) amostras", log).group(1))
names, starts = [], []
for line in subprocess.run(["llvm-nm", "-nC", EXE], capture_output=True, text=True).stdout.splitlines():
    part = line.split(" ", 2)
    if len(part) == 3 and part[1] in "tT":
        starts.append(int(part[0], 16) - BASE)
        names.append(part[2])
count = {}
for m in re.finditer(r"^  0x([0-9A-F]{8,}) +(\d+) \(", log, re.M):
    rva = int(m.group(1), 16)
    if rva >= 0x10000000 and rva > starts[-1] + 0x100000:
        continue
    at = bisect.bisect_right(starts, rva) - 1
    count[names[at]] = count.get(names[at], 0) + int(m.group(2))
for m in re.finditer(r"perfil PPU: ([\d.]+)% em (\S+)", log):
    print(f"{float(m.group(1)):5.1f} %  [{m.group(2)}]")
for name, n in sorted(count.items(), key=lambda x: -x[1])[:lines]:
    print(f"{100 * n / total:5.1f} %  {name[:150]}")
