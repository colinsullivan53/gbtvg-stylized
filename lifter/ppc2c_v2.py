#!/usr/bin/env python3
# ppc2c_v2.py: whole-binary Gekko to C lifter with switch tables, mid entries, dispatch and mod hooks
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import collections
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from ppc2c import (Dol, decode, EMIT, BRANCHES, cond_expr, li_target, bd_target, rD, rA, rB, simm, uimm,  # noqa: E402
                   spr_of, lit, load_names, load_starts, DEF_FUNCS, DEF_NAMES, DATA)

INV = DATA
TEXT_LO, TEXT_HI = 0x80004000, 0x8043e960
DUP_CAP = 4096  # most words one function may copy from a fall-through neighbour


def terminal(w, mn):
    if mn is None or mn == 'rfi':
        return True
    if mn in ('tw', 'twi') and rD(w) == 31:
        return True
    uncond = (rD(w) & 0x14) == 0x14 and not w & 1
    return (mn == 'b' and not w & 1) or (mn in ('bc', 'bclr', 'bcctr') and uncond)


class Lifter:
    def __init__(self, dol, starts, names, jt, hooks):
        self.dol, self.starts, self.names, self.jt = dol, set(starts), names, jt
        self.replace, self.midhooks = hooks
        self.callable = set()
        self.v1_jt = {}

    def v1_jump_table(self, f, pc):
        # The v1 pattern (lis/addi + lwzx + mtctr), kept only for the cross-check report.
        dol = self.dol
        ctr_reg = idx = lo = base = bound = None
        for k in range(1, 16):
            a = pc - 4 * k
            w = dol.word(a)
            if w is None:
                break
            mn = decode(w)
            if mn == 'mtspr' and spr_of(w) == 9 and ctr_reg is None:
                ctr_reg = rD(w)
            elif mn == 'lwzx' and ctr_reg is not None and rD(w) == ctr_reg and idx is None:
                idx = (rA(w), rB(w))
            elif mn == 'addi' and idx is not None and rD(w) in idx and lo is None:
                lo = (rA(w), simm(w))
            elif mn == 'addis' and lo is not None and rA(w) == 0 and rD(w) == lo[0] and base is None:
                base = ((simm(w) << 16) + lo[1]) & 0xFFFFFFFF
            elif mn == 'cmpli' and bound is None:
                bound = uimm(w) + 1
        if base is None:
            return None
        out = []
        for k in range(bound or 512):
            t = dol.word(base + 4 * k)
            if t is None or t & 3 or not dol.is_text(t) or (t in self.starts and t != f.start):
                break
            out.append(t)
        return out or None


