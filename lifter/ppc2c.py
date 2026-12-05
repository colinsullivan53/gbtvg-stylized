#!/usr/bin/env python3
# ppc2c.py: static lifter from Gekko PowerPC (Wii main.dol) to C
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import bisect
import collections
import json
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data')
DEF_FUNCS = os.path.join(DATA, 'funcs.tsv')
DEF_NAMES = os.path.join(DATA, 'names.tsv')


class Dol:
    def __init__(self, path):
        d = open(path, 'rb').read()
        off = struct.unpack('>18I', d[0:72])
        addr = struct.unpack('>18I', d[72:144])
        size = struct.unpack('>18I', d[144:216])
        self.secs = [(addr[i], addr[i] + size[i], off[i], i < 7) for i in range(18) if size[i]]
        self.text = [s for s in self.secs if s[3]]
        self.data = d

    def word(self, a):
        for lo, hi, off, _ in self.secs:
            if lo <= a < hi:
                return struct.unpack_from('>I', self.data, off + a - lo)[0]
        return None

    def is_text(self, a):
        return any(lo <= a < hi for lo, hi, _, _ in self.text)


# Decoder table: mnemonic, primary opcode, xo kind, xo value.
# Kinds: x10 = bits 1..10, x9 = bits 1..9 (XO form, OE masked), a5 = bits 1..5, x6 = bits 1..6.
TABLE = """
twi 3 | mulli 7 | subfic 8 | cmpli 10 | cmpi 11 | addic 12 | addic. 13 | addi 14 | addis 15
bc 16 | sc 17 | b 18 | rlwimi 20 | rlwinm 21 | rlwnm 23 | ori 24 | oris 25 | xori 26 | xoris 27
andi. 28 | andis. 29 | lwz 32 | lwzu 33 | lbz 34 | lbzu 35 | stw 36 | stwu 37 | stb 38 | stbu 39
lhz 40 | lhzu 41 | lha 42 | lhau 43 | sth 44 | sthu 45 | lmw 46 | stmw 47 | lfs 48 | lfsu 49
lfd 50 | lfdu 51 | stfs 52 | stfsu 53 | stfd 54 | stfdu 55 | psq_l 56 | psq_lu 57 | psq_st 60 | psq_stu 61
mcrf 19 x10 0 | bclr 19 x10 16 | crnor 19 x10 33 | rfi 19 x10 50 | crandc 19 x10 129 | isync 19 x10 150
crxor 19 x10 193 | crnand 19 x10 225 | crand 19 x10 257 | creqv 19 x10 289 | crorc 19 x10 417
cror 19 x10 449 | bcctr 19 x10 528
cmp 31 x10 0 | tw 31 x10 4 | subfc 31 x9 8 | addc 31 x9 10 | mulhwu 31 x9 11 | mfcr 31 x10 19
lwarx 31 x10 20 | lwzx 31 x10 23 | slw 31 x10 24 | cntlzw 31 x10 26 | and 31 x10 28 | cmpl 31 x10 32
subf 31 x9 40 | dcbst 31 x10 54 | lwzux 31 x10 55 | andc 31 x10 60 | mulhw 31 x9 75 | mfmsr 31 x10 83
dcbf 31 x10 86 | lbzx 31 x10 87 | neg 31 x9 104 | lbzux 31 x10 119 | nor 31 x10 124 | subfe 31 x9 136
adde 31 x9 138 | mtcrf 31 x10 144 | mtmsr 31 x10 146 | stwcx. 31 x10 150 | stwx 31 x10 151
stwux 31 x10 183 | subfze 31 x9 200 | addze 31 x9 202 | mtsr 31 x10 210 | stbx 31 x10 215
subfme 31 x9 232 | addme 31 x9 234 | mullw 31 x9 235 | mtsrin 31 x10 242 | dcbtst 31 x10 246
stbux 31 x10 247 | add 31 x9 266 | dcbt 31 x10 278 | lhzx 31 x10 279 | eqv 31 x10 284 | tlbie 31 x10 306
eciwx 31 x10 310 | lhzux 31 x10 311 | xor 31 x10 316 | mfspr 31 x10 339 | lhax 31 x10 343
tlbia 31 x10 370 | mftb 31 x10 371 | lhaux 31 x10 375 | sthx 31 x10 407 | orc 31 x10 412
ecowx 31 x10 438 | sthux 31 x10 439 | or 31 x10 444 | divwu 31 x9 459 | mtspr 31 x10 467
dcbi 31 x10 470 | nand 31 x10 476 | divw 31 x9 491 | mcrxr 31 x10 512 | lswx 31 x10 533
lwbrx 31 x10 534 | lfsx 31 x10 535 | srw 31 x10 536 | tlbsync 31 x10 566 | lfsux 31 x10 567
mfsr 31 x10 595 | lswi 31 x10 597 | sync 31 x10 598 | lfdx 31 x10 599 | lfdux 31 x10 631
mfsrin 31 x10 659 | stswx 31 x10 661 | stwbrx 31 x10 662 | stfsx 31 x10 663 | stfsux 31 x10 695
stswi 31 x10 725 | stfdx 31 x10 727 | stfdux 31 x10 759 | lhbrx 31 x10 790 | sraw 31 x10 792
srawi 31 x10 824 | eieio 31 x10 854 | sthbrx 31 x10 918 | extsh 31 x10 922 | extsb 31 x10 954
icbi 31 x10 982 | stfiwx 31 x10 983 | dcbz 31 x10 1014
fdivs 59 a5 18 | fsubs 59 a5 20 | fadds 59 a5 21 | fsqrts 59 a5 22 | fres 59 a5 24 | fmuls 59 a5 25
fmsubs 59 a5 28 | fmadds 59 a5 29 | fnmsubs 59 a5 30 | fnmadds 59 a5 31
fdiv 63 a5 18 | fsub 63 a5 20 | fadd 63 a5 21 | fsqrt 63 a5 22 | fsel 63 a5 23 | fmul 63 a5 25
frsqrte 63 a5 26 | fmsub 63 a5 28 | fmadd 63 a5 29 | fnmsub 63 a5 30 | fnmadd 63 a5 31
fcmpu 63 x10 0 | frsp 63 x10 12 | fctiw 63 x10 14 | fctiwz 63 x10 15 | fcmpo 63 x10 32
mtfsb1 63 x10 38 | fneg 63 x10 40 | mcrfs 63 x10 64 | mtfsb0 63 x10 70 | fmr 63 x10 72
mtfsfi 63 x10 134 | fnabs 63 x10 136 | fabs 63 x10 264 | mffs 63 x10 583 | mtfsf 63 x10 711
psq_lx 4 x6 6 | psq_stx 4 x6 7 | psq_lux 4 x6 38 | psq_stux 4 x6 39
ps_sum0 4 a5 10 | ps_sum1 4 a5 11 | ps_muls0 4 a5 12 | ps_muls1 4 a5 13 | ps_madds0 4 a5 14
ps_madds1 4 a5 15 | ps_div 4 a5 18 | ps_sub 4 a5 20 | ps_add 4 a5 21 | ps_sel 4 a5 23 | ps_res 4 a5 24
ps_mul 4 a5 25 | ps_rsqrte 4 a5 26 | ps_msub 4 a5 28 | ps_madd 4 a5 29 | ps_nmsub 4 a5 30 | ps_nmadd 4 a5 31
ps_cmpu0 4 x10 0 | ps_cmpo0 4 x10 32 | ps_neg 4 x10 40 | ps_cmpu1 4 x10 64 | ps_mr 4 x10 72
ps_cmpo1 4 x10 96 | ps_nabs 4 x10 136 | ps_abs 4 x10 264 | ps_merge00 4 x10 528 | ps_merge01 4 x10 560
ps_merge10 4 x10 592 | ps_merge11 4 x10 624 | dcbz_l 4 x10 1014
"""

