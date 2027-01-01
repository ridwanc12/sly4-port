"""ratescan.py FILE: reads the file of --rate-scan (needs llvm-nm in PATH).
EXE=NAME in the environment: the program that wrote the file, default sly4_play.exe.
First the values that grow with the number of frames, decimal ones first. Words that hold the number of the frame are left out.
Then the draws of the random generator by function. FRAME: as many in each frame, time: as many in each second."""
import bisect, collections, os, re, subprocess, sys

FRAMES = [24, 24, 37, 37, 24, 31]  # kFrames in rate_scan.cpp, fast and slow in turns
EXE = os.path.join("build/rel", os.environ.get("EXE", "sly4_play.exe"))

places, place = [], []
draws = collections.defaultdict(list)
pending = []
for line in open(sys.argv[1]):
    word = line.split()
    if word[0] == "draws":
        pending.append((int(word[1], 16), [int(x) for x in word[2:]]))
    elif word[0] == "place:":
        seconds = [float(x) for x in line.split("groups")[-1].split()]
        for code, count in pending:
            draws[code].append((count, seconds))
        places.append(place)
        place, pending = [], []
    else:
        _, at, kind, each, value, owner = word
        place.append((int(at, 16), kind, float(each), float(value), owner))

found, stamps = collections.defaultdict(list), 0
for number, place in enumerate(places):
    # A value that many words share is the number of the frame.
    shared = collections.Counter(round(value / 2) for _, kind, each, value, _ in place if kind == "int" and each == 1)
    frame = {half + near for half, words in shared.items() if words >= 4 for near in (-1, 0, 1)}
    for at, kind, each, value, owner in place:
        if kind == "int" and each == 1 and round(value / 2) in frame:
            stamps += 1
        else:
            name = owner if owner != "-" else "%x" % at if at < 0x1300000 else "heap"
            found[name, kind, round(each, 5)].append((number, value))
print(f"{len(places)} places, {stamps} words with the number of the frame, {len(found)} other kinds")
for (name, kind, each), hits in sorted(found.items(), key=lambda x: (x[0][1] != "float", -len({n for n, _ in x[1]}))):
    print("%-22s %-6s %9g  places %2d  values %s" % (name, kind, each, len({n for n, _ in hits}), " ".join("%g" % v for _, v in hits[:4])))

symbols = []
for line in subprocess.run(["llvm-nm", "-n", EXE], capture_output=True, text=True).stdout.splitlines():
    part = line.split()
    if len(part) == 3 and part[1] in "tT":
        symbols.append((int(part[0], 16), part[2]))
functions = collections.defaultdict(lambda: [0, 0, 0.0, 0.0])
for code, places_of in draws.items():
    name = symbols[bisect.bisect(symbols, (0x140000000 + code, "~")) - 1][1] if symbols else "%x" % code
    guest = re.search(r"([0-9A-Fa-f]{8})", name)
    total = functions[guest.group(1).lower() if guest else name[:30]]
    for count, seconds in places_of:
        both, fast = sum(count), sum(count[0::2])
        time = sum(seconds) or 1
        total[0] += both
        total[1] += fast
        total[2] += both * sum(FRAMES[0::2]) / sum(FRAMES)
        total[3] += both * sum(seconds[0::2]) / time
print("\nfunction     draws  in fast frames  expected per frame, per second")
for name, (both, fast, by_frame, by_time) in sorted(functions.items(), key=lambda x: -x[1][0]):
    if both >= 40:
        print("%-10s %8d %8d %8.0f %8.0f  %s" % (name, both, fast, by_frame, by_time, "FRAME" if abs(fast - by_frame) < abs(fast - by_time) else "time"))