class Fn:
    def __init__(self, L, start):
        self.L, self.start = L, start
        self.insns, self.labels, self.dup = {}, {start}, set()
        self.jt, self.targets = {}, set()   # targets: direct calls, tail calls and fall exits
        self.back_tail = 0
        self.mid = []

    def can_enter(self, t):
        return t == self.start or t not in self.L.starts or t in self.dup

    def discover(self):
        L, dol = self.L, self.L.dol
        work, ndup = [self.start], 0
        while work:
            pc = work.pop()
            while pc not in self.insns:
                if not dol.is_text(pc):
                    break
                if not self.can_enter(pc):
                    # Only fall-through gets here: copy the neighbour's code, as XenonRecomp does.
                    if ndup >= DUP_CAP:
                        break
                    self.dup.add(pc)
                w = dol.word(pc)
                mn = decode(w)
                self.insns[pc] = (w, mn)
                if pc in self.dup:
                    ndup += 1
                if mn == 'b' and not w & 1:
                    t = li_target(pc, w)
                    if self.can_enter(t):
                        self.labels.add(t)
                        work.append(t)
                elif mn == 'bc' and not w & 1:
                    t = bd_target(pc, w)
                    if self.can_enter(t):
                        self.labels.add(t)
                        work.append(t)
                elif mn == 'bcctr' and not w & 1 and (rD(w) & 0x14) == 0x14:
                    tg = L.jt.get(pc)
                    v1 = L.v1_jump_table(self, pc)
                    if v1:
                        L.v1_jt[pc] = (self.start, v1)
                    if tg:
                        self.jt[pc] = tg
                        for t in tg:
                            if self.can_enter(t):
                                self.labels.add(t)
                                work.append(t)
                if terminal(w, mn):
                    break
                pc += 4
        for pc, (w, mn) in self.insns.items():
            t = None
            if mn == 'b':
                t = li_target(pc, w)
            elif mn == 'bc':
                t = bd_target(pc, w)
            if t is not None and (w & 1 or t not in self.insns):
                self.targets.add(t)
                if not w & 1 and self.start <= t < pc:
                    self.back_tail += 1
            for t in self.jt.get(pc, ()):
                if t not in self.insns:
                    self.targets.add(t)
            if not terminal(w, mn) and pc + 4 not in self.insns:
                self.targets.add(pc + 4)
        return self

    def call(self, t):
        if t in self.L.callable:
            return 'fn_%08x(ctx, mem);' % t
        return 'ppc_call(ctx, mem, %s);' % lit(t)

    def go(self, t):
        return 'goto L_%08x;' % t if t in self.insns else '{ %s return; }' % self.call(t)

    def emit_branch(self, pc, w, mn):
        lk = w & 1
        if mn == 'b':
            t = li_target(pc, w)
            if lk:
                return ['ctx->lr = %s;' % lit(pc + 4)] + ([] if t == pc + 4 else [self.call(t)])
            return [self.go(t)]
        pre, cond = cond_expr(rD(w), rA(w))
        if mn == 'bc':
            t = bd_target(pc, w)
            body = 'ctx->lr = %s; %s' % (lit(pc + 4), self.call(t)) if lk else self.go(t)
        elif mn == 'bclr':
            body = '{ uint32_t t = ctx->lr; ctx->lr = %s; ppc_call(ctx, mem, t); }' % lit(pc + 4) if lk else 'return;'
        elif lk:
            body = 'ctx->lr = %s; ppc_call(ctx, mem, ctx->ctr);' % lit(pc + 4)
        elif pc in self.jt:
            # The loaded table word selects the case, so a patched table still dispatches correctly.
            cases = ' '.join('case %s: %s' % (lit(t), self.go(t)) for t in sorted(set(self.jt[pc])))
            body = '{ switch (ctx->ctr) { %s } ppc_call(ctx, mem, ctx->ctr); return; }' % cases
        else:
            body = '{ ppc_call(ctx, mem, ctx->ctr); return; }'
        return pre + (['if (%s) { %s }' % (cond, body)] if cond else [body])

    def emit(self, comments, cs_name):
        L = self.L
        a0 = self.start
        name = L.names.get(a0)
        mids = sorted(self.mid)
        wrapped = bool(mids) or a0 in L.replace
        out = ['// %08x%s' % (a0, ' ' + name if name else '')]
        if wrapped:
            out += ['static void body_%08x(ppc_ctx *ctx, uint8_t *mem, uint32_t entry)' % a0, '{',
                    '    uint32_t ea = 0; (void)ea;']
            if mids:
                out.append('    switch (entry) { %s default: break; }'
                           % ' '.join('case %s: goto L_%08x;' % (lit(m), m) for m in mids))
        else:
            out += ['PPC_WEAK void fn_%08x(ppc_ctx *ctx, uint8_t *mem)' % a0, '{', '    uint32_t ea = 0; (void)ea;']
        addrs = sorted(self.insns)
        if addrs[0] != a0:
            out.append('    goto L_%08x;' % a0)
        lbl = self.labels | set(mids)
        for pc in addrs:
            w, mn = self.insns[pc]
            if pc in lbl:
                out.append('L_%08x:' % pc)
            if comments:
                c = cs_name(pc, w)
                out.append('    // %08x %s %s' % (pc, c[0] or '.word', c[1]))
            for h in L.midhooks.get(pc, ()):
                out.append('    %s(ctx, mem);' % h)
            if mn is None:
                body = ['ppc_unknown(ctx, mem, %s, %s); return;' % (lit(pc), lit(w))]
            elif mn == 'rfi':
                body = ['ppc_rfi(ctx, mem, %s); return;' % lit(pc)]
            elif mn in BRANCHES:
                body = self.emit_branch(pc, w, mn)
            else:
                body = EMIT[mn](pc, w)
                if mn in ('tw', 'twi') and rD(w) == 31:
                    body = body + ['return;']
            if not terminal(w, mn) and pc + 4 not in self.insns:
                body = body + ['%s return;' % self.call(pc + 4)]
            out += ['    ' + b for b in body]
        out.append('}')
        if wrapped:
            if a0 in L.replace:
                out.append('void fn_%08x_orig(ppc_ctx *ctx, uint8_t *mem) { body_%08x(ctx, mem, %s); }'
                           % (a0, a0, lit(a0)))
            for e in [a0] + mids:
                out.append('PPC_WEAK void fn_%08x(ppc_ctx *ctx, uint8_t *mem) { body_%08x(ctx, mem, %s); }'
                           % (e, a0, lit(e)))
        return out


