#!/usr/bin/env python3
# gbdis.py: prints a capstone disassembly of main.dol for an address range, with names
# SPDX-License-Identifier: GPL-3.0-or-later
import struct, sys, os
from capstone import Cs, CS_ARCH_PPC, CS_MODE_32, CS_MODE_BIG_ENDIAN
W = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')
dol = open(os.path.join(W, 'extracted/sys/main.dol'), 'rb').read()
offs = struct.unpack('>18I', dol[0:72]); addrs = struct.unpack('>18I', dol[72:144]); sizes = struct.unpack('>18I', dol[144:216])
names = {}
for line in open(os.path.join(W, 'explore/names/main_dol_names_v2.tsv')):
    p = line.rstrip('\n').split('\t')
    try: names[int(p[0], 16)] = p[1]
    except (ValueError, IndexError): pass
def rd(a, n):
    for o, b, s in zip(offs, addrs, sizes):
        if b <= a < b + s: return dol[o + a - b:o + a - b + n]
md = Cs(CS_ARCH_PPC, CS_MODE_32 | CS_MODE_BIG_ENDIAN)
a = int(sys.argv[1], 16); n = int(sys.argv[2]) if len(sys.argv) > 2 else 40
code = rd(a, n * 4)
for i in range(n):
    w = code[i*4:i*4+4]; pc = a + i*4
    ins = list(md.disasm(w, pc))
    t = f'{ins[0].mnemonic} {ins[0].op_str}' if ins else f'.word {w.hex()}'
    if t.startswith('bl ') or t.startswith('b '):
        try:
            tgt = int(t.split()[-1], 16); t += '  ; ' + names.get(tgt, '')
        except ValueError: pass
    print(f'{pc:08x}  {names.get(pc, "")[:28]:28s} {w.hex()}  {t}')
