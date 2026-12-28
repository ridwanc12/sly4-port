"""Refuses files that could come from the game or the console. The commit hook and GitHub run it.

check_files.py [FILE...] : without names it checks every file that git tracks or is about to commit
"""
import re, subprocess, sys

NAMES = re.compile(r'(^|/)(work|generated|out|data|build|deps|PS3_GAME|dev_flash|dev_hdd\d)/'
                   r'|\.(iso|elf|self|sprx|prx|bin|pkg|pup|rap|edat|sdat|sfo|psarc|dat|xmb|xvag|vag|at3|wav|mp3|bik|gtf|dds|png|jpe?g|exe|dll|dmp|log)$', re.I)
STARTS = {b'\x7fELF': 'a PS3 program', b'SCE\0': 'an encrypted PS3 program', b'MZ': 'a Windows program', b'PSAR': 'a game archive', b'\0PSF': 'a disc description',
          b'\x7fPKG': 'a PS3 package', b'\x89PNG': 'a picture', b'\xff\xd8\xff': 'a picture', b'DDS ': 'a texture', b'RIFF': 'a sound', b'BIK': 'a film', b'PK\x03\x04': 'an archive'}
DECOMPILED = re.compile(rb'\bundefined[1248]?\s+\*?\w+;|\bunaff_r\d+|\bFUN_[0-9a-f]{8}\s*\(\s*(void|undefined|int|uint)')
# tools/data holds lists of names and positions, docs/assets is for own pictures.
ALLOWED = re.compile(r'^(tools/data/[\w.]+\.txt|docs/assets/)')


def why(path, data):
    if ALLOWED.match(path): return None if path.startswith('docs/') or b'\0' not in data else 'it is not a text file'
    if NAMES.search(path): return 'its name or folder is kept for game files'
    for start, kind in STARTS.items():
        if data.startswith(start): return f'it is {kind}'
    if b'\0' in data: return 'it is not a text file'
    if DECOMPILED.search(data): return 'it looks like decompiled code of the game'
    return None


def main():
    if len(sys.argv) > 1:
        files = [(p, open(p, 'rb').read()) for p in sys.argv[1:]]
    else:
        git = lambda *a, **k: subprocess.run(['git', *a], capture_output=True, check=True, **k).stdout
        names = [p for p in git('ls-files', '-z').decode().split('\0') if p]
        out, at, files = git('cat-file', '--batch', input='\n'.join(':' + p for p in names).encode()), 0, []
        for p in names:
            end = out.index(b'\n', at)
            size = int(out[at:end].split()[-1])
            files.append((p, out[end + 1:end + 1 + size]))
            at = end + size + 2
    bad = [(p, r) for p, d in files if (r := why(p, d))]
    for p, r in bad: print(f'not allowed: {p}, because {r}')
    if bad: sys.exit('This repository must not contain anything from the game. See DISCLAIMER.md.')
    print(f'{len(files)} files checked, nothing from the game')


if __name__ == '__main__':
    main()
