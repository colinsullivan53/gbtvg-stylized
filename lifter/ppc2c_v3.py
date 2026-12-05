#!/usr/bin/env python3
# ppc2c_v3.py: v2 lifter plus static MMIO sites, Gekko-exact FPU, self tail-call goto and skip-capable mid hooks
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import collections
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from ppc2c import (Dol, decode, EMIT, BRANCHES, cond_expr, li_target, bd_target, rD, rA, rB, rC, simm,  # noqa: E402
                   ext12, lit, load_names, load_starts, DEF_FUNCS, DEF_NAMES, DATA)
from ppc2c_v2 import (terminal, Lifter as V2Lifter, load_inventory_funcs, load_jt, load_mid_pointers,  # noqa: E402
                      load_hooks, INV, TEXT_LO, TEXT_HI, DUP_CAP)

M32 = 0xFFFFFFFF


# ---------- Gekko FPU (helpers in runtime/ppc_fpu.h) ----------

def fsub(e, w):
    a, b, c = rA(w), rB(w), rC(w)
    for k, v in (('A0', 'PS0(%d)' % a), ('A1', 'PS1(%d)' % a), ('B0', 'PS0(%d)' % b),
                 ('B1', 'PS1(%d)' % b), ('C0', 'PS0(%d)' % c), ('C1', 'PS1(%d)' % c)):
        e = e.replace(k, v)
    return e


def fpu(e0, e1=None):
    # e1 None: one result into ps0 and ps1. e1 '': ps0 only. Else one expression per slot.
    def em(pc, w):
        d = rD(w)
        if e1 is None:
            out = ['{ double t = %s; PS0(%d) = PS1(%d) = t; }' % (fsub(e0, w), d, d)]
        elif e1 == '':
            out = ['PS0(%d) = %s;' % (d, fsub(e0, w))]
        else:
            out = ['{ double t0 = %s, t1 = %s; PS0(%d) = t0; PS1(%d) = t1; }' % (fsub(e0, w), fsub(e1, w), d, d)]
        if w & 1:
            out.append('ppc_cr1(ctx);')
        return out
    return em


def madd(x, c, y, sub, neg):
    return 'ppc_madds(%s, %s, %s, %d, %d)' % (x, c, y, sub, neg)


FPU3 = {
    'fres': fpu('ppc_fres(B0)'), 'frsqrte': fpu('ppc_frsqrte(B0)', ''), 'fmuls': fpu('ppc_muls(A0, C0)'),
    'ps_res': fpu('ppc_fres(B0)', 'ppc_fres(B1)'),
    'ps_rsqrte': fpu('(double)(float)ppc_frsqrte(B0)', '(double)(float)ppc_frsqrte(B1)'),
    'ps_mul': fpu('ppc_muls(A0, C0)', 'ppc_muls(A1, C1)'),
    'ps_muls0': fpu('ppc_muls(A0, C0)', 'ppc_muls(A1, C0)'),
    'ps_muls1': fpu('ppc_muls(A0, C1)', 'ppc_muls(A1, C1)'),
}
for _mn, _s, _n in (('madd', 0, 0), ('msub', 1, 0), ('nmadd', 0, 1), ('nmsub', 1, 1)):
    FPU3['f%ss' % _mn] = fpu(madd('A0', 'C0', 'B0', _s, _n))
    FPU3['ps_%s' % _mn] = fpu(madd('A0', 'C0', 'B0', _s, _n), madd('A1', 'C1', 'B1', _s, _n))
FPU3['ps_madds0'] = fpu(madd('A0', 'C0', 'B0', 0, 0), madd('A1', 'C0', 'B1', 0, 0))
FPU3['ps_madds1'] = fpu(madd('A0', 'C1', 'B0', 0, 0), madd('A1', 'C1', 'B1', 0, 0))


# ---------- constant base registers for static MMIO sites ----------

D_MEM = set('lwz lwzu lbz lbzu lhz lhzu lha lhau stw stwu stb stbu sth sthu lfs lfsu lfd lfdu stfs stfsu '
            'stfd stfdu lmw stmw psq_l psq_lu psq_st psq_stu'.split())
X_MEM = set('lwzx lwzux lbzx lbzux lhzx lhzux lhax lhaux stwx stwux stbx stbux sthx sthux lfsx lfsux lfdx lfdux '
            'stfsx stfsux stfdx stfdux stfiwx lhbrx lwbrx sthbrx stwbrx psq_lx psq_lux psq_stx psq_stux'.split())
