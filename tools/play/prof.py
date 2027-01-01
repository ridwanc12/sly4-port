"""prof.py LOG [LINES]: sums the samples of --ppu-profile per function (needs llvm-nm in PATH).
EXE=NAME in the environment: the program that wrote the log, default sly4_play.exe."""
import bisect, os, re, subprocess, sys

EXE = "build/rel/" + os.environ.get("EXE", "sly4_play.exe")
BASE = 0x140000000

lines = int(sys.argv[2]) if len(sys.argv) > 2 else 40
names, starts = [], []
for line in subprocess.run(["llvm-nm", "-nC", EXE], capture_output=True, text=True).stdout.splitlines():
    part = line.split(" ", 2)
    if len(part) == 3 and part[1] in "tT":
        starts.append(int(part[0], 16) - BASE)
        names.append(part[2].replace("sly4::", "").replace("(anonymous namespace)::", "").replace("std::__1::", ""))

count, total, thread = {}, 0, ""


def show():
    blocks = sum(n for f, n in count.items() if f.startswith("spugen::"))
    print(f"--- {thread}: {total} samples" + (f", {100 * blocks / total:.1f} % in translated SPU code" if blocks else ""))
    for name, n in sorted(count.items(), key=lambda x: -x[1])[:lines]:
        print(f"{100 * n / total:5.1f} %  {name[:140]}")


for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    if m := re.search(r"profile of (\S+): (\d+) samples", line):
        if thread:
            show()
        thread, total, count = m.group(1), int(m.group(2)), {}
    elif thread and (m := re.match(r"  0x([0-9A-F]{8,}) +(\d+) (.*)$", line)):
        name = m.group(3).strip() or names[bisect.bisect_right(starts, int(m.group(1), 16)) - 1]
        count[name] = count.get(name, 0) + int(m.group(2))
    elif thread:
        show()
        thread = ""
