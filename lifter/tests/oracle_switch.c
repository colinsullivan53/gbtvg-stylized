// oracle_switch.c: runs lifted switch-table functions against references read by hand from the disassembly
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include "ppc_ctx.h"
#include "funcs.h"

static uint8_t *mem;
static ppc_ctx cpu, *const ctx = &cpu;
static int fails, cases;

#define STACK 0x81700000u
#define TVFMT 0x80768e88u   // r13 - 0x3f18, read by VIGetTvFormat

static void load_dol(const char *path)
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

static uint32_t run(ppc_func f, uint32_t r3, uint32_t r4)
{
    memset(&cpu, 0, sizeof cpu);
    ctx->r[1] = STACK; ctx->r[2] = 0x80771060u; ctx->r[13] = 0x8076cda0u; ctx->msr = 0x2000;
    ctx->r[3] = r3; ctx->r[4] = r4; ctx->r[31] = 0x31313131u; ctx->lr = 0xDEAD0000u;
    f(ctx, mem);
    if (ctx->r[1] != STACK || ctx->r[31] != 0x31313131u) { cases++; fails++; printf("  frame not restored\n"); }
    return ctx->r[3];
}

static void check(const char *name, uint32_t in, uint32_t got, uint32_t want)
{
    cases++;
    if (got != want) { fails++; if (fails < 20) printf("  FAIL %s(%u) = %x, want %x\n", name, in, got, want); }
}

static const uint32_t probes[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 31, 255,
                                   0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFDu, 0xFFFFFFFEu, 0xFFFFFFFFu };
#define NP (int)(sizeof probes / sizeof probes[0])

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    mem = calloc(1, PPC_MEM_SIZE);
    load_dol(argv[1]);
    int f0, c0;

    // gap_convert_btm_status: if (s > 8) 0x114, else table.
    static const uint32_t gap[9] = { 0, 0x10b, 0x103, 0x114, 0x109, 0x109, 0x10c, 0x10d, 0x115 };
    f0 = fails; c0 = cases;
    for (int i = 0; i < NP; i++) { uint32_t s = probes[i]; check("gap_convert", s, run(fn_8032314c, s, 0), s > 8 ? 0x114 : gap[s]); }
    printf("%-22s %4d cases, %d failed\n", "gap_convert_btm_status", cases - c0, fails - f0);

    // FUN_8039414c: i = v - 3 (unsigned); if (i > 13) 0x2a, else table.
    static const uint32_t m14[14] = { 0x32, 0x32, 0x32, 0x36, 0x36, 0x36, 0x5a, 0x2e, 0x36, 0x34, 0x4a, 0x4a, 0x36, 0x3e };
    f0 = fails; c0 = cases;
    for (int i = 0; i < NP; i++) { uint32_t v = probes[i], k = v - 3; check("8039414c", v, run(fn_8039414c, v, 0), k > 13 ? 0x2a : m14[k]); }
    printf("%-22s %4d cases, %d failed\n", "FUN_8039414c", cases - c0, fails - f0);

    // FUN_800f81f8: returns r3 plus a member offset chosen by r4; r4 > 9 takes 0x40.
    static const uint32_t off[10] = { 0x40, 0x88, 0xd0, 0x118, 0x160, 0x1f0, 0x280, 0x1a8, 0x238, 0x2c8 };
    f0 = fails; c0 = cases;
    for (int i = 0; i < NP; i++)
        for (uint32_t base = 0x80001000u; base < 0x80001003u; base++) {
            uint32_t k = probes[i];
            check("800f81f8", k, run(fn_800f81f8, base, k), base + (k > 9 ? 0x40 : off[k]));
        }
    printf("%-22s %4d cases, %d failed\n", "FUN_800f81f8", cases - c0, fails - f0);

    // VIGetTvFormat: global 0,3,6,7,8 -> 0; 1,4 -> 1; 2 -> 2; 5 -> 5; above 8 unchanged. Calls the interrupt pair.
    f0 = fails; c0 = cases;
    for (int i = 0; i < NP; i++) {
        uint32_t v = probes[i], want = v > 8 ? v : (v == 1 || v == 4) ? 1 : (v == 2 || v == 5) ? v : 0;
        ppc_st32(mem, TVFMT, v);
        check("VIGetTvFormat", v, run(fn_803914a0, 0, 0), want);
    }
    printf("%-22s %4d cases, %d failed\n", "VIGetTvFormat", cases - c0, fails - f0);

    printf("SWITCH TOTAL %d cases, %d failed, %lu runtime faults\n", cases, fails, ppc_fault_count);
    return fails != 0 || ppc_fault_count != 0;
}
