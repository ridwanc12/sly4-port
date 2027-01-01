# picspeed.py NAME SPEED... : compares pictures of the same moments of game time (out/pic_NAME_SPEED, picspeed.sh). The first speed is the reference, "60b" is a
# second run at the same speed and shows what differs by chance. One row for each place: the mean difference of blocks of 16 x 16 pixels, of 255.
import collections
import glob
import os
import statistics
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np
from PIL import Image


def load(file):
    picture = Image.open(file).convert('RGB').resize((1280, 720), Image.BOX)
    return np.asarray(picture, dtype=np.float32).reshape(45, 16, 80, 16, 3).mean((1, 3))


name, first, *others = sys.argv[1:]
with ThreadPoolExecutor(6) as pool:
    runs = {}
    for hz in (first, *others):
        files = sorted(glob.glob(f'out/pic_{name}_{hz}/*.png'))
        runs[hz] = dict(zip((os.path.basename(f)[:-4] for f in files), pool.map(load, files)))
places = collections.defaultdict(list)
for key in runs[first]:
    if all(key in runs[hz] for hz in others):
        places[key.rsplit('_', 1)[0]].append(key)
print('place      pictures | ' + ' | '.join(f'{hz}: median   most  first above 8' for hz in others))
for place, keys in places.items():
    row = f'{place:10} {len(keys):8} '
    for hz in others:
        apart = [float(np.abs(runs[first][k] - runs[hz][k]).mean()) for k in keys]
        above = next((k.rsplit('_', 1)[1] for k, d in zip(keys, apart) if d > 8), '-')
        row += f'| {statistics.median(apart):11.2f} {max(apart):6.2f} {above:>14} '
    print(row)
