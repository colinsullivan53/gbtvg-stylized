// ppc_ctx.h: CPU context, guest memory access and helpers for lifted Gekko code
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PPC_CTX_H
#define PPC_CTX_H

#include <stdint.h>
#include <string.h>
#include <math.h>

typedef struct { double ps0, ps1; } ppc_fpr;

typedef struct ppc_ctx {
    uint32_t r[32];
    ppc_fpr f[32];
    uint8_t cr[8];          // one field per byte: 8 = LT, 4 = GT, 2 = EQ, 1 = SO (or FU)
    uint8_t ca, ov, so, xer_bc;
    uint32_t lr, ctr, fpscr, msr;
    uint32_t gqr[8];
    uint32_t sr[16];
    uint32_t spr[1024];     // SPRs without a named field above
    uint32_t reserve;
} ppc_ctx;

typedef void (*ppc_func)(ppc_ctx *, uint8_t *);

#define R(n)   ctx->r[n]
#define PS0(n) ctx->f[n].ps0
#define PS1(n) ctx->f[n].ps1

// 0x80000000 and 0xC0000000 mirror the same physical RAM. The locked cache needs PPC_LOCKED_CACHE.
#define PPC_PHYS(a) ((uint32_t)(a) & 0x1FFFFFFFu)
#define PPC_MEM_SIZE 0x20000000u

// gcc gave up inlining these in the largest functions, so each access became a call.
#define PPC_AI static inline __attribute__((always_inline))

#if defined(PPC_MMIO_HOOK) || defined(PPC_LOCKED_CACHE)
// PPC_MMIO_HOOK sends 0xCC000000..0xCDFFFFFF to the host. PPC_LOCKED_CACHE maps 0xE0000000 to a 16 KB buffer.
#define PPC_IS_MMIO(a) (((uint32_t)(a) & 0xFE000000u) == 0xCC000000u)
#define PPC_LC_SIZE 0x4000u
uint32_t mmio_read(uint32_t a, int size);
void mmio_write(uint32_t a, uint32_t v, int size);
extern uint8_t ppc_locked_cache[PPC_LC_SIZE];
#ifdef PPC_MMIO_HOOK
#define PPC_IO(a) __builtin_expect(PPC_IS_MMIO(a), 0)
#else
#define PPC_IO(a) 0
#endif
#ifdef PPC_LOCKED_CACHE
static inline uint8_t *ppc_host(uint8_t *m, uint32_t a)
{
    if (__builtin_expect((a & ~(PPC_LC_SIZE - 1)) == 0xE0000000u, 0)) return ppc_locked_cache + (a & (PPC_LC_SIZE - 1));
    return m + PPC_PHYS(a);
}
#else
#define ppc_host(m, a) ((m) + PPC_PHYS(a))
#endif

