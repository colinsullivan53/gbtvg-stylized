// ppc_fpu.h: Gekko-exact fres, frsqrte, frC rounding and single-precision fused multiply-add
// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from Dolphin Source/Core/Common/FloatUtils.cpp and Interpreter_FPUtils.h (GPL-2.0-or-later).
#ifndef PPC_FPU_H
#define PPC_FPU_H

#include <stdint.h>
#include <string.h>
#include <math.h>
#include <float.h>

#define PPC_DNAN 0x7FF8000000000000ull

static inline uint64_t ppc_fbits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static inline double ppc_bitsf(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static inline double ppc_quiet(double d) { return ppc_bitsf(ppc_fbits(d) | 0x0008000000000000ull); }

static const int ppc_frsqrte_tab[32][2] = {
    {0x1a7e800, -0x568}, {0x17cb800, -0x4f3}, {0x1552800, -0x48d}, {0x130c000, -0x435},
    {0x10f2000, -0x3e7}, {0x0eff000, -0x3a2}, {0x0d2e000, -0x365}, {0x0b7c000, -0x32e},
    {0x09e5000, -0x2fc}, {0x0867000, -0x2d0}, {0x06ff000, -0x2a8}, {0x05ab800, -0x283},
    {0x046a000, -0x261}, {0x0339800, -0x243}, {0x0218800, -0x226}, {0x0105800, -0x20b},
    {0x3ffa000, -0x7a4}, {0x3c29000, -0x700}, {0x38aa000, -0x670}, {0x3572000, -0x5f2},
    {0x3279000, -0x584}, {0x2fb7000, -0x524}, {0x2d26000, -0x4cc}, {0x2ac0000, -0x47e},
    {0x2881000, -0x43a}, {0x2665000, -0x3fa}, {0x2468000, -0x3c2}, {0x2287000, -0x38e},
    {0x20c1000, -0x35e}, {0x1f12000, -0x332}, {0x1d79000, -0x30a}, {0x1bf4000, -0x2e6},
};

static const int ppc_fres_tab[32][2] = {
    {0x7ff800, 0x3e1}, {0x783800, 0x3a7}, {0x70ea00, 0x371}, {0x6a0800, 0x340}, {0x638800, 0x313},
    {0x5d6200, 0x2ea}, {0x579000, 0x2c4}, {0x520800, 0x2a0}, {0x4cc800, 0x27f}, {0x47ca00, 0x261},
    {0x430800, 0x245}, {0x3e8000, 0x22a}, {0x3a2c00, 0x212}, {0x360800, 0x1fb}, {0x321400, 0x1e5},
    {0x2e4a00, 0x1d1}, {0x2aa800, 0x1be}, {0x272c00, 0x1ac}, {0x23d600, 0x19b}, {0x209e00, 0x18b},
    {0x1d8800, 0x17c}, {0x1a9000, 0x16e}, {0x17ae00, 0x15b}, {0x14f800, 0x15b}, {0x124400, 0x143},
    {0x0fbe00, 0x143}, {0x0d3800, 0x12d}, {0x0ade00, 0x12d}, {0x088400, 0x11a}, {0x065000, 0x11a},
    {0x041c00, 0x108}, {0x020c00, 0x106},
};

static inline double ppc_frsqrte(double val)
{
    int64_t bits = (int64_t)ppc_fbits(val);
    int64_t man = bits & ((1LL << 52) - 1);
    int64_t sign = bits & (int64_t)(1ULL << 63);
    int64_t exp = bits & (0x7FFLL << 52);
    if (man == 0 && exp == 0) return sign ? -INFINITY : INFINITY;
    if (exp == (0x7FFLL << 52)) {
        if (man == 0) return sign ? ppc_bitsf(PPC_DNAN) : 0.0;
        return ppc_quiet(val);
    }
    if (sign) return ppc_bitsf(PPC_DNAN);
    if (!exp) {
        do { exp -= 1LL << 52; man <<= 1; } while (!(man & (1LL << 52)));
        man &= (1LL << 52) - 1;
        exp += 1LL << 52;
    }
    int64_t exp_lsb = exp & (1LL << 52);
    exp = ((0x3FFLL << 52) - ((exp - (0x3FELL << 52)) / 2)) & (0x7FFLL << 52);
    int i = (int)((exp_lsb | man) >> 37);
    const int *e = ppc_frsqrte_tab[i / 2048];
    return ppc_bitsf((uint64_t)(sign | exp | ((int64_t)(e[0] + e[1] * (i % 2048)) << 26)));
}

static inline double ppc_fres(double val)
{
    int64_t bits = (int64_t)ppc_fbits(val);
    int64_t man = bits & ((1LL << 52) - 1);
    int64_t sign = bits & (int64_t)(1ULL << 63);
    int64_t exp = bits & (0x7FFLL << 52);
    if (man == 0 && exp == 0) return copysign(INFINITY, val);
    if (exp == (0x7FFLL << 52)) return man == 0 ? copysign(0.0, val) : ppc_quiet(val);
    if (exp < (895LL << 52)) return copysign((double)FLT_MAX, val);
    if (exp >= (1149LL << 52)) return copysign(0.0, val);
    exp = (0x7FDLL << 52) - exp;
    int i = (int)(man >> 37);
    const int *e = ppc_fres_tab[i / 1024];
    return ppc_bitsf((uint64_t)(sign | exp | ((int64_t)(e[0] - (e[1] * (i % 1024) + 1) / 2) << 29)));
}

// Single multiplies round frC to a 25-bit mantissa first, half away from zero.
static inline __attribute__((always_inline)) double ppc_f25(double d)
{
    uint64_t x = ppc_fbits(d);
    uint64_t frac = x & 0x000FFFFFFFFFFFFFull;
    if ((x & 0x7FF0000000000000ull) == 0 && frac) {
        unsigned sh = (unsigned)__builtin_clzll(frac) - 11;
        int64_t keep = (int64_t)0xFFFFFFFFF8000000ull >> sh;
        x = (x & (uint64_t)keep) + (x & (0x8000000ull >> sh));
    } else {
        x = (x & 0xFFFFFFFFF8000000ull) + (x & 0x8000000ull);
    }
    return ppc_bitsf(x);
}

static inline __attribute__((always_inline)) double ppc_muls(double a, double c)
{
    double cr = ppc_f25(c), r = a * cr;
    if (isnan(r)) r = isnan(a) ? ppc_quiet(a) : isnan(cr) ? ppc_quiet(cr) : ppc_bitsf(PPC_DNAN);
    return (double)(float)r;
}

// Double fma, then a nudge on an exact single tie so the later cast rounds once (Dolphin NI_madd_msub).
static inline double ppc_madd1(double a, double c, double b, int sub)
{
    double cr = ppc_f25(c), bs = sub ? -b : b, r = fma(a, cr, bs);
    uint64_t rb = ppc_fbits(r);
    if ((rb & 0x1FFFFFFFull) == 0x10000000ull) {
        double ap = bs - r, bp = r + ap, err = fma(a, cr, ap) + (bs - bp);
        if (err != 0.0) r = ppc_bitsf((err > 0.0) == (r > 0.0) ? rb + 1 : rb - 1);
    }
    if (isnan(r))
        r = isnan(a) ? ppc_quiet(a) : isnan(b) ? ppc_quiet(b) : isnan(c) ? ppc_quiet(c) : ppc_bitsf(PPC_DNAN);
    return r;
}

static inline double ppc_madds(double a, double c, double b, int sub, int neg)
{
    float t = (float)ppc_madd1(a, c, b, sub);
    return (double)(neg && !isnan(t) ? -t : t);
}

#endif
