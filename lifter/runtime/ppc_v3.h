// ppc_v3.h: helpers for ppc2c_v3 output: direct MMIO access at static sites and the Gekko FPU
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PPC_V3_H
#define PPC_V3_H

#include "ppc_ctx.h"
#include "ppc_fpu.h"

// gcc binds a direct self-call in a weak function to a .localalias. The opaque copy keeps it interposable.
static inline ppc_func ppc_interpose(ppc_func f) { __asm__("" : "+r"(f)); return f; }

uint32_t mmio_read(uint32_t a, int size);
void mmio_write(uint32_t a, uint32_t v, int size);

// PPC_POLL: each function entry counts down a budget, and the host runs interrupts when it is spent.
#ifdef PPC_POLL
#ifdef __ELF__
extern int32_t ppc_poll_budget __attribute__((visibility("hidden")));
#else
extern int32_t ppc_poll_budget;
#endif
void ppc_poll(ppc_ctx *ctx, uint8_t *mem);
#define PPC_ENTRY_POLL() do { if (__builtin_expect(--ppc_poll_budget < 0, 0)) ppc_poll(ctx, mem); } while (0)
#else
#define PPC_ENTRY_POLL() ((void)0)
#endif

// The lifter proved these addresses are hardware registers, so there is no range test.
static inline uint8_t ppc_io_ld8(uint8_t *m, uint32_t a) { (void)m; return (uint8_t)mmio_read(a, 1); }
static inline uint16_t ppc_io_ld16(uint8_t *m, uint32_t a) { (void)m; return (uint16_t)mmio_read(a, 2); }
static inline uint32_t ppc_io_ld32(uint8_t *m, uint32_t a) { (void)m; return mmio_read(a, 4); }
static inline uint64_t ppc_io_ld64(uint8_t *m, uint32_t a) { (void)m; uint64_t hi = mmio_read(a, 4); return hi << 32 | mmio_read(a + 4, 4); }
static inline void ppc_io_st8(uint8_t *m, uint32_t a, uint8_t v) { (void)m; mmio_write(a, v, 1); }
static inline void ppc_io_st16(uint8_t *m, uint32_t a, uint16_t v) { (void)m; mmio_write(a, v, 2); }
static inline void ppc_io_st32(uint8_t *m, uint32_t a, uint32_t v) { (void)m; mmio_write(a, v, 4); }
static inline void ppc_io_st64(uint8_t *m, uint32_t a, uint64_t v) { (void)m; mmio_write(a, (uint32_t)(v >> 32), 4); mmio_write(a + 4, (uint32_t)v, 4); }

static inline double ppc_io_dequant(uint32_t ea, unsigned t, int sc)
{
    switch (t) {
    case 4: return ldexp((double)(uint8_t)mmio_read(ea, 1), -sc);
    case 5: return ldexp((double)(uint16_t)mmio_read(ea, 2), -sc);
    case 6: return ldexp((double)(int8_t)mmio_read(ea, 1), -sc);
    case 7: return ldexp((double)(int16_t)mmio_read(ea, 2), -sc);
    default: return (double)ppc_u2f(mmio_read(ea, 4));
    }
}

static inline void ppc_io_quant(uint32_t ea, unsigned t, int sc, double v)
{
    if (t >= 4) v = ldexp(v, sc);
    switch (t) {
    case 4: mmio_write(ea, (uint8_t)ppc_qclamp(v, 0, 255), 1); break;
    case 5: mmio_write(ea, (uint16_t)ppc_qclamp(v, 0, 65535), 2); break;
    case 6: mmio_write(ea, (uint8_t)(int8_t)ppc_qclamp(v, -128, 127), 1); break;
    case 7: mmio_write(ea, (uint16_t)(int16_t)ppc_qclamp(v, -32768, 32767), 2); break;
    default: mmio_write(ea, ppc_f2u((float)v), 4); break;
    }
}

static inline void ppc_io_psq_l(ppc_ctx *ctx, uint8_t *m, int fd, uint32_t ea, int w, int i)
{
    (void)m;
    uint32_t g = ctx->gqr[i];
    unsigned t = (g >> 16) & 7;
    int sc = ppc_qscale(g >> 24);
    double a = ppc_io_dequant(ea, t, sc);
    double b = w ? 1.0 : ppc_io_dequant(ea + ppc_qsize(t), t, sc);
    ctx->f[fd].ps0 = a;
    ctx->f[fd].ps1 = b;
}

static inline void ppc_io_psq_st(ppc_ctx *ctx, uint8_t *m, int fs, uint32_t ea, int w, int i)
{
    (void)m;
    uint32_t g = ctx->gqr[i];
    unsigned t = g & 7;
    int sc = ppc_qscale(g >> 8);
    ppc_io_quant(ea, t, sc, ctx->f[fs].ps0);
    if (!w) ppc_io_quant(ea + ppc_qsize(t), t, sc, ctx->f[fs].ps1);
}

#endif