PPC_AI uint8_t ppc_ld8(uint8_t *m, uint32_t a) { if (PPC_IO(a)) return (uint8_t)mmio_read(a, 1); return *ppc_host(m, a); }
PPC_AI uint16_t ppc_ld16(uint8_t *m, uint32_t a) { if (PPC_IO(a)) return (uint16_t)mmio_read(a, 2); uint16_t v; memcpy(&v, ppc_host(m, a), 2); return __builtin_bswap16(v); }
PPC_AI uint32_t ppc_ld32(uint8_t *m, uint32_t a) { if (PPC_IO(a)) return mmio_read(a, 4); uint32_t v; memcpy(&v, ppc_host(m, a), 4); return __builtin_bswap32(v); }
PPC_AI uint64_t ppc_ld64(uint8_t *m, uint32_t a) { if (PPC_IO(a)) { uint64_t hi = mmio_read(a, 4); return hi << 32 | mmio_read(a + 4, 4); } uint64_t v; memcpy(&v, ppc_host(m, a), 8); return __builtin_bswap64(v); }
PPC_AI void ppc_st8(uint8_t *m, uint32_t a, uint8_t v) { if (PPC_IO(a)) { mmio_write(a, v, 1); return; } *ppc_host(m, a) = v; }
PPC_AI void ppc_st16(uint8_t *m, uint32_t a, uint16_t v) { if (PPC_IO(a)) { mmio_write(a, v, 2); return; } v = __builtin_bswap16(v); memcpy(ppc_host(m, a), &v, 2); }
PPC_AI void ppc_st32(uint8_t *m, uint32_t a, uint32_t v) { if (PPC_IO(a)) { mmio_write(a, v, 4); return; } v = __builtin_bswap32(v); memcpy(ppc_host(m, a), &v, 4); }
PPC_AI void ppc_st64(uint8_t *m, uint32_t a, uint64_t v) { if (PPC_IO(a)) { mmio_write(a, (uint32_t)(v >> 32), 4); mmio_write(a + 4, (uint32_t)v, 4); return; } v = __builtin_bswap64(v); memcpy(ppc_host(m, a), &v, 8); }
#else
PPC_AI uint8_t ppc_ld8(uint8_t *m, uint32_t a) { return m[PPC_PHYS(a)]; }
PPC_AI uint16_t ppc_ld16(uint8_t *m, uint32_t a) { uint16_t v; memcpy(&v, m + PPC_PHYS(a), 2); return __builtin_bswap16(v); }
PPC_AI uint32_t ppc_ld32(uint8_t *m, uint32_t a) { uint32_t v; memcpy(&v, m + PPC_PHYS(a), 4); return __builtin_bswap32(v); }
PPC_AI uint64_t ppc_ld64(uint8_t *m, uint32_t a) { uint64_t v; memcpy(&v, m + PPC_PHYS(a), 8); return __builtin_bswap64(v); }
PPC_AI void ppc_st8(uint8_t *m, uint32_t a, uint8_t v) { m[PPC_PHYS(a)] = v; }
PPC_AI void ppc_st16(uint8_t *m, uint32_t a, uint16_t v) { v = __builtin_bswap16(v); memcpy(m + PPC_PHYS(a), &v, 2); }
PPC_AI void ppc_st32(uint8_t *m, uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(m + PPC_PHYS(a), &v, 4); }
PPC_AI void ppc_st64(uint8_t *m, uint32_t a, uint64_t v) { v = __builtin_bswap64(v); memcpy(m + PPC_PHYS(a), &v, 8); }
#endif

PPC_AI float ppc_u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
PPC_AI uint32_t ppc_f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
PPC_AI double ppc_u2d(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
PPC_AI uint64_t ppc_d2u(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }

// Single ops are done in double and rounded once. Gekko also trims frC to 25 bits for single multiplies: not modelled.
PPC_AI double ppc_rs(double x) { return (double)(float)x; }

static inline uint32_t ppc_rotl(uint32_t x, unsigned n) { n &= 31; return n ? (x << n) | (x >> (32 - n)) : x; }

static inline void ppc_cmps(ppc_ctx *ctx, int f, int32_t a, int32_t b) { ctx->cr[f] = (a < b ? 8 : a > b ? 4 : 2) | ctx->so; }
static inline void ppc_cmpu(ppc_ctx *ctx, int f, uint32_t a, uint32_t b) { ctx->cr[f] = (a < b ? 8 : a > b ? 4 : 2) | ctx->so; }
static inline void ppc_cr0(ppc_ctx *ctx, uint32_t v) { ppc_cmps(ctx, 0, (int32_t)v, 0); }
static inline void ppc_cr1(ppc_ctx *ctx) { ctx->cr[1] = (uint8_t)(ctx->fpscr >> 28); }

static inline void ppc_fcmp(ppc_ctx *ctx, int f, double a, double b)
{
    uint8_t c = (isnan(a) || isnan(b)) ? 1 : a < b ? 8 : a > b ? 4 : 2;
    ctx->cr[f] = c;
    ctx->fpscr = (ctx->fpscr & ~0xF000u) | ((uint32_t)c << 12);
}

static inline int ppc_crbit(ppc_ctx *ctx, int bi) { return (ctx->cr[bi >> 2] >> (3 - (bi & 3))) & 1; }
static inline void ppc_setcrbit(ppc_ctx *ctx, int bi, int v)
{
    uint8_t m = (uint8_t)(1 << (3 - (bi & 3)));
    ctx->cr[bi >> 2] = v ? (ctx->cr[bi >> 2] | m) : (ctx->cr[bi >> 2] & ~m);
}

static inline uint32_t ppc_get_cr(ppc_ctx *ctx)
{
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint32_t)(ctx->cr[i] & 15) << (28 - 4 * i);
    return v;
}
static inline void ppc_set_crf(ppc_ctx *ctx, unsigned crm, uint32_t v)
{
    for (int i = 0; i < 8; i++)
        if (crm & (0x80u >> i)) ctx->cr[i] = (v >> (28 - 4 * i)) & 15;
}
static inline uint32_t ppc_get_xer(ppc_ctx *ctx)
{
    return ((uint32_t)ctx->so << 31) | ((uint32_t)ctx->ov << 30) | ((uint32_t)ctx->ca << 29) | ctx->xer_bc;
}
static inline void ppc_set_xer(ppc_ctx *ctx, uint32_t v)
{
    ctx->so = (v >> 31) & 1; ctx->ov = (v >> 30) & 1; ctx->ca = (v >> 29) & 1; ctx->xer_bc = v & 0x7F;
}