KIND_ORDER = ('x6', 'a5', 'x10', 'x9')
XO_FN = {'x10': lambda w: (w >> 1) & 0x3FF, 'x9': lambda w: (w >> 1) & 0x1FF,
         'a5': lambda w: (w >> 1) & 0x1F, 'x6': lambda w: (w >> 1) & 0x3F}


def build_table(text):
    prim, ext = {}, collections.defaultdict(dict)
    for row in text.replace('\n', '|').split('|'):
        f = row.split()
        if not f:
            continue
        if len(f) == 2:
            prim[int(f[1])] = f[0]
        else:
            ext[(int(f[1]), f[2])][int(f[3])] = f[0]
    return prim, ext


PRIM, EXT = build_table(TABLE)


def decode(w):
    op = w >> 26
    if op in PRIM:
        return PRIM[op]
    for k in KIND_ORDER:
        t = EXT.get((op, k))
        if t is not None:
            mn = t.get(XO_FN[k](w))
            if mn is not None:
                return mn
    return None


def rD(w): return (w >> 21) & 31
def rA(w): return (w >> 16) & 31
def rB(w): return (w >> 11) & 31
def rC(w): return (w >> 6) & 31
def simm(w): return (w & 0xFFFF) - ((w & 0x8000) << 1)
def uimm(w): return w & 0xFFFF
def lit(v): return '0x%Xu' % (v & 0xFFFFFFFF)
def ra0(w): return '0u' if rA(w) == 0 else 'R(%d)' % rA(w)


def bmask(mb, me):
    m, i = 0, mb
    while True:
        m |= 1 << (31 - i)
        if i == me:
            return m
        i = (i + 1) & 31


def ext12(w): return (w & 0xFFF) - ((w & 0x800) << 1)


def bd_target(pc, w):
    d = (w & 0xFFFC) - ((w & 0x8000) << 1)
    return (d if w & 2 else pc + d) & 0xFFFFFFFF


def li_target(pc, w):
    d = (w & 0x3FFFFFC) - ((w & 0x2000000) << 1)
    return (d if w & 2 else pc + d) & 0xFFFFFFFF


def crf_of(w): return (w >> 23) & 7


def spr_of(w): return ((w >> 16) & 31) | (((w >> 11) & 31) << 5)


# ---------- integer and memory emitters (pure functions of the word) ----------

def rc0(w, reg):
    return ['ppc_cr0(ctx, R(%d));' % reg] if w & 1 else []


def adder(x, y, z, setca, oe_ok=True):
    # Every add/subtract form is x + y + z with carry-in z.
    def em(pc, w):
        a, b, d = rA(w), rB(w), rD(w)
        X = x.replace('A', 'R(%d)' % a).replace('B', 'R(%d)' % b).replace('I', lit(simm(w)))
        Y = y.replace('A', 'R(%d)' % a).replace('B', 'R(%d)' % b).replace('I', lit(simm(w)))
        Z = z
        oe = oe_ok and (w >> 10) & 1
        s = ['{ uint32_t x = %s, y = %s; uint64_t s = (uint64_t)x + y + %s; uint32_t r = (uint32_t)s;' % (X, Y, Z)]
        if setca:
            s.append('  ctx->ca = (uint8_t)(s >> 32);')
        if oe:
            s.append('  ctx->ov = ((x ^ r) & (y ^ r)) >> 31; ctx->so |= ctx->ov;')
        s.append('  R(%d) = r; }' % d)
        return s
    return em


def em_addic_dot(pc, w):
    return adder('A', 'I', '0', True, False)(pc, w) + ['ppc_cr0(ctx, R(%d));' % rD(w)]


def em_xo_rc(base):
    def em(pc, w):
        return base(pc, w) + rc0(w, rD(w))
    return em


def logic(expr, imm=False, rc_force=False):
    def em(pc, w):
        s, a, b = rD(w), rA(w), rB(w)
        e = expr.replace('S', 'R(%d)' % s).replace('B', 'R(%d)' % b).replace('U', lit(uimm(w)))
        out = ['R(%d) = %s;' % (a, e)]
        if rc_force or (not imm and w & 1):
            out.append('ppc_cr0(ctx, R(%d));' % a)
        return out
    return em


def em_rlwinm(pc, w):
    s, a, sh, mb, me = rD(w), rA(w), rB(w), rC(w), (w >> 1) & 31
    src = 'R(%d)' % s if sh == 0 else 'ppc_rotl(R(%d), %d)' % (s, sh)
    return ['R(%d) = %s & %s;' % (a, src, lit(bmask(mb, me)))] + rc0(w, a)


def em_rlwnm(pc, w):
    s, a, b, mb, me = rD(w), rA(w), rB(w), rC(w), (w >> 1) & 31
    return ['R(%d) = ppc_rotl(R(%d), R(%d)) & %s;' % (a, s, b, lit(bmask(mb, me)))] + rc0(w, a)


def em_rlwimi(pc, w):
    s, a, sh, mb, me = rD(w), rA(w), rB(w), rC(w), (w >> 1) & 31
    m = bmask(mb, me)
    return ['R(%d) = (ppc_rotl(R(%d), %d) & %s) | (R(%d) & %s);' % (a, s, sh, lit(m), a, lit(~m))] + rc0(w, a)


