"""Compare two runs of Pikmin 3 Deluxe recorded with ALPH_SYNC (runtime/a32/sync32.c).

    .venv\\Scripts\\python tools\\alph_sync.py <prefix a> <prefix b> [--heap STEP]

Without --heap: for each random generator, the first step at which the two runs drew different numbers, and the
same for the virtual clock and for where the turns of each thread ended. With it: which pages
of the guest heap differ at that step, and a sample of the words.
"""
import argparse
from collections import Counter

import numpy as np


def draws(a, b):
    a, b = (np.fromfile(p + '.rnd', dtype='<u4').reshape(-1, 4) for p in (a, b))
    last = min(a[-1, 0], b[-1, 0])
    a, b = a[a[:, 0] < last], b[b[:, 0] < last]
    print(f'steps 0 to {last - 1}: {len(a)} and {len(b)} numbers drawn, {len(set(a[:, 1]) | set(b[:, 1]))} generators')
    for g, n in Counter(a[:, 1]).most_common():
        x, y = a[a[:, 1] == g], b[b[:, 1] == g]
        k = min(len(x), len(y))
        parts = []
        for name, cols in (('numbers', [3]), ('callers', [2]), ('steps', [0])):
            d = np.nonzero((x[:k, cols] != y[:k, cols]).any(axis=1))[0]
            if len(d):
                parts.append(f'{name} differ from draw {d[0]}, steps {x[d[0], 0]} and {y[d[0], 0]}, '
                             f'callers {x[d[0], 2]:#x} {y[d[0], 2]:#x}')
        if len(x) != len(y):
            parts.append(f'{len(x)} and {len(y)} draws')
        what = '  the clock: ' if not g else f'  thread {g & 0xFFFFFFF}: {n} turns: ' if g >> 28 == 15 else f'  {g:#x}: {n} draws: '
        print(what + ('; '.join(parts) or 'identical'))


def heap(a, b, step):
    page = np.dtype([('at', '<u4'), ('w', '<u4', 1024)])
    a, b = (np.fromfile(f'{p}.{step}.heap', dtype=page) for p in (a, b))
    zero = np.zeros(1024, '<u4')
    ia, ib = ({int(at): i for i, at in enumerate(x['at'])} for x in (a, b))
    pages = sorted(ia.keys() | ib.keys())
    words, regions = 0, Counter()
    sample = []
    for at in pages:
        x = a['w'][ia[at]] if at in ia else zero
        y = b['w'][ib[at]] if at in ib else zero
        d = np.nonzero(x != y)[0]
        if len(d):
            words += len(d)
            regions[at >> 20] += len(d)
            sample.append((at, d, x, y))
    print(f'step {step}: {len(pages)} pages in use, {len(sample)} differ in {words} words')
    for mb, n in sorted(regions.items()):
        print(f'  {mb << 20:#x}: {n} words in {sum(1 for s in sample if s[0] >> 20 == mb)} pages')
    return sample


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('a')
    ap.add_argument('b')
    ap.add_argument('--heap', type=int)
    o = ap.parse_args()
    if o.heap is None:
        draws(o.a, o.b)
    else:
        heap(o.a, o.b, o.heap)
