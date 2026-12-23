#!/usr/bin/env python3
# mmio_coverage.py: compares the v3 static MMIO sites with hwboundary/mmio_sites.tsv
# SPDX-License-Identifier: GPL-3.0-or-later
import collections
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
W = os.path.normpath(os.path.join(HERE, '..', '..', '..'))
HWREG = ('CC00', 'CD00', 'CD80')


def rows(path):
    f = open(path)
    head = f.readline().rstrip('\n').split('\t')
    return [dict(zip(head, line.rstrip('\n').split('\t'))) for line in f]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, '..', 'out', 'v3')
    sites = rows(os.path.join(W, 'recomp', 'hwboundary', 'mmio_sites.tsv'))
    stat = {r['pc']: r for r in rows(os.path.join(out, 'mmio_static.tsv'))}
    ptr = {r['pc']: r for r in rows(os.path.join(out, 'mmio_ptr.tsv'))}
    hw = [r for r in sites if r['region'] in HWREG]
    gp = [r for r in hw if r['block'] == 'GP_FIFO']
    for name, group in (('gather pipe', gp), ('all hardware', hw)):
        c = collections.Counter()
        for r in group:
            if r['pc'] in stat:
                c['static' if stat[r['pc']]['addr'] == r['addr'] else 'static_other_addr'] += 1
            elif r['pc'] in ptr:
                c['pointer_variable'] += 1
            else:
                c['missed'] += 1
        print('%-13s %4d sites: static %d, through a pointer variable %d, missed %d%s' % (
            name, len(group), c['static'], c['pointer_variable'], c['missed'],
            ', static with a different address %d' % c['static_other_addr'] if c['static_other_addr'] else ''))
    known = {r['pc'] for r in sites}
    extra = [pc for pc in stat if pc not in known]
    print('static sites the hardware scan does not list: %d' % len(extra))
    with open(os.path.join(out, 'mmio_coverage.tsv'), 'w') as fh:
        fh.write('pc\tfunc\tname\tblock\taddr\top\tv3\tvar\n')
        for r in hw:
            pc = r['pc']
            kind = 'static' if pc in stat else 'pointer_variable' if pc in ptr else 'missed'
            fh.write('\t'.join((pc, r['func'], r['name'], r['block'], r['addr'], r['op'], kind,
                                ptr[pc]['var'] if pc in ptr else '')) + '\n')
    by = collections.Counter((ptr[r['pc']]['var'], r['block']) for r in hw if r['pc'] not in stat and r['pc'] in ptr)
    for (var, blk), n in sorted(by.items()):
        print('  pointer variable %s (%s): %d sites' % (var, blk, n))
    miss = collections.Counter((r['name'] or r['func'], r['block']) for r in hw if r['pc'] not in stat and r['pc'] not in ptr)
    for (fn, blk), n in miss.most_common():
        print('  missed %-34s %-10s %d' % (fn, blk, n))


if __name__ == '__main__':
    main()