def em_cmp(signed, imm):
    def em(pc, w):
        f, a = crf_of(w), rA(w)
        if imm:
            rhs = '%d' % simm(w) if signed else lit(uimm(w))
        else:
            rhs = 'R(%d)' % rB(w)
        fn = 'ppc_cmps' if signed else 'ppc_cmpu'
        cast = '(int32_t)' if signed else ''
        return ['%s(ctx, %d, %sR(%d), %s%s);' % (fn, f, cast, a, cast, rhs)]
    return em


LOADS = {'b': 'ppc_ld8(mem, ea)', 'h': 'ppc_ld16(mem, ea)', 'ha': '(uint32_t)(int16_t)ppc_ld16(mem, ea)',
         'w': 'ppc_ld32(mem, ea)', 'hbr': '__builtin_bswap16(ppc_ld16(mem, ea))',
         'wbr': '__builtin_bswap32(ppc_ld32(mem, ea))'}
STORES = {'b': 'ppc_st8(mem, ea, (uint8_t)R(%d));', 'h': 'ppc_st16(mem, ea, (uint16_t)R(%d));',
          'w': 'ppc_st32(mem, ea, R(%d));', 'hbr': 'ppc_st16(mem, ea, __builtin_bswap16((uint16_t)R(%d)));',
          'wbr': 'ppc_st32(mem, ea, __builtin_bswap32(R(%d)));',
          'fs': 'ppc_st32(mem, ea, ppc_f2u((float)PS0(%d)));', 'fd': 'ppc_st64(mem, ea, ppc_d2u(PS0(%d)));',
          'fiw': 'ppc_st32(mem, ea, (uint32_t)ppc_d2u(PS0(%d)));'}


def ea_expr(w, upd, idx):
    base = 'R(%d)' % rA(w) if upd else ra0(w)
    return '%s + R(%d)' % (base, rB(w)) if idx else '%s + %s' % (base, lit(simm(w)))


def mem_op(kind, store=False, upd=False, idx=False):
    def em(pc, w):
        d = rD(w)
        out = ['ea = %s;' % ea_expr(w, upd, idx)]
        if store:
            out.append(STORES[kind] % d)
        elif kind == 'fs':
            out.append('PS0(%d) = PS1(%d) = (double)ppc_u2f(ppc_ld32(mem, ea));' % (d, d))
        elif kind == 'fd':
            out.append('PS0(%d) = ppc_u2d(ppc_ld64(mem, ea));' % d)
        else:
            out.append('R(%d) = %s;' % (d, LOADS[kind]))
        if upd:
            out.append('R(%d) = ea;' % rA(w))
        return out
    return em


def em_lmw(pc, w):
    out = ['ea = %s;' % ea_expr(w, False, False)]
    for i, r in enumerate(range(rD(w), 32)):
        out.append('R(%d) = ppc_ld32(mem, ea + %d);' % (r, 4 * i))
    return out


def em_stmw(pc, w):
    out = ['ea = %s;' % ea_expr(w, False, False)]
    for i, r in enumerate(range(rD(w), 32)):
        out.append('ppc_st32(mem, ea + %d, R(%d));' % (4 * i, r))
    return out


def em_lswi(store):
    def em(pc, w):
        nb = rB(w) or 32
        fn = 'ppc_stswi' if store else 'ppc_lswi'
        return ['ea = %s;' % ra0(w), '%s(ctx, mem, %d, ea, %d);' % (fn, rD(w), nb)]
    return em


def em_shift(op):
    def em(pc, w):
        s, a, b = rD(w), rA(w), rB(w)
        if op == 'sraw':
            out = ['R(%d) = ppc_sraw(ctx, R(%d), R(%d) & 63);' % (a, s, b)]
        elif op == 'srawi':
            out = ['R(%d) = ppc_sraw(ctx, R(%d), %d);' % (a, s, b)]
        else:
            sym = '<<' if op == 'slw' else '>>'
            out = ['{ uint32_t n = R(%d) & 63; R(%d) = n > 31 ? 0 : R(%d) %s n; }' % (b, a, s, sym)]
        return out + rc0(w, a)
    return em


def em_mul(kind):
    def em(pc, w):
        d, a, b = rD(w), rA(w), rB(w)
        if kind == 'mulli':
            return ['R(%d) = R(%d) * %s;' % (d, a, lit(simm(w)))]
        if kind == 'mullw':
            out = []
            if (w >> 10) & 1:
                out.append('{ int64_t p = (int64_t)(int32_t)R(%d) * (int32_t)R(%d); ctx->ov = p != (int32_t)p; ctx->so |= ctx->ov; }' % (a, b))
            out.append('R(%d) = R(%d) * R(%d);' % (d, a, b))
        elif kind == 'mulhw':
            out = ['R(%d) = (uint32_t)(((int64_t)(int32_t)R(%d) * (int32_t)R(%d)) >> 32);' % (d, a, b)]
        elif kind == 'mulhwu':
            out = ['R(%d) = (uint32_t)(((uint64_t)R(%d) * R(%d)) >> 32);' % (d, a, b)]
        else:
            out = []
            if (w >> 10) & 1:
                bad = 'R(%d) == 0' % b + (' || (R(%d) == 0x80000000u && R(%d) == 0xFFFFFFFFu)' % (a, b) if kind == 'divw' else '')
                out.append('ctx->ov = %s; ctx->so |= ctx->ov;' % bad)
            out.append('R(%d) = ppc_%s(R(%d), R(%d));' % (d, kind, a, b))
        return out + rc0(w, d)
    return em


def em_mfspr(pc, w):
    n, d = spr_of(w), rD(w)
    src = {1: 'ppc_get_xer(ctx)', 8: 'ctx->lr', 9: 'ctx->ctr'}.get(n)
    if src is None:
        src = 'ctx->gqr[%d]' % (n - 912) if 912 <= n <= 919 else 'ctx->spr[%d]' % n
    return ['R(%d) = %s;' % (d, src)]


def em_mtspr(pc, w):
    n, s = spr_of(w), rD(w)
    if n == 1:
        return ['ppc_set_xer(ctx, R(%d));' % s]
    dst = {8: 'ctx->lr', 9: 'ctx->ctr'}.get(n)
    if dst is None:
        dst = 'ctx->gqr[%d]' % (n - 912) if 912 <= n <= 919 else 'ctx->spr[%d]' % n
    return ['%s = R(%d);' % (dst, s)]


def em_mftb(pc, w):
    n = spr_of(w)
    return ['R(%d) = (uint32_t)(ppc_timebase(ctx) >> %d);' % (rD(w), 32 if n == 269 else 0)]


