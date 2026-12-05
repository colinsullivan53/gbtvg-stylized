// hook_test_v3.c: proves a weak-symbol replacement and v3 mid hooks (guest pc argument, skip by return value)
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include "ppc_ctx.h"
#include "funcs.h"

extern int case0_hits;
extern uint32_t case0_pc;

static void load_dol(uint8_t *mem, const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); exit(2); }
    uint8_t h[0x100];
    if (fread(h, 1, sizeof h, fp) != sizeof h) exit(2);
    for (int i = 0; i < 18; i++) {
        uint32_t off = ppc_ld32(h, 4 * i), addr = ppc_ld32(h, 72 + 4 * i), size = ppc_ld32(h, 144 + 4 * i);
        if (!size) continue;
        fseek(fp, off, SEEK_SET);
        if (fread(mem + PPC_PHYS(addr), 1, size, fp) != size) exit(2);
    }
    fclose(fp);
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    uint8_t *mem = calloc(1, PPC_MEM_SIZE);
    static ppc_ctx c;
    ppc_ctx *ctx = &c;
    load_dol(mem, argv[1]);
    memcpy(mem + PPC_PHYS(0x81000000u), "abc", 4);
#ifdef WITH_REPLACE
    uint32_t want = 1003;
#else
    uint32_t want = 3;
#endif
    ctx->r[1] = 0x81700000u; ctx->r[3] = 0x81000000u;
    fn_802fa418(ctx, mem);
    uint32_t direct = ctx->r[3];
    ctx->r[3] = 0x81000000u; ctx->lr = 0xDEAD0000u;
    ppc_call(ctx, mem, 0x802fa418u);
    uint32_t viadispatch = ctx->r[3];
    int ok = direct == want && viadispatch == want;
    printf("replace: strlen(\"abc\") direct %u, via dispatch %u, want %u: %s\n", direct, viadispatch, want, ok ? "ok" : "FAIL");
    uint32_t r[3];
    for (uint32_t s = 0; s < 3; s++) { ctx->r[3] = s; fn_8032314c(ctx, mem); r[s] = ctx->r[3]; }
    int ok2 = case0_hits == 1 && case0_pc == 0x8032316cu && r[0] == 0 && r[1] == 0x777 && r[2] == 0x109;
    printf("mid hooks: hits %d at pc %08x; skips at 80323174, 80323180; inputs 0,1,2 give %x %x %x, want 0 777 109: %s\n", case0_hits, case0_pc, r[0], r[1], r[2], ok2 ? "ok" : "FAIL");
    return !(ok && ok2);
}