static inline uint32_t ppc_sraw(ppc_ctx *ctx, uint32_t s, unsigned n)
{
    int32_t v = (int32_t)s;
    if (n & 0x20) { ctx->ca = v < 0; return v < 0 ? 0xFFFFFFFFu : 0; }
    n &= 31;
    ctx->ca = (v < 0) && n && (s & ((1u << n) - 1));
    return (uint32_t)(v >> n);
}

static inline uint32_t ppc_divw(uint32_t a, uint32_t b)
{
    if (b == 0 || (a == 0x80000000u && b == 0xFFFFFFFFu)) return ((int32_t)a < 0) ? 0xFFFFFFFFu : 0;
    return (uint32_t)((int32_t)a / (int32_t)b);
}
static inline uint32_t ppc_divwu(uint32_t a, uint32_t b) { return b ? a / b : 0; }

static inline int ppc_tw_cond(unsigned to, uint32_t a, uint32_t b)
{
    return ((to & 16) && (int32_t)a < (int32_t)b) || ((to & 8) && (int32_t)a > (int32_t)b) ||
           ((to & 4) && a == b) || ((to & 2) && a < b) || ((to & 1) && a > b);
}

// fctiw result high word matches what Dolphin and the hardware leave there.
static inline uint64_t ppc_fctiw(double x, unsigned mode)
{
    int32_t r;
    if (isnan(x) || x <= -2147483648.0) r = INT32_MIN;
    else if (x >= 2147483647.0) r = INT32_MAX;
    else {
        double t = mode == 1 ? trunc(x) : mode == 2 ? ceil(x) : mode == 3 ? floor(x) : nearbyint(x);
        r = (int32_t)t;
    }
    return 0xFFF8000000000000ull | (uint32_t)r;
}

#if defined(PPC_MMIO_HOOK) || defined(PPC_LOCKED_CACHE)
static inline void ppc_dcbz(uint8_t *m, uint32_t ea) { memset(ppc_host(m, ea & ~31u), 0, 32); }
#else
static inline void ppc_dcbz(uint8_t *m, uint32_t ea) { memset(m + PPC_PHYS(ea & ~31u), 0, 32); }
#endif

static inline void ppc_lswi(ppc_ctx *ctx, uint8_t *m, int rd, uint32_t ea, unsigned nb)
{
    int r = rd - 1;
    for (unsigned i = 0; i < nb; i++) {
        if ((i & 3) == 0) { r = (r + 1) & 31; ctx->r[r] = 0; }
        ctx->r[r] |= (uint32_t)ppc_ld8(m, ea + i) << (24 - 8 * (i & 3));
    }
}
static inline void ppc_stswi(ppc_ctx *ctx, uint8_t *m, int rs, uint32_t ea, unsigned nb)
{
    int r = rs - 1;
    for (unsigned i = 0; i < nb; i++) {
        if ((i & 3) == 0) r = (r + 1) & 31;
        ppc_st8(m, ea + i, (uint8_t)(ctx->r[r] >> (24 - 8 * (i & 3))));
    }
}

// GQR quantisation: types 4/5/6/7 are u8/u16/s8/s16, anything else is float.
static inline int ppc_qsize(unsigned t) { return (t == 4 || t == 6) ? 1 : (t == 5 || t == 7) ? 2 : 4; }
static inline int ppc_qscale(unsigned s) { s &= 63; return (s & 32) ? (int)s - 64 : (int)s; }