def em_tw(imm):
    def em(pc, w):
        to = rD(w)
        if to == 31:
            return ['ppc_trap(ctx, mem, %s);' % lit(pc)]
        rhs = lit(simm(w)) if imm else 'R(%d)' % rB(w)
        return ['if (ppc_tw_cond(%d, R(%d), %s)) ppc_trap(ctx, mem, %s);' % (to, rA(w), rhs, lit(pc))]
    return em


def em_cr(op):
    def em(pc, w):
        d, a, b = rD(w), rA(w), rB(w)
        A, B = 'ppc_crbit(ctx, %d)' % a, 'ppc_crbit(ctx, %d)' % b
        e = {'crand': '%s & %s', 'cror': '%s | %s', 'crxor': '%s ^ %s', 'crnand': '!(%s & %s)',
             'crnor': '!(%s | %s)', 'creqv': '!(%s ^ %s)', 'crandc': '%s & !%s', 'crorc': '%s | !%s'}[op] % (A, B)
        return ['ppc_setcrbit(ctx, %d, %s);' % (d, e)]
    return em


def nop(pc, w):
    return ['/* no-op on a single core without caches */']


def mtfsf_mask(fm):
    return sum(0xF << (28 - 4 * i) for i in range(8) if fm & (0x80 >> i))


# ---------- floating point and paired singles ----------

def fpa(expr, single, ps=False, fill=True):
    # a, b, c are frA, frB, frC ps0 (or each slot for paired singles).
    def em(pc, w):
        d, a, b, c = rD(w), rA(w), rB(w), rC(w)

        def sub(slot):
            regs = {'a': a, 'b': b, 'c': c}
            return re.sub(r'\b[abc]\b', lambda m: 'PS%d(%d)' % (slot, regs[m.group(0)]), expr)
        if ps:
            e0, e1 = sub(0), sub(1)
            if single:
                e0, e1 = 'ppc_rs(%s)' % e0, 'ppc_rs(%s)' % e1
            out = ['{ double t0 = %s, t1 = %s; PS0(%d) = t0; PS1(%d) = t1; }' % (e0, e1, d, d)]
        else:
            e = sub(0)
            if single:
                out = ['{ double t = ppc_rs(%s); PS0(%d) = PS1(%d) = t; }' % (e, d, d)]
            else:
                out = ['PS0(%d) = %s;' % (d, e)]
        if w & 1:
            out.append('ppc_cr1(ctx);')
        return out
    return em


def psx(e0, e1, single=True):
    # Paired single with explicit slot expressions: A0 A1 B0 B1 C0 C1.
    def em(pc, w):
        d, a, b, c = rD(w), rA(w), rB(w), rC(w)

        def sub(e):
            for k, v in (('A0', 'PS0(%d)' % a), ('A1', 'PS1(%d)' % a), ('B0', 'PS0(%d)' % b),
                         ('B1', 'PS1(%d)' % b), ('C0', 'PS0(%d)' % c), ('C1', 'PS1(%d)' % c)):
                e = e.replace(k, v)
            return 'ppc_rs(%s)' % e if single else e
        out = ['{ double t0 = %s, t1 = %s; PS0(%d) = t0; PS1(%d) = t1; }' % (sub(e0), sub(e1), d, d)]
        if w & 1:
            out.append('ppc_cr1(ctx);')
        return out
    return em


def em_fcmp(slot):
    def em(pc, w):
        return ['ppc_fcmp(ctx, %d, PS%d(%d), PS%d(%d));' % (crf_of(w), slot, rA(w), slot, rB(w))]
    return em


def em_psq(store, upd, idx):
    def em(pc, w):
        if idx:
            wb, i = (w >> 10) & 1, (w >> 7) & 7
            base = 'R(%d)' % rA(w) if upd else ra0(w)
            ea = '%s + R(%d)' % (base, rB(w))
        else:
            wb, i = (w >> 15) & 1, (w >> 12) & 7
            base = 'R(%d)' % rA(w) if upd else ra0(w)
            ea = '%s + %s' % (base, lit(ext12(w)))
        fn = 'ppc_psq_st' if store else 'ppc_psq_l'
        out = ['ea = %s;' % ea, '%s(ctx, mem, %d, ea, %d, %d);' % (fn, rD(w), wb, i)]
        if upd:
            out.append('R(%d) = ea;' % rA(w))
        return out
    return em


def fx(fmt):
    # Simple X-form FP op: D, B are frD, frB numbers.
    def em(pc, w):
        out = [fmt.replace('D', str(rD(w))).replace('B', str(rB(w)))]
        if w & 1:
            out.append('ppc_cr1(ctx);')
        return out
    return em


