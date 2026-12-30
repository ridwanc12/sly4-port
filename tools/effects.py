"""The list of all picture effects of the game, so that a new player has no pause when one appears for the first time.

The list has hashes and settings only. The shader programs come from the player's own Sly4.psarc and EBOOT.elf.

  effects.py setup --psarc P --eboot E [--data DIR]    makes programs.bin and list.txt in DIR/shaders, for the next start of the game
  effects.py collect DIR...                            adds what the runs with these data folders have seen to tools/effects.txt
"""
import argparse
import io
import os
import struct
import sys
import zipfile

import cgbin_info
import psarc

LIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "effects.txt")
PIPELINE = 2  # kind of a record in shaders.bin
EBOOT_PROGRAMS = ((b"V", 0xF56298, 48), (b"F", 0xF56778, 240))  # kind, place in the file, size: the movie player


def read_list(path):
    if not os.path.exists(path):
        return set()
    with open(path, encoding="ascii") as f:
        return {line.strip() for line in f if line[:2] in ("V ", "F ", "P ")}


def pipelines(path):
    """The pipelines of a shaders.bin: magic, then {u32 kind, u32 size, payload}."""
    with open(path, "rb") as f:
        data = f.read()
    at = 8
    while at + 8 <= len(data):
        kind, size = struct.unpack_from("<II", data, at)
        body = data[at + 8:at + 8 + size]
        at += 8 + size
        if kind == PIPELINE and len(body) == size:
            vs, fs = struct.unpack_from("<QQ", body)
            state = struct.unpack_from(f"<{(size - 32) // 4}I", body, 32)  # after the keys and the two module handles
            yield f"P {vs:016x} {fs:016x} " + " ".join(f"{w:x}" for w in state)


def collect(dirs):
    known = read_list(LIST)
    before = len(known)
    for d in dirs:
        known |= read_list(os.path.join(d, "shaders", "effects.txt"))
        known |= set(pipelines(os.path.join(d, "shaders", "shaders.bin")))
    recipes = {line.split()[1] for line in known if line[0] != "P"}
    own = "5c1ea5"  # modules that are no programs of the game
    whole = [p for p in known if p[0] == "P" and all(k in recipes or k.startswith(own) for k in p.split()[1:3])]
    lost = sum(p[0] == "P" for p in known) - len(whole)
    lines = sorted((line for line in known if line[0] != "P"), reverse=True) + sorted(whole)
    with open(LIST, "w", encoding="ascii", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print(f"{len(recipes)} programs with their settings, {len(whole)} effects, {lost} effects left out because a program was not seen, {len(lines) - before} new lines")


def setup(archive, eboot, data):
    out = os.path.join(data, "shaders")
    os.makedirs(out, exist_ok=True)
    arc = psarc.Psarc(archive)
    zipped = arc.read(arc.select(["*Shaders.Zip"])[0])
    n = 0
    with zipfile.ZipFile(io.BytesIO(zipped)) as z, open(os.path.join(out, "programs.bin"), "wb") as f:
        for name in sorted(z.namelist()):
            kind = {".vpo": b"V", ".fpo": b"F"}.get(name[-4:].lower())
            if kind:
                code = cgbin_info.parse(z.read(name))[1]
                f.write(kind + struct.pack(">I", len(code)) + code)
                n += 1
        with open(eboot, "rb") as e:
            for kind, at, size in EBOOT_PROGRAMS:
                e.seek(at)
                f.write(kind + struct.pack(">I", size) + e.read(size))
                n += 1
    with open(LIST, "rb") as a, open(os.path.join(out, "list.txt"), "wb") as b:
        b.write(a.read())
    print(f"{n} shader programs")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    s = sub.add_parser("setup")
    s.add_argument("--psarc", required=True)
    s.add_argument("--eboot", required=True)
    s.add_argument("--data", default="data")
    sub.add_parser("collect").add_argument("dirs", nargs="+")
    args = ap.parse_args()
    if args.command == "setup":
        setup(args.psarc, args.eboot, args.data)
    else:
        collect(args.dirs)


if __name__ == "__main__":
    sys.exit(main())