// x * 2^n, exact for the 8 and 16-bit values and scales here, as ldexp is, without the libm call.
PPC_AI double ppc_pow2(int n) { return ppc_u2d((uint64_t)(1023 + n) << 52); }

static inline double ppc_dequant(uint8_t *m, uint32_t ea, unsigned t, int sc)
{
    switch (t) {
    case 4: return (double)ppc_ld8(m, ea) * ppc_pow2(-sc);
    case 5: return (double)ppc_ld16(m, ea) * ppc_pow2(-sc);
    case 6: return (double)(int8_t)ppc_ld8(m, ea) * ppc_pow2(-sc);
    case 7: return (double)(int16_t)ppc_ld16(m, ea) * ppc_pow2(-sc);
    default: return (double)ppc_u2f(ppc_ld32(m, ea));
    }
}

static inline double ppc_qclamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static inline void ppc_quant(uint8_t *m, uint32_t ea, unsigned t, int sc, double v)
{
    if (t >= 4) v = v * ppc_pow2(sc);
    switch (t) {
    case 4: ppc_st8(m, ea, (uint8_t)ppc_qclamp(v, 0, 255)); break;
    case 5: ppc_st16(m, ea, (uint16_t)ppc_qclamp(v, 0, 65535)); break;
    case 6: ppc_st8(m, ea, (uint8_t)(int8_t)ppc_qclamp(v, -128, 127)); break;
    case 7: ppc_st16(m, ea, (uint16_t)(int16_t)ppc_qclamp(v, -32768, 32767)); break;
    default: ppc_st32(m, ea, ppc_f2u((float)v)); break;
    }
}

PPC_AI void ppc_psq_l(ppc_ctx *ctx, uint8_t *m, int fd, uint32_t ea, int w, int i)
{
    uint32_t g = ctx->gqr[i];
    unsigned t = (g >> 16) & 7;
    if (t < 4) {
        // types 0..3 are float: the common case stays inline
        double a = (double)ppc_u2f(ppc_ld32(m, ea));
        double b = w ? 1.0 : (double)ppc_u2f(ppc_ld32(m, ea + 4));
        ctx->f[fd].ps0 = a;
        ctx->f[fd].ps1 = b;
        return;
    }
    int sc = ppc_qscale(g >> 24);
    double a = ppc_dequant(m, ea, t, sc);
    double b = w ? 1.0 : ppc_dequant(m, ea + ppc_qsize(t), t, sc);
    ctx->f[fd].ps0 = a;
    ctx->f[fd].ps1 = b;
}

PPC_AI void ppc_psq_st(ppc_ctx *ctx, uint8_t *m, int fs, uint32_t ea, int w, int i)
{
    uint32_t g = ctx->gqr[i];
    unsigned t = g & 7;
    if (t < 4) {
        ppc_st32(m, ea, ppc_f2u((float)ctx->f[fs].ps0));
        if (!w) ppc_st32(m, ea + 4, ppc_f2u((float)ctx->f[fs].ps1));
        return;
    }
    int sc = ppc_qscale(g >> 8);
    ppc_quant(m, ea, t, sc, ctx->f[fs].ps0);
    if (!w) ppc_quant(m, ea + ppc_qsize(t), t, sc, ctx->f[fs].ps1);
}

// Provided by ppc_rt.c and the generated lookup table.
ppc_func ppc_lookup(uint32_t addr);
void ppc_call(ppc_ctx *ctx, uint8_t *mem, uint32_t target);
void ppc_dispatch_fault(ppc_ctx *ctx, uint8_t *mem, uint32_t target);
void ppc_unknown(ppc_ctx *ctx, uint8_t *mem, uint32_t pc, uint32_t word);
void ppc_trap(ppc_ctx *ctx, uint8_t *mem, uint32_t pc);
void ppc_syscall(ppc_ctx *ctx, uint8_t *mem, uint32_t pc);
void ppc_rfi(ppc_ctx *ctx, uint8_t *mem, uint32_t pc);
void ppc_dcbz_l(ppc_ctx *ctx, uint8_t *mem, uint32_t ea);
uint64_t ppc_timebase(ppc_ctx *ctx);
extern unsigned long ppc_fault_count;

#endif