UPDATE = {m for m in D_MEM | X_MEM if m.endswith('u') or m.endswith('ux')}
INT_LOAD = {m for m in D_MEM | X_MEM if m[0] == 'l' and not m.startswith('lf') and m != 'lmw'}
NO_GPR = set('cmp cmpi cmpl cmpli tw twi mtspr mtcrf mtmsr mtsr mtsrin mtfsf mtfsfi mtfsb0 mtfsb1 mcrf mcrxr mcrfs '
             'crand cror crxor crnand crnor creqv crandc crorc sync isync eieio dcbf dcbst dcbi dcbt dcbtst dcbz '
             'dcbz_l icbi tlbie tlbsync tlbia stwcx. ecowx stswi rfi sc'.split())
RA_W = set('ori oris xori xoris andi. andis. and or xor nand nor eqv andc orc extsb extsh cntlzw rlwinm rlwnm '
           'rlwimi slw srw sraw srawi'.split())
RD_W = set('add addc adde addze addme subf subfc subfe subfze subfme neg mullw mulhw mulhwu divw divwu mulli '
           'subfic addic addic. mfspr mftb mfcr mfmsr mfsr mfsrin lwarx eciwx'.split())
VOLATILE = [0] + list(range(3, 13))


def is_mmio(a):
    return (a & 0xFE000000) == 0xCC000000


def find_sda(dol):
    # __init_registers sets r2 and r13 with lis + ori (or addi) pairs early in the text.
    out, hi, n = {}, {}, 0
    for lo, top, _, _ in dol.text:
        for pc in range(lo, top, 4):
            n += 1
            if n > 0x1000 or len(out) == 2:
                return out
            w = dol.word(pc)
            op, d, a = w >> 26, rD(w), rA(w)
            if op == 15 and a == 0:
                hi[d] = (w & 0xFFFF) << 16
            elif op in (24, 14) and d == a and a in hi and a in (2, 13):
                out[a] = (hi[a] | (w & 0xFFFF)) if op == 24 else (hi[a] + simm(w)) & M32
    return out


def load_ptrvars(path):
    out = {}
    if path and os.path.exists(path):
        for line in open(path):
            f = line.rstrip('\n').split('\t')
            if re.fullmatch(r'[0-9a-f]{8}', f[0]):
                out[int(f[0], 16)] = int(f[1], 16)
    return out


class Track:
    """Constant GPR values inside one extended basic block, plus registers loaded from MMIO pointer variables."""

    def __init__(self, sda, ptrvars, restore=()):
        self.sda, self.ptrvars, self.restore = sda, ptrvars, restore
        self.reset()

    def reset(self):
        self.k = dict(self.sda)
        self.p = {}

    def kill(self, r):
        self.k.pop(r, None)
        self.p.pop(r, None)

    def setk(self, r, v):
        self.p.pop(r, None)
        if v is None:
            self.k.pop(r, None)
        else:
            self.k[r] = v & M32

    def ea(self, mn, w):
        """Static address of a memory access, or None. Also returns the pointer variable of a tainted base."""
        a = rA(w)
        upd = mn in UPDATE
        base = self.k.get(a) if (a or upd) else 0
        var = self.p.get(a) if a else None
        if mn in X_MEM:
            i = self.k.get(rB(w))
            if base is None or i is None:
                return None, var
            return (base + i) & M32, None
        disp = ext12(w) if mn.startswith('psq_') else simm(w)
        if base is None:
            return None, var
        return (base + disp) & M32, None

    def step(self, mn, w, ea, pc):
        d, a = rD(w), rA(w)
        if mn in ('addi', 'addis'):
            imm = simm(w) << 16 if mn == 'addis' else simm(w)
            pv = self.p.get(a) if a else None
            base = self.k.get(a) if a else 0
            self.setk(d, None if base is None else base + imm)
            if pv is not None:
                self.p[d] = pv
        elif mn in ('ori', 'oris', 'xori', 'xoris'):
            s = self.k.get(d)
            imm = (w & 0xFFFF) << (16 if mn.endswith('is') else 0)
            self.setk(a, None if s is None else (s | imm if mn[0] == 'o' else s ^ imm))
        elif mn == 'or' and d == rB(w):
            s, pv = self.k.get(d), self.p.get(d)
            self.setk(a, s)
            if pv is not None:
                self.p[a] = pv
        elif mn in D_MEM or mn in X_MEM:
            if mn in INT_LOAD:
                self.kill(d)
                if mn == 'lwz' and ea is not None and ea in self.ptrvars:
                    self.p[d] = ea
            if mn in UPDATE:
                self.setk(a, ea)
            if mn == 'lmw':
                for r in range(d, 32):
                    self.kill(r)
        elif mn in BRANCHES:
            if w & 1:
                # _restgpr_N reloads r14..r31 from the stack.
                restore = mn == 'b' and li_target(pc, w) in self.restore
                for r in VOLATILE + (list(range(14, 32)) if restore else []):
                    self.kill(r)
        elif mn == 'sc' or mn == 'lswi' or mn is None:
            self.k, self.p = {}, {}
        elif mn in NO_GPR or mn.startswith('f') or mn.startswith('ps_'):
            pass
        elif mn in RA_W:
            self.kill(a)
        elif mn in RD_W:
            self.kill(d)
        else:
            self.kill(d)
            self.kill(a)


