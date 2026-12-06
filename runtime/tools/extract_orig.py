#!/usr/bin/env python3
# extract_orig.py: copies lifted bodies as static orig_<addr> into the generated block of a runtime C file
# SPDX-License-Identifier: GPL-3.0-or-later
"""Usage: extract_orig.py FILE.c [--gen DIR]. FILE.c holds '// BEGIN ORIG addr...' and '// END ORIG'."""
import argparse, glob, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_GEN = os.path.join(HERE, '../../lifter/out/v3rt')

ap = argparse.ArgumentParser()
ap.add_argument('file')
ap.add_argument('--gen', default=DEFAULT_GEN)
ap.add_argument('--check', action='store_true', help='exit 1 if the block is out of date, write nothing')
a = ap.parse_args()

src = open(a.file).read()
m = re.search(r'^// BEGIN ORIG ([0-9a-f ]+)\n(.*?)^// END ORIG\n', src, re.S | re.M)
if not m:
    sys.exit('%s: no "// BEGIN ORIG addr..." ... "// END ORIG" block' % a.file)
want = m.group(1).split()

bodies = {}
for f in sorted(glob.glob(os.path.join(a.gen, 'lifted_*.c'))):
    txt = open(f).read()
    for addr in want:
        if addr in bodies:
            continue
        b = re.search(r'^PPC_WEAK void fn_%s\(ppc_ctx \*ctx, uint8_t \*mem\)\n\{\n.*?^\}\n' % addr, txt, re.S | re.M)
        if b:
            # self calls go to the copy too, so a Wii-mode call never re-enters the override
            body = b.group(0).replace('PPC_WEAK void fn_%s(' % addr, 'static void orig_%s(' % addr, 1)
            bodies[addr] = re.sub(r'\bfn_%s\b' % addr, 'orig_%s' % addr, body)
            continue
        # a function with mid entries (jump tables) is a shared body_X(ctx, mem, entry)
        w = re.search(r'^PPC_WEAK void fn_%s\(ppc_ctx \*ctx, uint8_t \*mem\) \{ body_([0-9a-f]+)\(ctx, mem, (0x[0-9A-F]+u)\); \}\n' % addr, txt, re.M)
        b = w and re.search(r'^static void body_%s\(ppc_ctx \*ctx, uint8_t \*mem, uint32_t entry\)\n\{\n.*?^\}\n' % w.group(1), txt, re.S | re.M)
        if b:
            body = re.sub(r'\bbody_%s\b' % w.group(1), 'orig_body_%s' % w.group(1), b.group(0))
            body = re.sub(r'\bfn_%s\b' % addr, 'orig_%s' % addr, body)
            bodies[addr] = body + 'static void orig_%s(ppc_ctx *ctx, uint8_t *mem) { orig_body_%s(ctx, mem, %s); }\n' % (addr, w.group(1), w.group(2))
missing = [x for x in want if x not in bodies]
if missing:
    sys.exit('not found in %s: %s' % (a.gen, ' '.join(missing)))

out = ['#pragma GCC diagnostic push\n',
       '#pragma GCC diagnostic ignored "-Wunused-label"\n',
       '#pragma GCC diagnostic ignored "-Wunused-variable"\n',
       '#pragma GCC diagnostic ignored "-Wunused-but-set-variable"\n']
out += [bodies[x] for x in want]
out.append('#pragma GCC diagnostic pop\n')
block = ''.join(out)
new = src[:m.start(2)] + block + src[m.end(2):]
if a.check:
    sys.exit(0 if new == src else 1)
if new != src:
    open(a.file, 'w').write(new)
print('%s: %d bodies (%s)' % (a.file, len(want), ' '.join(want)))
