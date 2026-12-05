// ppc_rt.c: default runtime hooks for lifted code (indirect calls, traps, timebase)
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include "ppc_ctx.h"

unsigned long ppc_fault_count;

static void fault(const char *what, uint32_t pc, uint32_t extra)
{
    if (ppc_fault_count++ < 16)
        fprintf(stderr, "ppc fault: %s at %08x (%08x)\n", what, pc, extra);
}

// A host runtime overrides this to raise a guest exception or stop the game.
__attribute__((weak)) void ppc_dispatch_fault(ppc_ctx *ctx, uint8_t *mem, uint32_t target)
{
    (void)mem;
    fault("call to unlifted function", ctx->lr - 4, target);
}

void ppc_call(ppc_ctx *ctx, uint8_t *mem, uint32_t target)
{
    ppc_func f = ppc_lookup(target);
    if (f) f(ctx, mem);
    else ppc_dispatch_fault(ctx, mem, target);
}

void ppc_unknown(ppc_ctx *ctx, uint8_t *mem, uint32_t pc, uint32_t word) { (void)ctx; (void)mem; fault("unknown instruction", pc, word); }
void ppc_trap(ppc_ctx *ctx, uint8_t *mem, uint32_t pc) { (void)ctx; (void)mem; fault("trap", pc, 0); }
void ppc_syscall(ppc_ctx *ctx, uint8_t *mem, uint32_t pc) { (void)ctx; (void)mem; fault("sc", pc, 0); }
void ppc_rfi(ppc_ctx *ctx, uint8_t *mem, uint32_t pc) { (void)ctx; (void)mem; fault("rfi", pc, 0); }

// Locked cache is not mapped yet, so treat the line as ordinary RAM.
void ppc_dcbz_l(ppc_ctx *ctx, uint8_t *mem, uint32_t ea) { (void)ctx; ppc_dcbz(mem, ea); }

uint64_t ppc_timebase(ppc_ctx *ctx) { (void)ctx; static uint64_t tb; return tb += 64; }