IO_RX = re.compile(r'\bppc_(ld|st)(8|16|32|64)\(mem, ')
PSQ_RX = re.compile(r'\bppc_psq_(l|st)\(ctx, mem, ')


def io_body(body, ea):
    assert body[0].startswith('ea = ')
    out = ['ea = %s;' % lit(ea)]
    for b in body[1:]:
        out.append(PSQ_RX.sub(r'ppc_io_psq_\1(ctx, mem, ', IO_RX.sub(r'ppc_io_\1\2(mem, ', b)))
    return out


# ---------- functions ----------

class Lifter(V2Lifter):
    def __init__(self, dol, starts, names, jt, hooks, emit, opts, sda, ptrvars):
        super().__init__(dol, starts, names, jt, hooks)
        self.emitters, self.opts, self.sda, self.ptrvars = emit, opts, sda, ptrvars
        self.io_sites, self.ptr_sites = {}, {}
        self.restore = {a for a, n in names.items() if n.startswith('_restgpr')}


class Fn:
    def __init__(self, L, start):
        self.L, self.start = L, start
        self.insns, self.labels, self.dup, self.inl = {}, {start}, set(), set()
        self.jt, self.targets, self.tails = {}, set(), set()
        self.back_tail, self.ndup, self.inl_words = 0, 0, 0
        self.mid = []

    def can_enter(self, t):
        return t == self.start or t not in self.L.starts or t in self.dup or t in self.inl

    def walk(self, work):
        L, dol = self.L, self.L.dol
        while work:
            pc = work.pop()
            while pc not in self.insns:
                if not dol.is_text(pc):
                    break
                if not self.can_enter(pc):
                    if self.ndup >= DUP_CAP:
                        break
                    self.dup.add(pc)
                w = dol.word(pc)
                mn = decode(w)
                self.insns[pc] = (w, mn)
                if pc in self.dup:
                    self.ndup += 1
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

    def back_targets(self):
        out = set()
        for pc, (w, mn) in self.insns.items():
            if mn in ('b', 'bc') and not w & 1:
                t = li_target(pc, w) if mn == 'b' else bd_target(pc, w)
                if t not in self.insns and self.start <= t < pc and t in self.L.starts:
                    out.add(t)
        return out

    def discover(self):
        self.walk([self.start])
        # A branch back to a start inside this body's range becomes a goto into a copy of that code.
        while self.L.opts.self_goto:
            new = self.back_targets() - self.inl
            if not new:
                break
            n0 = len(self.insns)
            self.inl |= new
            self.labels |= new
            self.walk(sorted(new))
            self.inl_words += len(self.insns) - n0
        for pc, (w, mn) in self.insns.items():
            t = None
            if mn == 'b':
                t = li_target(pc, w)
            elif mn == 'bc':
                t = bd_target(pc, w)
            if t is not None and (w & 1 or t not in self.insns):
                self.targets.add(t)
                if not w & 1:
                    self.tails.add(t)
                    if self.start <= t < pc:
                        self.back_tail += 1
            for t in self.jt.get(pc, ()):
                if t not in self.insns:
                    self.targets.add(t)
                    self.tails.add(t)
            if not terminal(w, mn) and pc + 4 not in self.insns:
                self.targets.add(pc + 4)
                self.tails.add(pc + 4)
        return self

    def succs(self, pc, w, mn):
        out = []
        if mn in ('b', 'bc') and not w & 1:
            t = li_target(pc, w) if mn == 'b' else bd_target(pc, w)
            if t in self.insns:
                out.append(t)
        out += [t for t in self.jt.get(pc, ()) if t in self.insns]
        if not terminal(w, mn) and pc + 4 in self.insns:
            out.append(pc + 4)
        return out

    def flow(self, entries):
        # Forward constant propagation over the body. Entries and hooked pcs start from the r2/r13 state only.
        L = self.L
        tr = Track(L.sda, L.ptrvars, L.restore)
        IN = {e: (dict(L.sda), {}) for e in entries if e in self.insns}
        work = sorted(IN)
        while work:
            pc = work.pop()
            w, mn = self.insns[pc]
            tr.k, tr.p = dict(IN[pc][0]), dict(IN[pc][1])
            ea = tr.ea(mn, w)[0] if mn in D_MEM or mn in X_MEM else None
            tr.step(mn, w, ea, pc)
            if pc in L.midhooks:
                tr.reset()
            for t in self.succs(pc, w, mn):
                if t in L.midhooks:
                    k, q = dict(L.sda), {}
                else:
                    k, q = tr.k, tr.p
                old = IN.get(t)
                if old is None:
                    IN[t] = (dict(k), dict(q))
                    work.append(t)
                    continue
                nk = {r: v for r, v in old[0].items() if k.get(r) == v}
                nq = {r: v for r, v in old[1].items() if q.get(r) == v}
                if nk != old[0] or nq != old[1]:
                    IN[t] = (nk, nq)
                    work.append(t)
        return IN

    def call(self, t):
        if t == self.start:
            return 'ppc_interpose(fn_%08x)(ctx, mem);' % t
        if t in self.L.callable:
            return 'fn_%08x(ctx, mem);' % t
        return 'ppc_call(ctx, mem, %s);' % lit(t)

    def go(self, t):
        if t in self.inl:
            # A self tail call turned into a loop still counts as a call for the interrupt poll.
            return '{ PPC_ENTRY_POLL(); goto L_%08x; }' % t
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
                    '    uint32_t ea = 0; (void)ea;', '    PPC_ENTRY_POLL();']
            if mids:
                out.append('    switch (entry) { %s default: break; }'
                           % ' '.join('case %s: goto L_%08x;' % (lit(m), m) for m in mids))
        else:
            out += ['PPC_WEAK void fn_%08x(ppc_ctx *ctx, uint8_t *mem)' % a0, '{', '    uint32_t ea = 0; (void)ea;',
                    '    PPC_ENTRY_POLL();']
        addrs = sorted(self.insns)
        if addrs[0] != a0:
            out.append('    goto L_%08x;' % a0)
        lbl = self.labels | set(mids)
        tr = Track(L.sda, L.ptrvars, L.restore)
        IN = self.flow([a0] + mids + sorted(set(L.midhooks) & set(self.insns))) if L.opts.mmio_scope == 'function' else None
        prev = None
        for pc in addrs:
            w, mn = self.insns[pc]
            hooks = L.midhooks.get(pc, ())
            if IN is not None:
                st = IN.get(pc, ({}, {}))
                tr.k, tr.p = dict(st[0]), dict(st[1])
            elif pc in lbl or prev is None or prev != pc - 4 or terminal(*self.insns[prev]) or hooks:
                tr.reset()
            prev = pc
            if pc in lbl:
                out.append('L_%08x:' % pc)
            if comments:
                c = cs_name(pc, w)
                out.append('    // %08x %s %s' % (pc, c[0] or '.word', c[1]))
            ea = None
            if mn is None:
                body = ['ppc_unknown(ctx, mem, %s, %s); return;' % (lit(pc), lit(w))]
            elif mn == 'rfi':
                body = ['ppc_rfi(ctx, mem, %s); return;' % lit(pc)]
            elif mn in BRANCHES:
                body = self.emit_branch(pc, w, mn)
            else:
                body = L.emitters[mn](pc, w)
                if mn in ('tw', 'twi') and rD(w) == 31:
                    body = body + ['return;']
                if mn in D_MEM or mn in X_MEM:
                    ea, var = tr.ea(mn, w)
                    if ea is not None and is_mmio(ea) and L.opts.mmio_static:
                        body = io_body(body, ea)
                        L.io_sites.setdefault(pc, (a0, ea, mn))
                    elif ea is None and var is not None:
                        L.ptr_sites.setdefault(pc, (a0, var, mn))
            tr.step(mn, w, ea, pc)
            cont = []
            if not terminal(w, mn) and pc + 4 not in self.insns or hooks and pc + 4 not in self.insns:
                cont = ['%s return;' % self.call(pc + 4)]
            if hooks:
                calls = ' '.join('skip |= %s(ctx, mem, %s);' % (h, lit(pc)) for h in hooks)
                out.append('    { int skip = 0; %s if (!skip) {' % calls)
                out += ['        ' + b for b in body]
                out.append('    } }')
                out += ['    ' + b for b in cont]
                tr.reset()
            else:
                out += ['    ' + b for b in body + cont]
        out.append('}')
        if wrapped:
            if a0 in L.replace:
                out.append('void fn_%08x_orig(ppc_ctx *ctx, uint8_t *mem) { body_%08x(ctx, mem, %s); }'
                           % (a0, a0, lit(a0)))
            for e in [a0] + mids:
                out.append('PPC_WEAK void fn_%08x(ppc_ctx *ctx, uint8_t *mem) { body_%08x(ctx, mem, %s); }'
                           % (e, a0, lit(e)))
        return out


