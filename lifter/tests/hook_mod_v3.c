// hook_mod_v3.c: example mod for v3: replaces strlen, counts one switch case, skips two instructions
// SPDX-License-Identifier: GPL-3.0-or-later
#include "funcs.h"

int case0_hits;
uint32_t case0_pc;

int on_case0(ppc_ctx *ctx, uint8_t *mem, uint32_t pc) { (void)ctx; (void)mem; case0_hits++; case0_pc = pc; return 0; }

// Skips "li r3, 0x10b" and sets its own result.
int skip_case1(ppc_ctx *ctx, uint8_t *mem, uint32_t pc) { (void)mem; (void)pc; ctx->r[3] = 0x777; return 1; }

// Skips a blr, so case 2 runs on into case 3.
int skip_blr(ppc_ctx *ctx, uint8_t *mem, uint32_t pc) { (void)ctx; (void)mem; (void)pc; return 1; }

#ifdef WITH_REPLACE
void fn_802fa418(ppc_ctx *ctx, uint8_t *mem)
{
    fn_802fa418_orig(ctx, mem);
    ctx->r[3] += 1000;
}
#endif
