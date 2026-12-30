"""Which functions of the game have run in the tests. Needs files of --cover (build option SLY4_GEN_COVER).

    python tools/play/cover.py GENERATED FILE...            how much ran, and what each FILE added
    python tools/play/cover.py GENERATED FILE... --list     the functions that never ran, one line each: address, blocks, callers that ran
    python tools/play/cover.py GENERATED FILE... --merge OUT   one file for all of them
"""
import argparse
import re
from collections import defaultdict
from pathlib import Path

FUNCTION = re.compile(r'void f_([0-9A-F]{8})\(PPUContext')
CALL = re.compile(r'\bf_([0-9A-F]{8})\(x, m\)')


def read_source(path):
    """The function and the block lines of a generated file: {line: function}, {function: callees by line}."""
    blocks, calls, function = {}, defaultdict(list), None
    for number, text in enumerate(path.open(encoding='utf-8'), 1):
        if m := FUNCTION.match(text):
            function = int(m[1], 16)
        elif 'SLY4_BLOCK();' in text:
            blocks[number] = function
        elif function and 'f_' in text:
            calls[function] += [(int(c, 16), number) for c in CALL.findall(text)]
    return blocks, calls


def read_run(path):
    ran = defaultdict(set)
    for name, *lines in map(str.split, Path(path).open()):
        ran[name].update(map(int, lines))
    return ran


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('generated', type=Path)
    ap.add_argument('runs', nargs='+')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--merge')
    a = ap.parse_args()

    sources = {p.name: read_source(p) for p in sorted(a.generated.glob('ppu_*.cpp'))}
    size, seen, ran_lines = defaultdict(int), defaultdict(int), defaultdict(set)
    for blocks, _ in sources.values():
        for f in blocks.values():
            size[f] += 1
    total = sum(size.values())
    for run in a.runs:
        before = len(seen), sum(seen.values())
        for name, lines in read_run(run).items():
            if name not in sources:
                continue
            for n in lines - ran_lines[name]:
                if n in sources[name][0]:
                    seen[sources[name][0][n]] += 1
            ran_lines[name] |= lines
        if not a.list:
            print(f'{Path(run).stem}: {len(seen) - before[0]} new functions, {sum(seen.values()) - before[1]} new blocks')
    if a.merge:
        with open(a.merge, 'w', newline='\n') as out:
            for name, lines in ran_lines.items():
                print(name, *sorted(lines), file=out)
    if not a.list:
        print(f'all: {len(seen)} of {len(size)} functions ({len(seen) / len(size):.0%}), {sum(seen.values())} of {total} blocks ({sum(seen.values()) / total:.0%})')
        return
    callers = defaultdict(set)
    for _, calls in sources.values():
        for f, targets in calls.items():
            for target, _ in targets:
                callers[target].add(f)
    for f in sorted(size):
        if f not in seen:
            live = sorted(c for c in callers[f] if c in seen)
            print(f'{f:08X} {size[f]:4} {len(callers[f]):3} callers' + (', ran: ' + ' '.join(f'{c:08X}' for c in live[:6]) if live else ''))


main()
