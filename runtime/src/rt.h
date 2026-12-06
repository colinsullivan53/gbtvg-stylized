// rt.h: shared declarations for the native runtime
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef RT_H
#define RT_H
#include <stdarg.h>
#include <stdio.h>
#include "ppc_ctx.h"

#define RT_TB_START 0x100000000ull

extern uint8_t *gmem;
extern int rt_trace_print;
extern uint64_t rt_calls;
extern int rt_verbose;
extern unsigned rt_speed;

// Lifted code calls ppc_poll when the budget runs out (see the lifter ppc_v3.h).
#ifdef __ELF__
extern int32_t ppc_poll_budget __attribute__((visibility("hidden")));
#else
extern int32_t ppc_poll_budget;
#endif
void ppc_poll(ppc_ctx *ctx, uint8_t *mem);

void rt_init_trace(void);
uint32_t rt_guest_of(void *fn);
void rt_trace_guest(uint32_t a);
void rt_dump_trace(void);
void rt_fatal(ppc_ctx *ctx, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
void rt_clock_init(void);
uint64_t rt_ticks(void);
uint64_t rt_host_ns(void);
void rt_once(uint32_t addr, const char *what);
void rt_watch(uint32_t ga);
void rt_watch_report(void);
int rt_exe_dir(char *out, size_t n);

// mem.c
uint32_t mem_load_dol(const char *path);
void mem_setup_lowmem(const char *sysdir);
static inline void *gptr(uint32_t a) { return gmem + PPC_PHYS(a); }
static inline uint32_t rd32(uint32_t a) { return ppc_ld32(gmem, a); }
static inline void wr32(uint32_t a, uint32_t v) { ppc_st32(gmem, a, v); }
static inline uint16_t rd16(uint32_t a) { return ppc_ld16(gmem, a); }
static inline void wr16(uint32_t a, uint16_t v) { ppc_st16(gmem, a, v); }
static inline uint8_t rd8(uint32_t a) { return ppc_ld8(gmem, a); }
static inline void wr8(uint32_t a, uint8_t v) { ppc_st8(gmem, a, v); }

// hle_os.c
void guest_call(ppc_ctx *ctx, uint32_t fn, uint32_t a0, uint32_t a1);
void irq_pending_run(ppc_ctx *ctx);
void irq_post(uint32_t fn, uint32_t a0, uint32_t a1);
// From a host thread without the baton: a1 is the OS context (0x800000E4) when the guest takes the interrupt.
void irq_post_ctx(uint32_t fn, uint32_t a0);
void guest_format(ppc_ctx *ctx, char *out, size_t n, uint32_t fmt, int gpr, int fpr, uint32_t va);
extern int irq_enabled;

// mmio.c
void mmio_report(void);
extern uint64_t gx_fifo_bytes, gx_fifo_frame_bytes;

// hle_vi.c
extern uint32_t vi_retrace_count;

// HLE override: a strong definition replaces the weak lifted function of the same address.
#define HLE(addr) void fn_##addr(ppc_ctx *ctx, uint8_t *mem); \
    void fn_##addr(ppc_ctx *ctx, uint8_t *mem)
#define HLE_ENTER(addr) do { (void)mem; rt_trace_guest(0x##addr##u); } while (0)
// A stub that logs once and returns a fixed r3.
#define STUB(addr, name, ret) HLE(addr) { HLE_ENTER(addr); rt_once(0x##addr##u, "stub " name); ctx->r[3] = (ret); }
#define NOP(addr, name) HLE(addr) { HLE_ENTER(addr); rt_once(0x##addr##u, "nop " name); }

#endif
