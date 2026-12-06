#!/usr/bin/env python3
# prof_report.py: flat and caller profile of a GBWII_PROF file (src/prof.c), with guest names
# SPDX-License-Identifier: GPL-3.0-or-later
import bisect, collections, os, struct, subprocess, sys

def main():
    exe, path = sys.argv[1], sys.argv[2]
    top = int(sys.argv[3]) if len(sys.argv) > 3 else 30
    here = os.path.dirname(os.path.abspath(__file__))
    names = {}
    with open(os.path.join(here, '../../inventory/functions.tsv')) as f:
        next(f)
        for line in f:
            p = line.rstrip('\n').split('\t')
            names[int(p[0], 16)] = p[2]
    syms = []
    for line in subprocess.run(['nm', '-n', '-C', exe], capture_output=True, text=True).stdout.splitlines():
        p = line.split(' ', 2)
        if len(p) == 3 and p[0] and p[1] in 'tTwW':
            syms.append((int(p[0], 16), p[2]))
    addrs = [a for a, _ in syms]
    main_off = next(a for a, n in syms if n == 'main')
    data = open(path, 'rb').read()
    base_main, n, cpu_ns = struct.unpack_from('<QIQ', data, 0)
    bias = base_main - main_off
    rec = struct.Struct('<II8Q')

    def name(pc):
        i = bisect.bisect_right(addrs, pc - bias) - 1
        if i < 0:
            return '?'
        s = syms[i][1]
        if s.startswith('fn_') or s.startswith('lifted_fn_'):
            ga = int(s.split('_')[-1], 16)
            return '%s %s' % (s, names.get(ga, ''))
        return s

    flat, incl, edge, threads = collections.Counter(), collections.Counter(), collections.Counter(), collections.Counter()
    for k in range(n):
        v = rec.unpack_from(data, 20 + k * rec.size)
        tid, depth, pcs = v[0], v[1], v[2:2 + v[1]]
        threads[tid] += 1
        nm = [name(p) for p in pcs]
        flat[nm[0]] += 1
        for s in set(nm):
            incl[s] += 1
        if len(nm) > 1:
            edge[(nm[0], nm[1])] += 1
    print('samples %d, process CPU %.0f ms, threads %s' % (n, cpu_ns / 1e6, dict(threads.most_common(8))))
    print('\nflat (leaf):')
    for s, c in flat.most_common(top):
        print('%6.2f%% %6d  %s' % (100.0 * c / n, c, s))
    print('\ninclusive (in the 8 innermost frames):')
    for s, c in incl.most_common(top):
        print('%6.2f%% %6d  %s' % (100.0 * c / n, c, s))
    print('\nleaf <- caller:')
    for (a, b), c in edge.most_common(top):
        print('%6.2f%% %6d  %s <- %s' % (100.0 * c / n, c, a, b))

main()