EMIT = {
    'addi': lambda pc, w: ['R(%d) = %s + %s;' % (rD(w), ra0(w), lit(simm(w)))],
    'addis': lambda pc, w: ['R(%d) = %s + %s;' % (rD(w), ra0(w), lit(simm(w) << 16))],
    'addic': adder('A', 'I', '0', True, False),
    'addic.': em_addic_dot,
    'subfic': adder('~A', 'I', '1', True, False),
    'add': em_xo_rc(adder('A', 'B', '0', False)),
    'addc': em_xo_rc(adder('A', 'B', '0', True)),
    'adde': em_xo_rc(adder('A', 'B', 'ctx->ca', True)),
    'addze': em_xo_rc(adder('A', '0u', 'ctx->ca', True)),
    'addme': em_xo_rc(adder('A', '0xFFFFFFFFu', 'ctx->ca', True)),
    'subf': em_xo_rc(adder('~A', 'B', '1', False)),
    'subfc': em_xo_rc(adder('~A', 'B', '1', True)),
    'subfe': em_xo_rc(adder('~A', 'B', 'ctx->ca', True)),
    'subfze': em_xo_rc(adder('~A', '0u', 'ctx->ca', True)),
    'subfme': em_xo_rc(adder('~A', '0xFFFFFFFFu', 'ctx->ca', True)),
    'neg': em_xo_rc(adder('~A', '0u', '1', False)),
    'mulli': em_mul('mulli'), 'mullw': em_mul('mullw'), 'mulhw': em_mul('mulhw'),
    'mulhwu': em_mul('mulhwu'), 'divw': em_mul('divw'), 'divwu': em_mul('divwu'),
    'cmpi': em_cmp(True, True), 'cmpli': em_cmp(False, True),
    'cmp': em_cmp(True, False), 'cmpl': em_cmp(False, False),
    'ori': logic('S | U', imm=True), 'oris': lambda pc, w: ['R(%d) = R(%d) | %s;' % (rA(w), rD(w), lit(uimm(w) << 16))],
    'xori': logic('S ^ U', imm=True), 'xoris': lambda pc, w: ['R(%d) = R(%d) ^ %s;' % (rA(w), rD(w), lit(uimm(w) << 16))],
    'andi.': logic('S & U', imm=True, rc_force=True),
    'andis.': lambda pc, w: ['R(%d) = R(%d) & %s;' % (rA(w), rD(w), lit(uimm(w) << 16)), 'ppc_cr0(ctx, R(%d));' % rA(w)],
    'and': logic('S & B'), 'or': logic('S | B'), 'xor': logic('S ^ B'), 'nand': logic('~(S & B)'),
    'nor': logic('~(S | B)'), 'eqv': logic('~(S ^ B)'), 'andc': logic('S & ~B'), 'orc': logic('S | ~B'),
    'extsb': logic('(uint32_t)(int8_t)S'), 'extsh': logic('(uint32_t)(int16_t)S'),
    'cntlzw': logic('(S ? (uint32_t)__builtin_clz(S) : 32u)'),
    'rlwinm': em_rlwinm, 'rlwnm': em_rlwnm, 'rlwimi': em_rlwimi,
    'slw': em_shift('slw'), 'srw': em_shift('srw'), 'sraw': em_shift('sraw'), 'srawi': em_shift('srawi'),
    'lbz': mem_op('b'), 'lbzu': mem_op('b', upd=True), 'lbzx': mem_op('b', idx=True), 'lbzux': mem_op('b', upd=True, idx=True),
    'lhz': mem_op('h'), 'lhzu': mem_op('h', upd=True), 'lhzx': mem_op('h', idx=True), 'lhzux': mem_op('h', upd=True, idx=True),
    'lha': mem_op('ha'), 'lhau': mem_op('ha', upd=True), 'lhax': mem_op('ha', idx=True), 'lhaux': mem_op('ha', upd=True, idx=True),
    'lwz': mem_op('w'), 'lwzu': mem_op('w', upd=True), 'lwzx': mem_op('w', idx=True), 'lwzux': mem_op('w', upd=True, idx=True),
    'lhbrx': mem_op('hbr', idx=True), 'lwbrx': mem_op('wbr', idx=True),
    'stb': mem_op('b', True), 'stbu': mem_op('b', True, upd=True), 'stbx': mem_op('b', True, idx=True), 'stbux': mem_op('b', True, True, True),
    'sth': mem_op('h', True), 'sthu': mem_op('h', True, upd=True), 'sthx': mem_op('h', True, idx=True), 'sthux': mem_op('h', True, True, True),
    'stw': mem_op('w', True), 'stwu': mem_op('w', True, upd=True), 'stwx': mem_op('w', True, idx=True), 'stwux': mem_op('w', True, True, True),
    'sthbrx': mem_op('hbr', True, idx=True), 'stwbrx': mem_op('wbr', True, idx=True),
    'lfs': mem_op('fs'), 'lfsu': mem_op('fs', upd=True), 'lfsx': mem_op('fs', idx=True), 'lfsux': mem_op('fs', upd=True, idx=True),
    'lfd': mem_op('fd'), 'lfdu': mem_op('fd', upd=True), 'lfdx': mem_op('fd', idx=True), 'lfdux': mem_op('fd', upd=True, idx=True),
    'stfs': mem_op('fs', True), 'stfsu': mem_op('fs', True, upd=True), 'stfsx': mem_op('fs', True, idx=True), 'stfsux': mem_op('fs', True, True, True),
    'stfd': mem_op('fd', True), 'stfdu': mem_op('fd', True, upd=True), 'stfdx': mem_op('fd', True, idx=True), 'stfdux': mem_op('fd', True, True, True),
    'stfiwx': mem_op('fiw', True, idx=True),
    'lmw': em_lmw, 'stmw': em_stmw, 'lswi': em_lswi(False), 'stswi': em_lswi(True),
    'lwarx': lambda pc, w: ['ea = %s;' % ea_expr(w, False, True), 'R(%d) = ppc_ld32(mem, ea);' % rD(w), 'ctx->reserve = 1;'],
    'stwcx.': lambda pc, w: ['ea = %s;' % ea_expr(w, False, True), 'ppc_st32(mem, ea, R(%d));' % rD(w),
                             'ctx->reserve = 0; ctx->cr[0] = 2 | ctx->so;'],
    'mfspr': em_mfspr, 'mtspr': em_mtspr, 'mftb': em_mftb,
    'mfcr': lambda pc, w: ['R(%d) = ppc_get_cr(ctx);' % rD(w)],
    'mtcrf': lambda pc, w: ['ppc_set_crf(ctx, 0x%X, R(%d));' % ((w >> 12) & 0xFF, rD(w))],
    'mfmsr': lambda pc, w: ['R(%d) = ctx->msr;' % rD(w)],
    'mtmsr': lambda pc, w: ['ctx->msr = R(%d);' % rD(w)],
    'mfsr': lambda pc, w: ['R(%d) = ctx->sr[%d];' % (rD(w), rA(w) & 15)],
    'mtsr': lambda pc, w: ['ctx->sr[%d] = R(%d);' % (rA(w) & 15, rD(w))],
    'mfsrin': lambda pc, w: ['R(%d) = ctx->sr[R(%d) >> 28];' % (rD(w), rB(w))],
    'mtsrin': lambda pc, w: ['ctx->sr[R(%d) >> 28] = R(%d);' % (rB(w), rD(w))],
    'mcrxr': lambda pc, w: ['ctx->cr[%d] = (uint8_t)((ctx->so << 3) | (ctx->ov << 2) | (ctx->ca << 1)); ctx->so = ctx->ov = ctx->ca = 0;' % crf_of(w)],
    'mcrf': lambda pc, w: ['ctx->cr[%d] = ctx->cr[%d];' % (crf_of(w), (w >> 18) & 7)],
    'crand': em_cr('crand'), 'cror': em_cr('cror'), 'crxor': em_cr('crxor'), 'crnand': em_cr('crnand'),
    'crnor': em_cr('crnor'), 'creqv': em_cr('creqv'), 'crandc': em_cr('crandc'), 'crorc': em_cr('crorc'),
    'tw': em_tw(False), 'twi': em_tw(True),
    'sc': lambda pc, w: ['ppc_syscall(ctx, mem, %s);' % lit(pc)],
    'sync': nop, 'isync': nop, 'eieio': nop, 'dcbf': nop, 'dcbst': nop, 'dcbi': nop, 'dcbt': nop,
    'dcbtst': nop, 'icbi': nop, 'tlbie': nop, 'tlbsync': nop, 'tlbia': nop,
    'dcbz': lambda pc, w: ['ppc_dcbz(mem, %s);' % ea_expr(w, False, True)],
    'dcbz_l': lambda pc, w: ['ppc_dcbz_l(ctx, mem, %s);' % ea_expr(w, False, True)],
    # Fused ops use fma(); fmadds rounds the fused double once more to single.
    'fadds': fpa('a + b', True), 'fsubs': fpa('a - b', True), 'fmuls': fpa('a * c', True),
    'fdivs': fpa('a / b', True), 'fsqrts': fpa('sqrt(b)', True), 'fres': fpa('1.0 / b', True),
    'fmadds': fpa('fma(a, c, b)', True), 'fmsubs': fpa('fma(a, c, -b)', True),
    'fnmadds': fpa('-fma(a, c, b)', True), 'fnmsubs': fpa('-fma(a, c, -b)', True),
    'fadd': fpa('a + b', False), 'fsub': fpa('a - b', False), 'fmul': fpa('a * c', False),
    'fdiv': fpa('a / b', False), 'fsqrt': fpa('sqrt(b)', False), 'frsqrte': fpa('1.0 / sqrt(b)', False),
    'fsel': fpa('(a >= 0.0 ? c : b)', False),
    'fmadd': fpa('fma(a, c, b)', False), 'fmsub': fpa('fma(a, c, -b)', False),
    'fnmadd': fpa('-fma(a, c, b)', False), 'fnmsub': fpa('-fma(a, c, -b)', False),
    'fmr': fx('PS0(D) = PS0(B);'), 'fneg': fx('PS0(D) = -PS0(B);'), 'fabs': fx('PS0(D) = fabs(PS0(B));'),
    'fnabs': fx('PS0(D) = -fabs(PS0(B));'),
    'frsp': fx('{ double t = ppc_rs(PS0(B)); PS0(D) = PS1(D) = t; }'),
    'fctiw': fx('PS0(D) = ppc_u2d(ppc_fctiw(PS0(B), ctx->fpscr & 3));'),
    'fctiwz': fx('PS0(D) = ppc_u2d(ppc_fctiw(PS0(B), 1));'),
    'fcmpu': em_fcmp(0), 'fcmpo': em_fcmp(0),
    'mffs': fx('PS0(D) = ppc_u2d(0xFFF8000000000000ull | ctx->fpscr);'),
    'mtfsf': lambda pc, w: ['ctx->fpscr = (ctx->fpscr & ~%s) | ((uint32_t)ppc_d2u(PS0(%d)) & %s);'
                            % (lit(mtfsf_mask((w >> 17) & 0xFF)), rB(w), lit(mtfsf_mask((w >> 17) & 0xFF)))]
    + (['ppc_cr1(ctx);'] if w & 1 else []),
    'mtfsfi': lambda pc, w: ['ctx->fpscr = (ctx->fpscr & ~%s) | %s;' % (lit(0xF << (28 - 4 * crf_of(w))),
                             lit(((w >> 12) & 15) << (28 - 4 * crf_of(w))))],
    'mtfsb0': lambda pc, w: ['ctx->fpscr &= ~%s;' % lit(1 << (31 - rD(w)))],
    'mtfsb1': lambda pc, w: ['ctx->fpscr |= %s;' % lit(1 << (31 - rD(w)))],
    'mcrfs': lambda pc, w: ['ctx->cr[%d] = (ctx->fpscr >> %d) & 15;' % (crf_of(w), 28 - 4 * ((w >> 18) & 7))],
    'psq_l': em_psq(False, False, False), 'psq_lu': em_psq(False, True, False),
    'psq_st': em_psq(True, False, False), 'psq_stu': em_psq(True, True, False),
    'psq_lx': em_psq(False, False, True), 'psq_lux': em_psq(False, True, True),
    'psq_stx': em_psq(True, False, True), 'psq_stux': em_psq(True, True, True),
    'ps_add': fpa('a + b', True, True), 'ps_sub': fpa('a - b', True, True), 'ps_mul': fpa('a * c', True, True),
    'ps_div': fpa('a / b', True, True), 'ps_res': fpa('1.0 / b', True, True),
    'ps_rsqrte': fpa('1.0 / sqrt(b)', True, True),
    'ps_madd': fpa('fma(a, c, b)', True, True), 'ps_msub': fpa('fma(a, c, -b)', True, True),
    'ps_nmadd': fpa('-fma(a, c, b)', True, True), 'ps_nmsub': fpa('-fma(a, c, -b)', True, True),
    'ps_sel': fpa('(a >= 0.0 ? c : b)', False, True),
    'ps_mr': fpa('b', False, True), 'ps_neg': fpa('-b', False, True), 'ps_abs': fpa('fabs(b)', False, True),
    'ps_nabs': fpa('-fabs(b)', False, True),
    'ps_muls0': psx('A0 * C0', 'A1 * C0'), 'ps_muls1': psx('A0 * C1', 'A1 * C1'),
    'ps_madds0': psx('fma(A0, C0, B0)', 'fma(A1, C0, B1)'), 'ps_madds1': psx('fma(A0, C1, B0)', 'fma(A1, C1, B1)'),
    'ps_sum0': psx('A0 + B1', 'C1'), 'ps_sum1': psx('C0', 'A0 + B1'),
    'ps_merge00': psx('A0', 'B0', False), 'ps_merge01': psx('A0', 'B1', False),
    'ps_merge10': psx('A1', 'B0', False), 'ps_merge11': psx('A1', 'B1', False),
    'ps_cmpu0': em_fcmp(0), 'ps_cmpo0': em_fcmp(0), 'ps_cmpu1': em_fcmp(1), 'ps_cmpo1': em_fcmp(1),
}