def tail_chains(funcs, entries):
    """Tail-call graph over bodies: strongly connected parts and the longest acyclic chain."""
    g = {a: sorted({entries[t] for t in f.tails if t in entries}) for a, f in funcs.items()}
    index, low, onst, st, comp, n = {}, {}, set(), [], {}, [0]
    sccs = []
    for root in sorted(g):
        if root in index:
            continue
        stack = [(root, 0)]
        index[root] = low[root] = n[0]
        n[0] += 1
        st.append(root)
        onst.add(root)
        while stack:
            v, i = stack[-1]
            if i < len(g[v]):
                stack[-1] = (v, i + 1)
                u = g[v][i]
                if u not in index:
                    index[u] = low[u] = n[0]
                    n[0] += 1
                    st.append(u)
                    onst.add(u)
                    stack.append((u, 0))
                elif u in onst:
                    low[v] = min(low[v], index[u])
            else:
                stack.pop()
                if stack:
                    low[stack[-1][0]] = min(low[stack[-1][0]], low[v])
                if low[v] == index[v]:
                    c = []
                    while True:
                        u = st.pop()
                        onst.discard(u)
                        comp[u] = len(sccs)
                        c.append(u)
                        if u == v:
                            break
                    sccs.append(c)
    cyc = [c for c in sccs if len(c) > 1 or c[0] in g[c[0]]]
    # Tarjan emits components in reverse topological order, so successors are done first.
    best, nxt = [0] * len(sccs), [None] * len(sccs)
    for ci, c in enumerate(sccs):
        for v in c:
            for u in g[v]:
                cu = comp[u]
                if cu != ci and best[cu] + 1 > best[ci]:
                    best[ci], nxt[ci] = best[cu] + 1, (v, cu)
    top = max(range(len(sccs)), key=lambda i: best[i]) if sccs else None
    chain, ci = [], top
    while ci is not None and nxt[ci] is not None:
        v, cu = nxt[ci]
        chain.append(v)
        ci = cu
    if ci is not None:
        chain.append(sccs[ci][0])
    edges = sum(len(v) for v in g.values())
    return {'tail_edges': edges, 'tail_cycles': len(cyc), 'tail_cycle_sizes': sorted((len(c) for c in cyc), reverse=True),
            'tail_cycle_members': sorted('%08x' % v for c in cyc for v in c),
            'longest_tail_chain': best[top] if top is not None else 0,
            'longest_tail_chain_path': ['%08x' % v for v in chain]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dol', required=True)
    ap.add_argument('--starts', choices=('inventory', 'funcs'), default='inventory')
    ap.add_argument('--names-tsv', default=DEF_NAMES)
    ap.add_argument('--funcs', default='', help='lift only these hex starts (with --closure for callees)')
    ap.add_argument('--closure', action='store_true')
    ap.add_argument('--no-switch-entries', action='store_true')
    ap.add_argument('--hooks', default=os.path.join(HERE, 'hooks.txt'))
    ap.add_argument('--fpu', choices=('gekko', 'v2'), default='gekko', help='v2: the exact-division FPU of v2')
    ap.add_argument('--no-mmio-static', dest='mmio_static', action='store_false')
    ap.add_argument('--mmio-scope', choices=('function', 'block'), default='function',
                    help='constant bases: propagated over the whole body, or inside one extended basic block')
    ap.add_argument('--no-self-goto', dest='self_goto', action='store_false')
    ap.add_argument('--mmio-ptrvars', default=os.path.join(DATA, 'mmio_ptrvars.tsv'))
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
    starts = sorted(set(a for a in starts if dol.is_text(a)))
    jt = load_jt(os.path.join(INV, 'jumptables.tsv'))
    emit = dict(EMIT)
    if args.fpu == 'gekko':
        emit.update(FPU3)
    L = Lifter(dol, starts, names, jt, load_hooks(args.hooks), emit, args, find_sda(dol), load_ptrvars(args.mmio_ptrvars))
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
                fh.write('// %s: generated by ppc2c_v3.py\n'
                         '#include "ppc_ctx.h"\n#include "ppc_v3.h"\n#include "funcs.h"\n\n' % fn)
                fh.write('\n'.join(chunk) + '\n')
            chunk = []

    hooknames = sorted({h for hs in L.midhooks.values() for h in hs})
    with open(os.path.join(args.out, 'funcs.h'), 'w') as fh:
        fh.write('// funcs.h: prototypes of the lifted functions and mod hooks\n'
                 '// SPDX-License-Identifier: GPL-3.0-or-later\n#pragma once\n#include "ppc_ctx.h"\n#include "ppc_v3.h"\n'
                 '#define PPC_WEAK __attribute__((weak))\n')
        for e in sorted(entries):
            fh.write('void fn_%08x(ppc_ctx *ctx, uint8_t *mem);\n' % e)
        for a in sorted(L.replace & set(funcs)):
            fh.write('void fn_%08x_orig(ppc_ctx *ctx, uint8_t *mem);\n' % a)
        for h in hooknames:
            fh.write('int %s(ppc_ctx *ctx, uint8_t *mem, uint32_t pc);\n' % h)
    with open(os.path.join(args.out, 'lookup.c'), 'w') as fh:
        fh.write('// lookup.c: guest address to lifted function dispatch\n// SPDX-License-Identifier: GPL-3.0-or-later\n'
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
    with open(os.path.join(args.out, 'mmio_static.tsv'), 'w') as fh:
        fh.write('pc\tfunc\taddr\top\n')
        for pc in sorted(L.io_sites):
            a, ea, mn = L.io_sites[pc]
            fh.write('%08x\t%08x\t%08x\t%s\n' % (pc, a, ea, mn))
    with open(os.path.join(args.out, 'mmio_ptr.tsv'), 'w') as fh:
        fh.write('pc\tfunc\tvar\tvalue\top\n')
        for pc in sorted(L.ptr_sites):
            a, var, mn = L.ptr_sites[pc]
            fh.write('%08x\t%08x\t%08x\t%08x\t%s\n' % (pc, a, var, L.ptrvars[var], mn))

    used = {pc for f in funcs.values() for pc in f.jt}
    allmid = set(entries) - set(funcs)
    stats = {'functions': len(funcs), 'standalone_mid_functions': len(standalone), 'mid_entries': len(allmid),
             'dispatch_entries': len(entries), 'instructions': nins, 'unknown': unknown, 'dup_words': ndup,
             'switches_emitted': len(used), 'self_goto_funcs': sum(1 for f in funcs.values() if f.inl),
             'self_goto_words': sum(f.inl_words for f in funcs.values()),
             'tail_back_edges': sum(f.back_tail for f in funcs.values()),
             'mmio_scope': args.mmio_scope, 'mmio_static_sites': len(L.io_sites), 'mmio_ptr_sites': len(L.ptr_sites),
             'mid_hooks': len(L.midhooks), 'fpu': args.fpu, 'sda': {'r%d' % k: '%08x' % v for k, v in L.sda.items()}}
    stats.update(tail_chains(funcs, entries))
    stats.update({'self_goto': sorted('%08x' % a for a, f in funcs.items() if f.inl),
                  'back_tail_funcs': sorted('%08x' % a for a, f in funcs.items() if f.back_tail),
                  'files': files, 'standalone': sorted('%08x' % a for a in standalone), 'per_func': per})
    with open(os.path.join(args.out, 'stats.json'), 'w') as fh:
        json.dump(stats, fh, indent=1)
    print(' '.join('%s %s' % (k, v) for k, v in stats.items()
                   if not isinstance(v, (list, dict)) or k in ('sda', 'tail_cycle_sizes')))


if __name__ == '__main__':
    main()
