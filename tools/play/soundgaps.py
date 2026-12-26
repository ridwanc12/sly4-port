"""soundgaps.py FILE.wav [FROM_SECONDS]: hard gaps in a --dump-audio file: silence that begins or ends in the middle of a sound."""
import sys, wave
import numpy as np

w = wave.open(sys.argv[1], "rb")
rate = w.getframerate()
x = np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, 2).astype(np.int32)
x = x[int(float(sys.argv[2]) * rate):] if len(sys.argv) > 2 else x
loud = np.abs(x).max(axis=1)
zero = np.concatenate([[False], loud == 0, [False]])
edge = np.flatnonzero(np.diff(zero.astype(np.int8)))
runs = [(a, b) for a, b in zip(edge[::2], edge[1::2]) if b - a >= 64]
EDGE = 200  # of 32768: a sound that fades out ends below it
hard = [(a, b) for a, b in runs if (a and loud[a - 1] > EDGE) or (b < len(loud) and loud[b] > EDGE)]
print(f"{len(x) / rate:.1f} s, {100 * (loud > 0).mean():.0f} % with sound, peak {loud.max() if len(loud) else 0}, {len(runs)} silences, {len(hard)} hard gaps")
for a, b in hard[:40]:
    print(f"  {a / rate:8.3f} s: {b - a} samples ({(b - a) / 256:.2f} blocks), edges {loud[a - 1] if a else 0} and {loud[b] if b < len(loud) else 0}")
