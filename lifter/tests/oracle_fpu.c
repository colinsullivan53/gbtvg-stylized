// oracle_fpu.c: checks the v3 FPU emitters against a separate port of Dolphin's tables and exact quad-precision sums
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <float.h>
#include "ppc_ctx.h"

#define OP(n) void op_##n(ppc_ctx *ctx, uint8_t *mem);
OP(fres) OP(frsqrte) OP(fmuls) OP(fmadds) OP(fmsubs) OP(fnmadds) OP(fnmsubs) OP(ps_res) OP(ps_rsqrte) OP(ps_mul)
OP(ps_muls0) OP(ps_muls1) OP(ps_madds0) OP(ps_madds1) OP(ps_madd) OP(ps_msub) OP(ps_nmadd) OP(ps_nmsub)
typedef void (*opfn)(ppc_ctx *, uint8_t *);

static uint64_t rs = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static uint64_t db(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static double bd(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static double sf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

// Reference: Dolphin Common/FloatUtils.cpp (GPL-2.0-or-later) tables, ported apart from ppc_fpu.h.
static const int R_FRES[32][2] = {
    {0x7ff800, 0x3e1}, {0x783800, 0x3a7}, {0x70ea00, 0x371}, {0x6a0800, 0x340}, {0x638800, 0x313},
    {0x5d6200, 0x2ea}, {0x579000, 0x2c4}, {0x520800, 0x2a0}, {0x4cc800, 0x27f}, {0x47ca00, 0x261},
    {0x430800, 0x245}, {0x3e8000, 0x22a}, {0x3a2c00, 0x212}, {0x360800, 0x1fb}, {0x321400, 0x1e5},
    {0x2e4a00, 0x1d1}, {0x2aa800, 0x1be}, {0x272c00, 0x1ac}, {0x23d600, 0x19b}, {0x209e00, 0x18b},
    {0x1d8800, 0x17c}, {0x1a9000, 0x16e}, {0x17ae00, 0x15b}, {0x14f800, 0x15b}, {0x124400, 0x143},
    {0x0fbe00, 0x143}, {0x0d3800, 0x12d}, {0x0ade00, 0x12d}, {0x088400, 0x11a}, {0x065000, 0x11a},
    {0x041c00, 0x108}, {0x020c00, 0x106}};
static const int R_RSQ[32][2] = {
    {0x1a7e800, -0x568}, {0x17cb800, -0x4f3}, {0x1552800, -0x48d}, {0x130c000, -0x435},
    {0x10f2000, -0x3e7}, {0x0eff000, -0x3a2}, {0x0d2e000, -0x365}, {0x0b7c000, -0x32e},
    {0x09e5000, -0x2fc}, {0x0867000, -0x2d0}, {0x06ff000, -0x2a8}, {0x05ab800, -0x283},
    {0x046a000, -0x261}, {0x0339800, -0x243}, {0x0218800, -0x226}, {0x0105800, -0x20b},
    {0x3ffa000, -0x7a4}, {0x3c29000, -0x700}, {0x38aa000, -0x670}, {0x3572000, -0x5f2},
    {0x3279000, -0x584}, {0x2fb7000, -0x524}, {0x2d26000, -0x4cc}, {0x2ac0000, -0x47e},
    {0x2881000, -0x43a}, {0x2665000, -0x3fa}, {0x2468000, -0x3c2}, {0x2287000, -0x38e},
    {0x20c1000, -0x35e}, {0x1f12000, -0x332}, {0x1d79000, -0x30a}, {0x1bf4000, -0x2e6}};

#define FRAC 0x000FFFFFFFFFFFFFull
#define EXPM 0x7FF0000000000000ull
#define SIGN 0x8000000000000000ull

static double ref_fres(double v)
{
    uint64_t x = db(v), man = x & FRAC, e = x & EXPM, s = x & SIGN;
    if (!man && !e) return s ? -INFINITY : INFINITY;
    if (e == EXPM) return man ? bd(x | 0x0008000000000000ull) : bd(s);
    if ((e >> 52) < 895) return bd(s | db(FLT_MAX));
    if ((e >> 52) >= 1149) return bd(s);
    unsigned i = (unsigned)(man >> 37);
    uint64_t m = (uint64_t)(R_FRES[i >> 10][0] - (R_FRES[i >> 10][1] * (int)(i & 1023) + 1) / 2);
    return bd(s | ((0x7FDull - (e >> 52)) << 52) | m << 29);
}

static double ref_frsqrte(double v)
{
    uint64_t x = db(v), man = x & FRAC, s = x & SIGN;
    int64_t E = (int64_t)((x & EXPM) >> 52);
    if (!man && !E) return s ? -INFINITY : INFINITY;
    if (E == 0x7FF) return man ? bd(x | 0x0008000000000000ull) : (s ? bd(0x7FF8000000000000ull) : 0.0);
    if (s) return bd(0x7FF8000000000000ull);
    if (E == 0) {
        while (!(man & (1ull << 52))) { man <<= 1; E--; }
        man &= FRAC;
        E++;
    }
    int64_t ne = ((0x7FE + 0x3FE) - E) >> 1;
    unsigned i = (unsigned)((((uint64_t)(E & 1) << 52) | man) >> 37);
    uint64_t m = (uint64_t)(R_RSQ[i >> 11][0] + R_RSQ[i >> 11][1] * (int)(i & 2047));
    return bd((uint64_t)(ne & 0x7FF) << 52 | m << 26);
}

// frC keeps 25 significant bits, rounded half away from zero. Normal inputs only.
static double ref_r25(double c)
{
    int e;
    double m = frexp(fabs(c), &e);
    return copysign(ldexp(floor(ldexp(m, 25) + 0.5), e - 25), c);
}

static double ref_madd(double a, double c, double b, int sub, int neg)
{
    float t = (float)((__float128)a * (__float128)ref_r25(c) + (__float128)(sub ? -b : b));
    return neg && !isnan(t) ? -t : t;
}

static double ref_mul(double a, double c) { return (float)((__float128)a * (__float128)ref_r25(c)); }

static double any_input(int k)
{
    static const uint64_t sp[] = {0, SIGN, EXPM, SIGN | EXPM, 0x7FF8000000000000ull, 0x7FF0000000000001ull,
        0xFFF4000000000000ull, 0x0000000000000001ull, 0x800FFFFFFFFFFFFFull, 894ull << 52, 895ull << 52,
        (1148ull << 52) | FRAC, 1149ull << 52, 0x3FF0000000000000ull, 0x4000000000000000ull, 0x3FEFFFFFFFFFFFFFull};
    switch (k & 7) {
    case 0: case 1: case 2: return sf((uint32_t)rnd());
    case 3: case 4: return bd(rnd());
    case 5: return sf((uint32_t)rnd() & 0x807FFFFFu);
    case 6: return bd(rnd() & (SIGN | FRAC));
    default: return bd(sp[(k >> 3) % 16]);
    }
}

static double rsingle(int lo, int hi)
{
    double m = 1.0 + ldexp((double)(rnd() & 0x7FFFFF), -23);
    m = ldexp(m, lo + (int)(rnd() % (unsigned)(hi - lo + 1)));
    return (rnd() & 1) ? -m : m;
}

// a * c is an exact single tie, b sits far below a double ulp of it: the case Dolphin fixes.
static int tie(double *a, double *c, double *b, int dbl)
{
    double A, C;
    if (dbl) {
        A = 1.0 + ldexp((double)((rnd() & 0x7FFFFF) * 2 + 1), -24);
        C = 1.0;
    } else {
        unsigned i, j;
        do { i = (rnd() & 0x7FF) | 1; j = (rnd() & 0x7FF) | 1; } while ((1 + ldexp(i, -12)) * (1 + ldexp(j, -12)) >= 2.0);
        A = 1 + ldexp(i, -12);
        C = 1 + ldexp(j, -12);
    }
    A = ldexp(A, (int)(rnd() % 17) - 8) * ((rnd() & 1) ? -1 : 1);
    C = ldexp(C, (int)(rnd() % 17) - 8) * ((rnd() & 1) ? -1 : 1);
    int ep;
    frexp(A * C, &ep);
    *a = A; *c = C;
    *b = rsingle(ep - 70, ep - 60);
    return (db(A * C) & 0x1FFFFFFFull) == 0x10000000ull;
}

static ppc_ctx X;
static uint8_t M[16];
static long total, totfail, tiesok;

static void report(const char *n, long cases, long fails)
{
    printf("%-22s %6ld cases, %ld failed\n", n, cases, fails);
    total += cases;
    totfail += fails;
}

static int same(double got, double want) { return db(got) == db(want); }

static void run(opfn f, double a0, double a1, double b0, double b1, double c0, double c1)
{
    memset(&X, 0, sizeof X);
    X.f[1].ps0 = X.f[1].ps1 = bd(0x7FF4DEAD0000BEEFull);
    X.f[2].ps0 = a0; X.f[2].ps1 = a1;
    X.f[3].ps0 = b0; X.f[3].ps1 = b1;
    X.f[4].ps0 = c0; X.f[4].ps1 = c1;
    f(&X, M);
}

static void unary(void)
{
    long n, bad;
    for (int op = 0; op < 2; op++) {
        bad = 0;
        for (n = 0; n < 4096; n++) {
            double v = any_input((int)n);
            run(op ? op_frsqrte : op_fres, 0, 0, v, 0, 0, 0);
            double want = op ? ref_frsqrte(v) : ref_fres(v);
            int ok = same(X.f[1].ps0, want) && (op ? db(X.f[1].ps1) == 0x7FF4DEAD0000BEEFull : same(X.f[1].ps1, want));
            if (!ok && bad++ < 4) printf("  %s(%016llx) got %016llx want %016llx\n", op ? "frsqrte" : "fres",
                                         (unsigned long long)db(v), (unsigned long long)db(X.f[1].ps0), (unsigned long long)db(want));
        }
        report(op ? "frsqrte" : "fres", n, bad);
    }
    for (int op = 0; op < 2; op++) {
        bad = 0;
        for (n = 0; n < 2048; n++) {
            double v0 = any_input((int)n), v1 = any_input((int)n + 3);
            run(op ? op_ps_rsqrte : op_ps_res, 0, 0, v0, v1, 0, 0);
            double w0 = op ? (double)(float)ref_frsqrte(v0) : ref_fres(v0);
            double w1 = op ? (double)(float)ref_frsqrte(v1) : ref_fres(v1);
            bad += !(same(X.f[1].ps0, w0) && same(X.f[1].ps1, w1));
        }
        report(op ? "ps_rsqrte" : "ps_res", n, bad);
    }
}

static void madds(void)
{
    static const struct { const char *n; opfn f; int sub, neg; } sc[] = {
        {"fmadds", op_fmadds, 0, 0}, {"fmsubs", op_fmsubs, 1, 0}, {"fnmadds", op_fnmadds, 0, 1}, {"fnmsubs", op_fnmsubs, 1, 1}};
    for (int k = 0; k < 4; k++) {
        char name[40];
        long n, bad = 0;
        double a, b, c;
        for (n = 0; n < 1024; n++) {
            a = rsingle(-10, 10); c = rsingle(-10, 10); b = rsingle(-30, 20);
            if (n & 1) c = ldexp(c, 0) + ldexp(c, -40) * (double)(rnd() & 0xFFFF);
            run(sc[k].f, a, 0, b, 0, c, 0);
            double want = ref_madd(a, c, b, sc[k].sub, sc[k].neg);
            bad += !(same(X.f[1].ps0, want) && same(X.f[1].ps1, want));
        }
        snprintf(name, sizeof name, "%s random", sc[k].n);
        report(name, n, bad);
        for (int dbl = 0; dbl < 2; dbl++) {
            bad = 0;
            for (n = 0; n < 256; n++) {
                tiesok += tie(&a, &c, &b, dbl);
                run(sc[k].f, a, 0, b, 0, c, 0);
                double want = ref_madd(a, c, b, sc[k].sub, sc[k].neg);
                bad += !(same(X.f[1].ps0, want) && same(X.f[1].ps1, want));
            }
            snprintf(name, sizeof name, "%s tie%s", sc[k].n, dbl ? " (double frA)" : "");
            report(name, n, bad);
        }
    }
    // Dolphin's Mario Strikers Charged case: the answer is 0xbf55bf17, not 0xbf55bf18.
    run(op_fmadds, sf(0x42480000u), 0, sf(0x1b1c72a0u), 0, sf(0xbc88cc38u), 0);
    float got = (float)X.f[1].ps0;
    uint32_t gb;
    memcpy(&gb, &got, 4);
    report("fmadds dolphin case", 1, gb != 0xbf55bf17u);
}

static void paired(void)
{
    static const struct { const char *n; opfn f; int sub, neg, c0, c1; } ps[] = {
        {"ps_madd", op_ps_madd, 0, 0, 0, 1}, {"ps_msub", op_ps_msub, 1, 0, 0, 1}, {"ps_nmadd", op_ps_nmadd, 0, 1, 0, 1},
        {"ps_nmsub", op_ps_nmsub, 1, 1, 0, 1}, {"ps_madds0", op_ps_madds0, 0, 0, 0, 0}, {"ps_madds1", op_ps_madds1, 0, 0, 1, 1}};
    for (int k = 0; k < 6; k++) {
        long n, bad = 0;
        for (n = 0; n < 512; n++) {
            double a[2], b[2], c[2];
            tiesok += tie(&a[0], &c[ps[k].c0], &b[0], (int)(n & 1));
            a[1] = rsingle(-10, 10); b[1] = rsingle(-30, 20);
            c[1 - ps[k].c0] = rsingle(-10, 10);
            if (ps[k].c0 == ps[k].c1) c[1 - ps[k].c0] = rsingle(-10, 10);
            run(ps[k].f, a[0], a[1], b[0], b[1], c[0], c[1]);
            double w0 = ref_madd(a[0], c[ps[k].c0], b[0], ps[k].sub, ps[k].neg);
            double w1 = ref_madd(a[1], c[ps[k].c1], b[1], ps[k].sub, ps[k].neg);
            bad += !(same(X.f[1].ps0, w0) && same(X.f[1].ps1, w1));
        }
        report(ps[k].n, n, bad);
    }
}

static void muls(void)
{
    static const struct { const char *n; opfn f; int c0, c1, ps; } ms[] = {
        {"fmuls", op_fmuls, 0, 0, 0}, {"ps_mul", op_ps_mul, 0, 1, 1}, {"ps_muls0", op_ps_muls0, 0, 0, 1},
        {"ps_muls1", op_ps_muls1, 1, 1, 1}};
    for (int k = 0; k < 4; k++) {
        long n, bad = 0;
        for (n = 0; n < 1024; n++) {
            double a0 = rsingle(-60, 60), a1 = rsingle(-60, 60);
            double c[2] = {ldexp(1.0 + ldexp((double)(rnd() & FRAC), -52), (int)(rnd() % 121) - 60),
                           ldexp(1.0 + ldexp((double)(rnd() & FRAC), -52), (int)(rnd() % 121) - 60)};
            if (n & 1) c[0] = -c[0];
            run(ms[k].f, a0, a1, 0, 0, c[0], c[1]);
            double w0 = ref_mul(a0, c[ms[k].c0]), w1 = ms[k].ps ? ref_mul(a1, c[ms[k].c1]) : w0;
            bad += !(same(X.f[1].ps0, w0) && same(X.f[1].ps1, w1));
        }
        report(ms[k].n, n, bad);
    }
}

int main(void)
{
    unary();
    madds();
    paired();
    muls();
    printf("FPU TOTAL %ld cases, %ld failed (exact tie inputs %ld)\n", total, totfail, tiesok);
    return totfail != 0;
}