BRANCHES = {'b', 'bc', 'bclr', 'bcctr', 'rfi'}


# ---------- function lifting ----------

class Program:
    def __init__(self, dol, starts, names):
        self.dol = dol
        self.starts = sorted(set(starts))
        self.names = names
        self.lifted = set()
        self.md = None

    def limit(self, a):
        i = bisect.bisect_right(self.starts, a)
        lim = self.starts[i] if i < len(self.starts) else 0xFFFFFFFF
        for lo, hi, _, _ in self.dol.text:
            if lo <= a < hi:
                return min(lim, hi)
        return a

    def cs_name(self, pc, w):
        if self.md is None:
            import capstone
            self.md = capstone.Cs(capstone.CS_ARCH_PPC,
                                  capstone.CS_MODE_32 | capstone.CS_MODE_BIG_ENDIAN | capstone.CS_MODE_PS)
        r = list(self.md.disasm(struct.pack('>I', w), pc))
        return (r[0].mnemonic, r[0].op_str) if r else (None, '')


def cond_expr(bo, bi):
    parts, pre = [], []
    if not bo & 4:
        pre.append('ctx->ctr--;')
        parts.append('ctx->ctr == 0' if bo & 2 else 'ctx->ctr != 0')
    if not bo & 0x10:
        m = 1 << (3 - (bi & 3))
        t = '(ctx->cr[%d] & %d)' % (bi >> 2, m)
        parts.append(t if bo & 8 else '!' + t)
    return pre, ' && '.join(parts)


