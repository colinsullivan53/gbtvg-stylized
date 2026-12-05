// ppc_rt_v3.c: weak defaults for the MMIO, locked-cache and poll symbols that v3 output and the header macros use
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include "ppc_v3.h"

// A host runtime defines the strong versions. These only report the access.
__attribute__((weak)) uint32_t mmio_read(uint32_t a, int size)
{
    if (ppc_fault_count++ < 16) fprintf(stderr, "ppc fault: mmio read %08x size %d\n", a, size);
    return 0;
}

__attribute__((weak)) void mmio_write(uint32_t a, uint32_t v, int size)
{
    if (ppc_fault_count++ < 16) fprintf(stderr, "ppc fault: mmio write %08x = %08x size %d\n", a, v, size);
}

__attribute__((weak)) uint8_t ppc_locked_cache[0x4000];

// Test builds with PPC_POLL only need the budget to refill.
__attribute__((weak)) int32_t ppc_poll_budget = 20000;
__attribute__((weak)) void ppc_poll(ppc_ctx *ctx, uint8_t *mem) { (void)ctx; (void)mem; ppc_poll_budget = 20000; }
