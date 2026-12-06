#!/usr/bin/env python3
# mp_hashcmp.py: compares two deterministic-mode RAM hash files (--det-hash), or two RAM dumps word by word
# SPDX-License-Identifier: GPL-3.0-or-later
import struct
import sys

USAGE = """usage: mp_hashcmp.py A.bin B.bin        first point where the block hashes differ
       mp_hashcmp.py --words A.mem B.mem    differing 32-bit words of two GBWII_HASH_DUMP files"""


def load(path):
    d = open(path, 'rb').read()
    magic, ver, nb, shift = struct.unpack_from('<4I', d)
    if magic != 0x48574247 or ver != 1:
        sys.exit('%s: not a v1 hash file' % path)
    rec = 8 * (4 + nb)
    recs = [struct.unpack_from('<%dQ' % (4 + nb), d, i) for i in range(16, len(d) - rec + 1, rec)]
    return nb, shift, recs


def block_name(k, shift):
    if k < 24:
        return 'MEM1 %08x' % (0x80000000 + (k << shift))
    return 'MEM2 %08x' % (0x90000000 + ((k - 24) << shift))


def cmp_hashes(a, b):
    nb, shift, ra = load(a)
    _, _, rb = load(b)
    n = min(len(ra), len(rb))
    print('points', len(ra), len(rb))
    if not n:
        return 1
    for i in range(n):
        x, y = ra[i], rb[i]
        if x[:4] == y[:4] and x[4:] == y[4:]:
            continue
        print('first difference at point %d: retrace %d/%d, tick %d/%d, guest ticks %d/%d, calls %d/%d'
              % (i, x[0], y[0], x[1], y[1], x[2], y[2], x[3], y[3]))
        diff = [k for k in range(nb) if x[4 + k] != y[4 + k]]
        print('blocks', ', '.join(block_name(k, shift) for k in diff) or 'none (counters only)')
        for j in (i + 1, i + 10, i + 60, i + 600, n - 1):
            if j < n:
                print('point %d retrace %d: %d blocks differ' % (j, ra[j][0], sum(ra[j][4 + k] != rb[j][4 + k] for k in range(nb))))
        return 1
    print('identical for %d points; last retrace %d, tick %d, guest ticks %d' % (n, ra[n - 1][0], ra[n - 1][1], ra[n - 1][2]))
    return 0


def cmp_words(a, b, limit=200):
    x, y = open(a, 'rb').read(), open(b, 'rb').read()
    mem1 = 0x1800000
    shown = total = 0
    for off in range(0, min(len(x), len(y)), 4):
        if x[off:off + 4] != y[off:off + 4]:
            total += 1
            if shown < limit:
                ga = 0x80000000 + off if off < mem1 else 0x90000000 + off - mem1
                print('%08x %s %s' % (ga, x[off:off + 4].hex(), y[off:off + 4].hex()))
                shown += 1
    print('%d words differ' % total)
    return 1 if total else 0


if __name__ == '__main__':
    if len(sys.argv) == 3:
        sys.exit(cmp_hashes(sys.argv[1], sys.argv[2]))
    if len(sys.argv) == 4 and sys.argv[1] == '--words':
        sys.exit(cmp_words(sys.argv[2], sys.argv[3]))
    sys.exit(USAGE)