class Func:
    def __init__(self, prog, start):
        self.p, self.start = prog, start
        self.lim = prog.limit(start)
        self.insns = {}
        self.labels = set()
        self.jt = {}
        self.unsupported = collections.Counter()
        self.undecoded = collections.Counter()
        self.callees = set()

    def local(self, t):
        return self.start <= t < self.lim

    def discover(self):
        work, seen = [self.start], set()
        while work:
            pc = work.pop()
            while pc not in seen and self.local(pc):
                seen.add(pc)
                w = self.p.dol.word(pc)
                mn = decode(w)
                self.insns[pc] = (w, mn)
                if mn is None:
                    break
                nxt = pc + 4
                if mn == 'b':
                    t = li_target(pc, w)
                    if w & 1:
                        self.callees.add(t)
                    elif self.local(t):
                        self.labels.add(t)
                        work.append(t)
                        break
                    else:
                        self.callees.add(t)
                        break
                elif mn == 'bc':
                    t = bd_target(pc, w)
                    bo = rD(w)
                    if self.local(t) and not w & 1:
                        self.labels.add(t)
                        work.append(t)
                    elif not self.local(t):
                        self.callees.add(t)
                    if (bo & 0x14) == 0x14 and not w & 1:
                        break
                elif mn in ('bclr', 'bcctr'):
                    bo = rD(w)
                    if mn == 'bcctr' and not w & 1 and (bo & 0x14) == 0x14:
                        tg = self.jump_table(pc)
                        if tg:
                            self.jt[pc] = tg
                            for t in tg:
                                self.labels.add(t)
                                work.append(t)
                    if (bo & 0x14) == 0x14 and not w & 1:
                        break
                elif mn == 'rfi' or (mn == 'tw' and rD(w) == 31):
                    break
                pc = nxt
        return self

    def jump_table(self, pc):
        # Finds lis/addi + lwzx + mtctr before bctr and reads entries that land inside the function.
        dol, back = self.p.dol, [pc - 4 * k for k in range(1, 16)]
        ctr_reg = idx = lo = base = bound = None
        for a in back:
            if not self.local(a):
                break
            w = dol.word(a)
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
            if t is None or t & 3 or not self.local(t):
                break
            out.append(t)
        return out or None

    def call(self, t):
        if t in self.p.lifted:
            return 'fn_%08x(ctx, mem);' % t
        return 'ppc_call(ctx, mem, %s);' % lit(t)

    def emit_branch(self, pc, w, mn):
        lk = w & 1
        out = []
        if mn == 'b':
            t = li_target(pc, w)
            if lk:
                if t == pc + 4:
                    return ['ctx->lr = %s;' % lit(pc + 4)]
                return ['ctx->lr = %s;' % lit(pc + 4), self.call(t)]
            if self.local(t):
                return ['goto L_%08x;' % t]
            return [self.call(t), 'return;']
        bo, bi = rD(w), rA(w)
        pre, cond = cond_expr(bo, bi)
        out += pre
        if mn == 'bc':
            t = bd_target(pc, w)
            if lk:
                body = 'ctx->lr = %s; %s' % (lit(pc + 4), self.call(t))
            elif self.local(t):
                body = 'goto L_%08x;' % t
            else:
                body = '%s return;' % self.call(t)
        elif mn == 'bclr':
            body = '{ uint32_t t = ctx->lr; ctx->lr = %s; ppc_call(ctx, mem, t); }' % lit(pc + 4) if lk else 'return;'
        else:
            if lk:
                body = 'ctx->lr = %s; ppc_call(ctx, mem, ctx->ctr);' % lit(pc + 4)
            elif pc in self.jt:
                cases = ' '.join('case %s: goto L_%08x;' % (lit(t), t) for t in sorted(set(self.jt[pc])))
                body = '{ switch (ctx->ctr) { %s } ppc_call(ctx, mem, ctx->ctr); return; }' % cases
            else:
                body = '{ ppc_call(ctx, mem, ctx->ctr); return; }'
        if cond:
            out.append('if (%s) { %s }' % (cond, body))
        else:
            out.append(body)
        return out

    def emit(self, comments=False):
        name = self.p.names.get(self.start)
        lines = ['// %08x%s' % (self.start, ' ' + name if name else ''),
                 'void fn_%08x(ppc_ctx *ctx, uint8_t *mem)' % self.start, '{',
                 '    uint32_t ea = 0; (void)ea;']
        addrs = sorted(self.insns)
        for k, pc in enumerate(addrs):
            w, mn = self.insns[pc]
            if pc in self.labels or (k and addrs[k - 1] != pc - 4):
                lines.append('L_%08x:' % pc)
            if comments:
                c = self.p.cs_name(pc, w)
                lines.append('    // %08x %s %s' % (pc, c[0] or '.word', c[1]))
            if mn is None:
                c = self.p.cs_name(pc, w)[0]
                self.undecoded[c or '(invalid)'] += 1
                body = ['ppc_unknown(ctx, mem, %s, %s); return;' % (lit(pc), lit(w))]
            elif mn in BRANCHES:
                if mn == 'rfi':
                    body = ['ppc_rfi(ctx, mem, %s); return;' % lit(pc)]
                else:
                    body = self.emit_branch(pc, w, mn)
            elif mn in EMIT:
                body = EMIT[mn](pc, w)
            else:
                self.unsupported[mn] += 1
                body = ['ppc_unknown(ctx, mem, %s, %s);' % (lit(pc), lit(w))]
            lines += ['    ' + b for b in body]
        last = addrs[-1]
        w, mn = self.insns[last]
        falls = mn is not None and not (mn == 'b' and not w & 1) and not (
            mn in ('bclr', 'bcctr') and (rD(w) & 0x14) == 0x14 and not w & 1) and not (
            mn == 'bc' and (rD(w) & 0x14) == 0x14 and not w & 1) and mn != 'rfi' and not (mn == 'tw' and rD(w) == 31)
        if falls and last + 4 >= self.lim:
            self.callees.add(last + 4)
            lines.append('    ' + self.call(last + 4))
        lines.append('}')
        return lines

    def ninsns(self):
        return len(self.insns)


