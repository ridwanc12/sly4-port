# soundcmp.py A.wav B.wav [WINDOW] : where the sound of A is found in B (--dump-audio). A steady offset means that both play at the same speed and in step.
import struct
import sys

import numpy as np

RATE = 1000  # steps of the loudness curve in a second


def curve(path):
    data = open(path, 'rb').read()
    kind, channels, rate = struct.unpack('<HHI', data[20:28])  # kind 3 = float
    at = data.index(b'data') + 8
    x = np.frombuffer(data[at:at + (len(data) - at) // 8 * 8], '<f4' if kind == 3 else '<i2').reshape(-1, channels).astype(float).mean(axis=1)
    n = rate // RATE
    x = np.abs(np.diff(x, prepend=0.0))[: len(x) // n * n].reshape(-1, n).mean(axis=1)
    return np.log1p(x / (x.mean() + 1e-12))


def main():
    a, b = curve(sys.argv[1]), curve(sys.argv[2])
    window = int(float(sys.argv[3]) * RATE) if len(sys.argv) > 3 else 6 * RATE
    size = 1 << int(np.ceil(np.log2(len(b) + window)))
    spectrum = np.fft.rfft(b - b.mean(), size)
    energy = np.sqrt(np.maximum(np.convolve((b - b.mean()) ** 2, np.ones(window), 'valid'), 1e-9))
    for start in range(0, len(a) - window, window):
        part = a[start:start + window] - a[start:start + window].mean()
        if np.abs(part).max() < 1e-6:
            continue
        found = np.fft.irfft(spectrum * np.conj(np.fft.rfft(part, size)), size)[: len(energy)] / energy / np.linalg.norm(part)
        best = int(found.argmax())
        print(f'{start / RATE:7.1f} s: offset {(best - start) / RATE:+8.3f} s, likeness {found[best]:.2f}')


main()