def load_inventory_funcs(path):
    starts, flags = [], {}
    for line in open(path):
        f = line.rstrip('\n').split('\t')
        if len(f) < 4 or not re.fullmatch(r'[0-9a-f]{8}', f[0]):
            continue
        if 'data_in_text' in f[3]:
            continue
        a = int(f[0], 16)
        starts.append(a)
        flags[a] = f[3]
    return starts, flags


def load_jt(path):
    jt = {}
    for line in open(path):
        f = line.rstrip('\n').split('\t')
        if len(f) >= 7 and f[2] == 'switch' and f[6] == 'full':
            jt[int(f[0], 16)] = [int(x, 16) for x in f[5].split(',')]
    return jt


def load_mid_pointers():
    out = set()
    for fn, ci, ti in (('pointers_to_code.tsv', 4, 2), ('code_addrs.tsv', 5, 3)):
        for line in open(os.path.join(INV, fn)):
            f = line.rstrip('\n').split('\t')
            if len(f) > ci and f[ci].startswith('mid_function'):
                out.add(int(f[ti], 16))
    return out


def load_hooks(path):
    replace, mid = set(), collections.defaultdict(list)
    if path and os.path.exists(path):
        for line in open(path):
            f = line.split('#')[0].split()
            if not f:
                continue
            if f[0] == 'replace' and len(f) == 2:
                replace.add(int(f[1], 16))
            elif f[0] == 'hook' and len(f) == 3:
                mid[int(f[1], 16)].append(f[2])
            else:
                sys.exit('hooks: bad line: %s' % line.strip())
    return replace, mid


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dol', required=True)
    ap.add_argument('--starts', choices=('inventory', 'funcs'), default='inventory',
                    help='function set: inventory/functions.tsv (default) or the v1 funcs.tsv')
    ap.add_argument('--names-tsv', default=DEF_NAMES)
    ap.add_argument('--funcs', default='', help='lift only these hex starts (with --closure for callees)')
    ap.add_argument('--closure', action='store_true')
    ap.add_argument('--no-switch-entries', action='store_true', help='do not make switch targets dispatch entries')
    ap.add_argument('--hooks', default=os.path.join(HERE, 'hooks.txt'))
    ap.add_argument('--out', required=True)
    ap.add_argument('--chunk', type=int, default=500)
    ap.add_argument('--comments', action='store_true')
    args = ap.parse_args()

    dol = Dol(args.dol)
    names, sdk = load_names(args.names_tsv)
    if args.starts == 'inventory':
        starts, flags = load_inventory_funcs(os.path.join(INV, 'functions.tsv'))
    else:
        starts = load_starts(DEF_FUNCS) + [a for a in sdk if dol.is_text(a)]
        flags = {}
    starts = sorted(set(a for a in starts if dol.is_text(a)))
    jt = load_jt(os.path.join(INV, 'jumptables.tsv'))
    L = Lifter(dol, starts, names, jt, load_hooks(args.hooks))
    full = not args.funcs

    want = starts if full else [int(x, 16) for x in re.split(r'[,\s]+', args.funcs.strip()) if x]
    funcs, order, i = {}, list(want), 0
    standalone = set()

    def run_queue():
        nonlocal i
        while i < len(order):
            a = order[i]
            i += 1
            if a in funcs or not dol.is_text(a):
                continue
            funcs[a] = Fn(L, a).discover()
            if args.closure:
                order.extend(t for t in sorted(funcs[a].targets) if dol.is_text(t) and t not in funcs)

    run_queue()
    # Entries that are not function starts: owned by a body that holds them, else lifted alone.
    while True:
        need = set()
        for f in funcs.values() if full or args.closure else ():
            need |= {t for t in f.targets if dol.is_text(t) and t not in funcs}
        if full:
            need |= {t for t in load_mid_pointers() if dol.is_text(t) and t not in funcs}
            if not args.no_switch_entries:
                need |= {t for tg in jt.values() for t in tg if t not in funcs}
        need -= set().union(*(set(f.mid) for f in funcs.values())) if funcs else set()
        if not need:
            break
        holders = collections.defaultdict(list)
        for a, f in funcs.items():
            for pc in f.insns:
                if pc in need:
                    holders[pc].append(a)
        for e in sorted(need):
            h = holders.get(e)
            if h:
                below = [a for a in h if a <= e]
                funcs[max(below) if below else min(h)].mid.append(e)
            else:
                standalone.add(e)
                order.append(e)
        run_queue()

    entries = {}
    for a, f in funcs.items():
        entries[a] = a
        for m in f.mid:
            entries[m] = a
    L.callable = set(entries)

    os.makedirs(args.out, exist_ok=True)
    cs = {}

    def cs_name(pc, w):
        if 'md' not in cs:
            import capstone
            cs['md'] = capstone.Cs(capstone.CS_ARCH_PPC,
                                   capstone.CS_MODE_32 | capstone.CS_MODE_BIG_ENDIAN | capstone.CS_MODE_PS)
        r = list(cs['md'].disasm(w.to_bytes(4, 'big'), pc))
        return (r[0].mnemonic, r[0].op_str) if r else (None, '')

    files, chunk, nins, unknown, ndup = [], [], 0, 0, 0
    per = {}
    addrs = sorted(funcs)
    for n, a in enumerate(addrs):
        f = funcs[a]
        chunk += f.emit(args.comments, cs_name) + ['']
        nins += len(f.insns)
        ndup += len(f.dup)
        unk = sum(1 for w, mn in f.insns.values() if mn is None)
        unknown += unk
        per['%08x' % a] = {'insns': len(f.insns), 'jt': len(f.jt), 'mid': len(f.mid), 'dup': len(f.dup), 'unknown': unk}
        if (n + 1) % args.chunk == 0 or n == len(addrs) - 1:
            fn = 'lifted_%03d.c' % len(files)
            files.append(fn)
            with open(os.path.join(args.out, fn), 'w') as fh:
                fh.write('// %s: generated by ppc2c_v2.py\n'
                         '#include "ppc_ctx.h"\n#include "funcs.h"\n\n' % fn)
                fh.write('\n'.join(chunk) + '\n')
            chunk = []

    hooknames = sorted({h for hs in L.midhooks.values() for h in hs})
    with open(os.path.join(args.out, 'funcs.h'), 'w') as fh:
        fh.write('// funcs.h: prototypes of the lifted functions and mod hooks\n'
                 '#pragma once\n#include "ppc_ctx.h"\n'
                 '#define PPC_WEAK __attribute__((weak))\n')
        for e in sorted(entries):
            fh.write('void fn_%08x(ppc_ctx *ctx, uint8_t *mem);\n' % e)
        for a in sorted(L.replace & set(funcs)):
            fh.write('void fn_%08x_orig(ppc_ctx *ctx, uint8_t *mem);\n' % a)
        for h in hooknames:
            fh.write('void %s(ppc_ctx *ctx, uint8_t *mem);\n' % h)
    with open(os.path.join(args.out, 'lookup.c'), 'w') as fh:
        fh.write('// lookup.c: guest address to lifted function dispatch\n'
                 '#include "funcs.h"\n\n#define TEXT_LO 0x%08xu\n#define TEXT_HI 0x%08xu\n\n'
                 'const unsigned ppc_dispatch_count = %d;\n'
                 'const struct ppc_entry { uint32_t a; ppc_func f; } ppc_dispatch_tab[] = {\n' % (TEXT_LO, TEXT_HI, len(entries)))
        for e in sorted(entries):
            fh.write('    { 0x%08xu, fn_%08x },\n' % (e, e))
        fh.write('};\n\n'
                 '// Filled once from the sorted table: 9 MB of bss instead of 1.1M relocations in the object.\n'
                 'static ppc_func dense[(TEXT_HI - TEXT_LO) / 4];\nstatic int ready;\n\n'
                 'ppc_func ppc_lookup(uint32_t addr)\n{\n'
                 '    if (!ready) {\n'
                 '        for (unsigned i = 0; i < ppc_dispatch_count; i++)\n'
                 '            dense[(ppc_dispatch_tab[i].a - TEXT_LO) / 4] = ppc_dispatch_tab[i].f;\n'
                 '        ready = 1;\n    }\n'
                 '    if (addr < TEXT_LO || addr >= TEXT_HI || (addr & 3)) return 0;\n'
                 '    return dense[(addr - TEXT_LO) / 4];\n}\n')

    inv_sites = {pc for pc in jt if any(pc in f.insns for f in funcs.values())} if not full else set(jt)
    used = {pc for f in funcs.values() for pc in f.jt}
    diff = []
    for pc in sorted(inv_sites | set(L.v1_jt)):
        a = jt.get(pc)
        b = L.v1_jt.get(pc, (None, None))[1]
        if a == b:
            continue
        kind = 'inventory_only' if b is None else 'v1_only' if a is None else 'targets_differ'
        diff.append('%08x\t%s\t%d\t%d' % (pc, kind, len(a or ()), len(b or ())))
    with open(os.path.join(args.out, 'jt_diff.tsv'), 'w') as fh:
        fh.write('site\tkind\tinventory_entries\tv1_entries\n' + '\n'.join(diff) + '\n')

    allmid = set(entries) - set(funcs)
    swt = {t for tg in jt.values() for t in tg}
    ptr = load_mid_pointers()
    direct = set().union(*(f.targets for f in funcs.values()))
    back = ['%08x' % a for a, f in funcs.items() if f.back_tail]
    stats = {'mid_switch': len(allmid & swt), 'mid_pointer': len(allmid & ptr),
             'mid_direct': len(allmid & direct), 'back_tail_funcs': back}
    stats.update({'functions': len(funcs), 'standalone_mid_functions': len(standalone),
             'mid_entries': sum(len(f.mid) for f in funcs.values()), 'dispatch_entries': len(entries),
             'instructions': nins, 'unknown': unknown, 'dup_words': ndup,
             'switches_emitted': len(used), 'switches_inventory': len(inv_sites),
             'v1_switches_found': len(L.v1_jt), 'v1_jt_diffs': len(diff),
             'tail_back_edges': sum(f.back_tail for f in funcs.values()),
             'replaced': sorted('%08x' % a for a in L.replace), 'mid_hooks': len(L.midhooks),
             'files': files, 'standalone': sorted('%08x' % a for a in standalone), 'per_func': per})
    with open(os.path.join(args.out, 'stats.json'), 'w') as fh:
        json.dump(stats, fh, indent=1)
    print(' '.join('%s %s' % (k, v) for k, v in stats.items() if not isinstance(v, (list, dict))))


if __name__ == '__main__':
    main()