def load_starts(path):
    starts = []
    for line in open(path):
        f = line.split('\t')
        if len(f) >= 3 and re.fullmatch(r'[0-9a-fA-F]{8}', f[0]):
            starts.append(int(f[0], 16))
    return starts


def load_names(path):
    names, sdk = {}, []
    for line in open(path):
        f = line.rstrip('\n').split('\t')
        if len(f) >= 3 and re.fullmatch(r'[0-9a-fA-F]{8}', f[0]) and f[2] != 'vtable':
            names.setdefault(int(f[0], 16), f[1])
            if 'sdk' in f[2]:
                sdk.append(int(f[0], 16))
    return names, sdk


def parse_addrs(spec, prog):
    out = []
    for tok in re.split(r'[,\s]+', spec.strip()):
        if not tok:
            continue
        if '-' in tok:
            lo, hi = (int(x, 16) for x in tok.split('-'))
            out += [s for s in prog.starts if lo <= s <= hi]
        else:
            out.append(int(tok, 16))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--dol', required=True)
    ap.add_argument('--funcs-tsv', default=DEF_FUNCS)
    ap.add_argument('--names-tsv', default=DEF_NAMES)
    ap.add_argument('--funcs', default='', help='hex addresses or lo-hi ranges, comma separated')
    ap.add_argument('--funcs-file', help='file with one hex address or range per line')
    ap.add_argument('--name-regex', help='also lift every named function whose name matches')
    ap.add_argument('--all', action='store_true', help='lift every start in funcs.tsv')
    ap.add_argument('--closure', action='store_true', help='also lift every called function, recursively')
    ap.add_argument('--out', required=True)
    ap.add_argument('--chunk', type=int, default=400)
    ap.add_argument('--no-emit', action='store_true', help='decode and emit in memory, write stats only')
    ap.add_argument('--comments', action='store_true')
    args = ap.parse_args()

    dol = Dol(args.dol)
    names, sdk = load_names(args.names_tsv)
    # SDK-signature names mark starts that Ghidra merged into a neighbour (PSMTXTrans and others).
    prog = Program(dol, load_starts(args.funcs_tsv) + [a for a in sdk if dol.is_text(a)], names)
    want = []
    if args.all:
        want += prog.starts
    want += parse_addrs(args.funcs, prog)
    if args.funcs_file:
        want += parse_addrs(open(args.funcs_file).read(), prog)
    if args.name_regex:
        rx = re.compile(args.name_regex)
        want += [a for a, n in names.items() if rx.search(n) and dol.is_text(a)]
    want = [a for a in dict.fromkeys(want) if dol.is_text(a)]
    prog.starts = sorted(set(prog.starts) | set(want))

    funcs, order, i = {}, list(want), 0
    while i < len(order):
        a = order[i]
        i += 1
        if a in funcs:
            continue
        f = Func(prog, a).discover()
        funcs[a] = f
        if args.closure:
            for t in sorted(f.callees):
                if dol.is_text(t) and t not in funcs:
                    order.append(t)
    prog.lifted = set(funcs)
    for a in funcs:
        if a not in prog.starts:
            bisect.insort(prog.starts, a)

    os.makedirs(args.out, exist_ok=True)
    tot_unsup, tot_undec = collections.Counter(), collections.Counter()
    clean, ninsn, chunk, files = 0, 0, [], []
    addrs = sorted(funcs)

    def flush():
        if not chunk:
            return
        fn = os.path.join(args.out, 'lifted_%03d.c' % len(files))
        files.append(os.path.basename(fn))
        if not args.no_emit:
            with open(fn, 'w') as fh:
                fh.write('// %s: generated by ppc2c.py\n'
                         '#include "ppc_ctx.h"\n#include "funcs.h"\n\n' % os.path.basename(fn))
                fh.write('\n'.join(chunk))
                fh.write('\n')
        chunk.clear()

    per_func = {}
    for n, a in enumerate(addrs):
        f = funcs[a]
        body = f.emit(args.comments)
        ninsn += f.ninsns()
        tot_unsup.update(f.unsupported)
        tot_undec.update(f.undecoded)
        bad = sum(f.unsupported.values()) + sum(f.undecoded.values())
        clean += bad == 0
        per_func['%08x' % a] = {'insns': f.ninsns(), 'unknown': bad, 'jt': len(f.jt)}
        chunk += body + ['']
        if (n + 1) % args.chunk == 0:
            flush()
    flush()

    if not args.no_emit:
        with open(os.path.join(args.out, 'funcs.h'), 'w') as fh:
            fh.write('// funcs.h: prototypes of the lifted functions\n'
                     '#pragma once\n#include "ppc_ctx.h"\n')
            for a in addrs:
                fh.write('void fn_%08x(ppc_ctx *ctx, uint8_t *mem);\n' % a)
        with open(os.path.join(args.out, 'lookup.c'), 'w') as fh:
            fh.write('// lookup.c: guest address to lifted function table\n'
                     '#include "funcs.h"\n\nstatic const struct { uint32_t a; ppc_func f; } tab[] = {\n')
            for a in addrs:
                fh.write('    { 0x%08xu, fn_%08x },\n' % (a, a))
            fh.write('};\n\nppc_func ppc_lookup(uint32_t addr)\n{\n'
                     '    unsigned lo = 0, hi = sizeof tab / sizeof tab[0];\n'
                     '    while (lo < hi) {\n        unsigned m = (lo + hi) / 2;\n'
                     '        if (tab[m].a == addr) return tab[m].f;\n'
                     '        if (tab[m].a < addr) lo = m + 1; else hi = m;\n    }\n    return 0;\n}\n')
    stats = {'functions': len(funcs), 'clean': clean, 'instructions': ninsn,
             'unsupported_insns': sum(tot_unsup.values()), 'undecoded_insns': sum(tot_undec.values()),
             'jump_tables': sum(len(f.jt) for f in funcs.values()),
             'unsupported': tot_unsup.most_common(), 'undecoded': tot_undec.most_common(),
             'files': files, 'per_func': per_func}
    with open(os.path.join(args.out, 'stats.json'), 'w') as fh:
        json.dump(stats, fh, indent=1)
    print('functions %d, clean %d (%.2f%%), instructions %d, unknown %d (undecoded %d), jump tables %d'
          % (len(funcs), clean, 100.0 * clean / max(1, len(funcs)), ninsn,
             stats['unsupported_insns'] + stats['undecoded_insns'], stats['undecoded_insns'], stats['jump_tables']))
    for k, v in (tot_undec + tot_unsup).most_common(25):
        print('  %-14s %d' % (k, v))


if __name__ == '__main__':
    main()
