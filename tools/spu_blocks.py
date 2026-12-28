"""The SPU code that the game builds at run time, as positions in the player's own files (tools/data/spu_blocks.txt).

spu_blocks.py list   : for developers, writes the positions of the blocks in work/spu_all.bin
spu_blocks.py read   : for the setup, reads the blocks from the player's files into work/spu_all.bin
"""
import hashlib, struct, sys

FILES = {'e': 'work/EBOOT.elf', 'f': 'work/firmware/libsre.prx'}
LIST, BLOCKS, MAGIC = 'tools/data/spu_blocks.txt', 'work/spu_all.bin', b'SLY4SPUC'


def load():
    return {k: open(p, 'rb').read() for k, p in FILES.items()}


def make_list():
    data, found, lost = load(), [], 0
    recorded, i = open(BLOCKS, 'rb').read(), len(MAGIC)
    spu = {k: max(d.find(b'\x7fELF\x01\x02', 64), 0) for k, d in data.items()}
    while i < len(recorded):
        pc, n = struct.unpack_from('<II', recorded, i)
        code = recorded[i + 8:i + 8 + n]
        i += 8 + n
        for k, d in data.items():
            at = d.find(code, spu[k])  # first where the SPU programs are, which is much faster
            if at < 0: at = d.find(code)
            if at >= 0: break
        if at >= 0: found.append((k, at, pc, n))
        else: lost += 1
    with open(LIST, 'w', newline='\n') as f:
        f.write('# file (e: the program, f: libsre), position, SPU address, bytes. Made by tools/spu_blocks.py\n')
        for k, d in data.items(): f.write(f'# {k} sha256 {hashlib.sha256(d).hexdigest()}\n')
        for k, at, pc, n in sorted(found): f.write(f'{k} {at:x} {pc:x} {n:x}\n')
    print(f'{len(found)} blocks listed, {lost} are not in the files and are found again while the game runs')


def read_blocks():
    data, count, wrong = load(), 0, set()
    with open(BLOCKS, 'wb') as out:
        out.write(MAGIC)
        for line in open(LIST):
            w = line.split()
            if w[0] == '#':
                if len(w) == 4 and w[2] == 'sha256' and hashlib.sha256(data[w[1]]).hexdigest() != w[3]: wrong.add(w[1])
            elif w[0] not in wrong:
                at, pc, n = (int(x, 16) for x in w[1:])
                out.write(struct.pack('<II', pc, n) + data[w[0]][at:at + n])
                count += 1
    for k in wrong: print(f'{FILES[k]} is another version, its blocks are left out')
    print(f'{count} blocks read')


if __name__ == '__main__':
    {'list': make_list, 'read': read_blocks}[sys.argv[1]]()
