// oracle.c: runs lifted main.dol functions against independent C references
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include "ppc_ctx.h"
#include "funcs.h"

static uint8_t *mem;
static ppc_ctx cpu;
static ppc_ctx *const ctx = &cpu;
static int fails, cases;

#define BUF_A 0x81000000u
#define BUF_B 0x81100000u
#define STACK 0x81700000u

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)rng; }
static float frnd(float lo, float hi) { return lo + (hi - lo) * (rnd() / 4294967296.0f); }

static void load_dol(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); exit(2); }
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    uint8_t *d = malloc(n);
    fseek(fp, 0, SEEK_SET);
    if (fread(d, 1, n, fp) != (size_t)n) exit(2);
    fclose(fp);
    for (int i = 0; i < 18; i++) {
        uint32_t off = __builtin_bswap32(((uint32_t *)d)[i]);
        uint32_t addr = __builtin_bswap32(((uint32_t *)d)[18 + i]);
        uint32_t size = __builtin_bswap32(((uint32_t *)d)[36 + i]);
        if (size) memcpy(mem + PPC_PHYS(addr), d + off, size);
    }
    free(d);
}

static void reset(void)
{
    memset(&cpu, 0, sizeof cpu);
    ctx->r[1] = STACK;
    ctx->r[2] = 0x80771060u;
    ctx->r[13] = 0x8076cda0u;
    ctx->msr = 0x2000;   // FP available
}

static void call(ppc_func f)
{
    ctx->lr = 0xDEAD0000u;
    ctx->r[1] = STACK;
    f(ctx, mem);
    if (ctx->r[1] != STACK) { printf("  stack not balanced: r1=%08x\n", ctx->r[1]); fails++; }
}

static void check(int ok, const char *what, int a, int b)
{
    cases++;
    if (!ok) { if (fails < 20) printf("  FAIL %s (%d, %d)\n", what, a, b); fails++; }
}

static int sgn(int v) { return (v > 0) - (v < 0); }
static uint8_t *g(uint32_t a) { return mem + PPC_PHYS(a); }
static float gf(uint32_t a) { return ppc_u2f(ppc_ld32(mem, a)); }
static void sf(uint32_t a, float v) { ppc_st32(mem, a, ppc_f2u(v)); }

static void report(const char *name, int f0, int c0)
{
    printf("%-14s %5d cases, %d failed\n", name, cases - c0, fails - f0);
}

/* ---- memory and string ---- */

static void test_copy(const char *name, ppc_func fn, int is_fill)
{
    int f0 = fails, c0 = cases;
    static uint8_t ref[8192];
    int sizes[] = {0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129,
                   130, 200, 255, 256, 257, 511, 1000, 1023, 4096, 4103};
    for (unsigned si = 0; si < sizeof sizes / sizeof *sizes; si++)
        for (int sa = 0; sa < 8; sa++)
            for (int da = 0; da < 8; da++) {
                int n = sizes[si];
                uint32_t src = BUF_A + sa, dst = BUF_B + 64 + da;
                for (int i = 0; i < n + 64; i++) g(src)[i] = (uint8_t)rnd();
                memset(g(BUF_B), 0xAA, n + 256);
                memset(ref, 0xAA, n + 256);
                int val = rnd() & 0xFF;
                if (is_fill) memset(ref + 64 + da, val, n);
                else memcpy(ref + 64 + da, g(src), n);
                ctx->r[3] = dst; ctx->r[4] = is_fill ? (uint32_t)val : src; ctx->r[5] = n;
                call(fn);
                check(memcmp(g(BUF_B), ref, n + 256) == 0, name, n, da * 8 + sa);
                if (fn != fn_8000429c) check(ctx->r[3] == dst, "return value", n, 0);
                if (is_fill) break;
            }
    report(name, f0, c0);
}

static const char *words[] = {"", "a", "ab", "abc", "Hello", "hello", "HELLO", "hell", "help",
                              "ghostbusters", "Ghostbusters", "slimer", "slime", "zzz", "abcdefghijklmnopqrstuvwxyz0123456789",
                              "stay puft", "Stay Puft Marshmallow Man"};
#define NW (int)(sizeof words / sizeof *words)

static void put(uint32_t a, const char *s) { strcpy((char *)g(a), s); }

static void test_strings(void)
{
    int f0 = fails, c0 = cases;
    for (int i = 0; i < NW; i++)
        for (int off = 0; off < 4; off++) {
            put(BUF_A + off, words[i]);
            ctx->r[3] = BUF_A + off; call(fn_802fa418);
            check(ctx->r[3] == strlen(words[i]), "strlen", i, off);
        }
    report("strlen", f0, c0);

    f0 = fails; c0 = cases;
    for (int i = 0; i < NW; i++)
        for (int j = 0; j < NW; j++) {
            put(BUF_A + (i & 3), words[i]); put(BUF_B + (j & 3), words[j]);
            ctx->r[3] = BUF_A + (i & 3); ctx->r[4] = BUF_B + (j & 3); call(fn_802f0ff0);
            check(sgn((int32_t)ctx->r[3]) == sgn(strcmp(words[i], words[j])), "strcmp", i, j);
            for (int n = 0; n < 8; n++) {
                ctx->r[3] = BUF_A + (i & 3); ctx->r[4] = BUF_B + (j & 3); ctx->r[5] = n; call(fn_802f110c);
                check(sgn((int32_t)ctx->r[3]) == sgn(strncmp(words[i], words[j], n)), "strncmp", i, j * 8 + n);
            }
            ctx->r[3] = BUF_A + (i & 3); ctx->r[4] = BUF_B + (j & 3); call(fn_8013cecc);
            check(sgn((int32_t)ctx->r[3]) == sgn(strcasecmp(words[i], words[j])), "stricmp", i, j);
            int n = (int)strlen(words[i]) + 1, m = (int)strlen(words[j]) + 1, k = n < m ? n : m;
            ctx->r[3] = BUF_A + (i & 3); ctx->r[4] = BUF_B + (j & 3); ctx->r[5] = k; call(fn_802ece90);
            check(sgn((int32_t)ctx->r[3]) == sgn(memcmp(words[i], words[j], k)), "memcmp", i, j);
        }
    report("cmp x4", f0, c0);

    f0 = fails; c0 = cases;
    char ref[256];
    for (int i = 0; i < NW; i++)
        for (int j = 0; j < NW; j++) {
            memset(g(BUF_B), 0x55, 256); memset(ref, 0x55, 256);
            put(BUF_A, words[i]);
            ctx->r[3] = BUF_B + 1; ctx->r[4] = BUF_A; call(fn_802f0e74);
            strcpy(ref + 1, words[i]);
            check(ctx->r[3] == BUF_B + 1 && memcmp(g(BUF_B), ref, 256) == 0, "strcpy", i, j);
            put(BUF_A, words[j]);
            ctx->r[3] = BUF_B + 1; ctx->r[4] = BUF_A; call(fn_802f0f78);
            strcat(ref + 1, words[j]);
            check(ctx->r[3] == BUF_B + 1 && memcmp(g(BUF_B), ref, 256) == 0, "strcat", i, j);
            int n = j % 12;
            ctx->r[3] = BUF_B + 100; ctx->r[4] = BUF_A; ctx->r[5] = n; call(fn_802f0f34);
            strncpy(ref + 100, words[j], n);
            check(ctx->r[3] == BUF_B + 100 && memcmp(g(BUF_B), ref, 256) == 0, "strncpy", i, j);
        }
    report("strcpy x3", f0, c0);

    f0 = fails; c0 = cases;
    for (int i = 0; i < NW; i++)
        for (int c = 0; c < 128; c += 3) {
            put(BUF_A, words[i]);
            const char *p = strchr(words[i], c), *q = strrchr(words[i], c);
            ctx->r[3] = BUF_A; ctx->r[4] = c; call(fn_802f114c);
            check(ctx->r[3] == (p ? BUF_A + (uint32_t)(p - words[i]) : 0), "strchr", i, c);
            ctx->r[3] = BUF_A; ctx->r[4] = c; call(fn_802f117c);
            check(ctx->r[3] == (q ? BUF_A + (uint32_t)(q - words[i]) : 0), "strrchr", i, c);
            int n = (int)strlen(words[i]);
            const char *r = memchr(words[i], c, n);
            ctx->r[3] = BUF_A; ctx->r[4] = c; ctx->r[5] = n; call(fn_802ece38);
            check(ctx->r[3] == (r ? BUF_A + (uint32_t)(r - words[i]) : 0), "memchr", i, c);
        }
    report("search x3", f0, c0);

    f0 = fails; c0 = cases;
    static uint8_t buf[600];
    for (int n = 0; n < 300; n += 7)
        for (int d = -9; d <= 9; d++) {
            for (int i = 0; i < 600; i++) buf[i] = (uint8_t)rnd();
            memcpy(g(BUF_A), buf, 600);
            memmove(buf + 150 + d, buf + 150, n);
            ctx->r[3] = BUF_A + 150 + d; ctx->r[4] = BUF_A + 150; ctx->r[5] = n; call(fn_802ecd6c);
            check(ctx->r[3] == BUF_A + 150 + d && memcmp(g(BUF_A), buf, 600) == 0, "memmove", n, d);
        }
    report("memmove", f0, c0);
}

/* ---- save CRC-32: poly 0x04C11DB7, MSB first, init 0, no final XOR ---- */

static uint32_t crc_ref(uint32_t c, const uint8_t *p, int n)
{
    while (n-- > 0) {
        c ^= (uint32_t)*p++ << 24;
        for (int k = 0; k < 8; k++) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
    }
    return c;
}

static void test_crc(void)
{
    int f0 = fails, c0 = cases;
    for (int t = 0; t < 200; t++) {
        int n = t < 40 ? t : (int)(rnd() % 0x2C1C);
        for (int i = 0; i < n; i++) g(BUF_A)[i] = (uint8_t)rnd();
        ppc_st32(mem, BUF_B, 0);
        ctx->r[3] = BUF_B; call(fn_800194c4);
        int half = n / 3;
        ctx->r[3] = BUF_B; ctx->r[4] = BUF_A; ctx->r[5] = half; call(fn_800194d0);
        ctx->r[3] = BUF_B; ctx->r[4] = BUF_A + half; ctx->r[5] = n - half; call(fn_800194d0);
        check(ppc_ld32(mem, BUF_B) == crc_ref(0, g(BUF_A), n), "crc32", n, t);
    }
    report("save crc32", f0, c0);
}

/* ---- PSMTX: Mtx is float[3][4], row major ---- */

typedef float Mtx[3][4];
static double maxerr;

static void put_m(uint32_t a, Mtx m) { for (int i = 0; i < 12; i++) sf(a + 4 * i, m[i / 4][i % 4]); }
static void get_m(uint32_t a, Mtx m) { for (int i = 0; i < 12; i++) m[i / 4][i % 4] = gf(a + 4 * i); }
static void rnd_m(Mtx m) { for (int i = 0; i < 12; i++) m[i / 4][i % 4] = frnd(-10, 10); }

static struct { const char *name; double err; } errs[16];

static void note_err(const char *name, double e)
{
    int i = 0;
    while (errs[i].name && strcmp(errs[i].name, name)) i++;
    errs[i].name = name;
    if (e > errs[i].err) errs[i].err = e;
}

static void cmp_f(const char *name, const float *got, const float *want, int n, float tol, int t)
{
    int ok = 1;
    for (int i = 0; i < n; i++) {
        double e = fabs((double)got[i] - want[i]);
        double rel = e / (fabs(want[i]) > 1 ? fabs(want[i]) : 1);
        if (rel > maxerr) maxerr = rel;
        note_err(name, rel);
        if (!(rel <= tol)) ok = 0;
    }
    check(ok, name, t, 0);
}

static void test_mtx(void)
{
    int f0 = fails, c0 = cases;
    Mtx a, b, ab, got;
    maxerr = 0;
    for (int t = 0; t < 2000; t++) {
        rnd_m(a); rnd_m(b);
        put_m(BUF_A, a); put_m(BUF_A + 64, b);
        ctx->r[3] = BUF_A; ctx->r[4] = BUF_A + 64; ctx->r[5] = BUF_B; call(fn_8037670c);
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 4; j++)
                ab[i][j] = (float)((double)a[i][0] * b[0][j] + (double)a[i][1] * b[1][j] + (double)a[i][2] * b[2][j] + (j == 3 ? a[i][3] : 0));
        get_m(BUF_B, got);
        cmp_f("PSMTXConcat", &got[0][0], &ab[0][0], 12, 1e-5f, t);

        // References are exact double sums rounded once to float.
        // Concat in place (ab == a) uses the same memory for input and output.
        ctx->r[3] = BUF_A; ctx->r[4] = BUF_A + 64; ctx->r[5] = BUF_A; call(fn_8037670c);
        get_m(BUF_A, got);
        cmp_f("PSMTXConcat in place", &got[0][0], &ab[0][0], 12, 1e-5f, t);
        put_m(BUF_A, a);

        float v[3] = {frnd(-10, 10), frnd(-10, 10), frnd(-10, 10)}, r[3], rs[3], gv[3];
        for (int i = 0; i < 3; i++) {
            sf(BUF_A + 128 + 4 * i, v[i]);
            r[i] = (float)((double)a[i][0] * v[0] + (double)a[i][1] * v[1] + (double)a[i][2] * v[2] + a[i][3]);
            rs[i] = a[i][0] * v[0] + a[i][1] * v[1] + a[i][2] * v[2];
        }
        ctx->r[3] = BUF_A; ctx->r[4] = BUF_A + 128; ctx->r[5] = BUF_B; call(fn_80376af4);
        for (int i = 0; i < 3; i++) gv[i] = gf(BUF_B + 4 * i);
        cmp_f("PSMTXMultVec", gv, r, 3, 1e-5f, t);
        (void)rs;

        // 80376b48 is named PSMTXMultVecSR in the names file but its code is C_MTXOrtho(m, t, b, l, r, n, f).
        float ot = frnd(1, 10), ob = frnd(-10, -1), ol = frnd(-10, -1), orr = frnd(1, 10), on = frnd(0.1f, 1), of = frnd(2, 100);
        float om[16] = {2 / (orr - ol), 0, 0, -(orr + ol) / (orr - ol), 0, 2 / (ot - ob), 0, -(ot + ob) / (ot - ob),
                        0, 0, -1 / (of - on), -of / (of - on), 0, 0, 0, 1}, go[16];
        ctx->r[3] = BUF_B; PS0(1) = ot; PS0(2) = ob; PS0(3) = ol; PS0(4) = orr; PS0(5) = on; PS0(6) = of;
        call(fn_80376b48);
        for (int i = 0; i < 16; i++) go[i] = gf(BUF_B + 4 * i);
        cmp_f("C_MTXOrtho", go, om, 16, 1e-5f, t);

        ctx->r[3] = BUF_A; ctx->r[4] = BUF_B; call(fn_803766d8);
        get_m(BUF_B, got);
        cmp_f("PSMTXCopy", &got[0][0], &a[0][0], 12, 0, t);

        ctx->r[3] = BUF_B; call(fn_803766ac);
        Mtx id = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
        get_m(BUF_B, got);
        cmp_f("PSMTXIdentity", &got[0][0], &id[0][0], 12, 0, t);

        float x = frnd(-10, 10), y = frnd(-10, 10), z = frnd(-10, 10);
        Mtx tr = {{1, 0, 0, x}, {0, 1, 0, y}, {0, 0, 1, z}}, sc = {{x, 0, 0, 0}, {0, y, 0, 0}, {0, 0, z, 0}}, ta;
        ctx->r[3] = BUF_B; PS0(1) = x; PS0(2) = y; PS0(3) = z; call(fn_80376a4c);
        get_m(BUF_B, got);
        cmp_f("PSMTXTrans", &got[0][0], &tr[0][0], 12, 0, t);
        ctx->r[3] = BUF_B; PS0(1) = x; PS0(2) = y; PS0(3) = z; call(fn_80376acc);
        get_m(BUF_B, got);
        cmp_f("PSMTXScale", &got[0][0], &sc[0][0], 12, 0, t);
        memcpy(ta, a, sizeof ta);
        ta[0][3] += x; ta[1][3] += y; ta[2][3] += z;
        ctx->r[3] = BUF_A; ctx->r[4] = BUF_B; PS0(1) = x; PS0(2) = y; PS0(3) = z; call(fn_80376a80);
        get_m(BUF_B, got);
        cmp_f("PSMTXTransApply", &got[0][0], &ta[0][0], 12, 1e-6f, t);

        float ang = frnd(-6.3f, 6.3f), s = sinf(ang), c = cosf(ang);
        const char axes[] = "xyzXYZ";
        char ax = axes[t % 6];
        Mtx rot = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
        switch (ax | 0x20) {
        case 'x': rot[1][1] = c; rot[1][2] = -s; rot[2][1] = s; rot[2][2] = c; break;
        case 'y': rot[0][0] = c; rot[0][2] = s; rot[2][0] = -s; rot[2][2] = c; break;
        default:  rot[0][0] = c; rot[0][1] = -s; rot[1][0] = s; rot[1][1] = c; break;
        }
        ctx->r[3] = BUF_B; ctx->r[4] = (uint32_t)ax; PS0(1) = ang; call(fn_80376920);
        get_m(BUF_B, got);
        cmp_f("PSMTXRotRad", &got[0][0], &rot[0][0], 12, 2e-6f, t);
    }
    report("MTX (9 fns)", f0, c0);
    printf("MTX max relative error %.3g\n", maxerr);
    for (int i = 0; errs[i].name; i++) printf("  %-22s %.3g\n", errs[i].name, errs[i].err);

    // Inverse of a well-conditioned matrix: A * inv(A) must give the identity.
    f0 = fails; c0 = cases;
    double inv_err = 0;
    for (int t = 0; t < 2000; t++) {
        rnd_m(a);
        for (int i = 0; i < 3; i++) a[i][i] += (a[i][i] < 0 ? -30 : 30);
        put_m(BUF_A, a);
        ctx->r[3] = BUF_A; ctx->r[4] = BUF_B; call(fn_80376828);
        check(ctx->r[3] == 1, "PSMTXInverse ret", t, 0);
        get_m(BUF_B, got);
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 4; j++) {
                double v = 0;
                for (int k = 0; k < 3; k++) v += (double)a[i][k] * got[k][j];
                if (j == 3) v += a[i][3];
                double e = fabs(v - (i == j ? 1 : 0));
                if (e > inv_err) inv_err = e;
            }
    }
    check(inv_err < 1e-4, "PSMTXInverse accuracy", 0, 0);
    Mtx zero = {{0}};
    put_m(BUF_A, zero);
    ctx->r[3] = BUF_A; ctx->r[4] = BUF_B; call(fn_80376828);
    check(ctx->r[3] == 0, "PSMTXInverse singular", 0, 0);
    report("PSMTXInverse", f0, c0);
    printf("PSMTXInverse max |A*inv(A) - I| %.3g\n", inv_err);
}

/* ---- psq quantisation through the runtime helpers (GQR types 4..7) ---- */

static void test_quant(void)
{
    int f0 = fails, c0 = cases;
    static const unsigned types[] = {4, 5, 6, 7};
    for (int ti = 0; ti < 4; ti++)
        for (int scale = -4; scale <= 8; scale++) {
            unsigned t = types[ti];
            ctx->gqr[3] = (t << 16) | ((unsigned)(scale & 63) << 24) | t | ((unsigned)(scale & 63) << 8);
            for (int k = 0; k < 64; k++) {
                uint32_t raw = rnd();
                int32_t v0, v1;
                if (t == 4) { v0 = raw & 0xFF; v1 = (raw >> 8) & 0xFF; g(BUF_A)[0] = (uint8_t)v0; g(BUF_A)[1] = (uint8_t)v1; }
                else if (t == 6) { v0 = (int8_t)raw; v1 = (int8_t)(raw >> 8); g(BUF_A)[0] = (uint8_t)v0; g(BUF_A)[1] = (uint8_t)v1; }
                else if (t == 5) { v0 = raw & 0xFFFF; v1 = raw >> 16; ppc_st16(mem, BUF_A, v0); ppc_st16(mem, BUF_A + 2, v1); }
                else { v0 = (int16_t)raw; v1 = (int16_t)(raw >> 16); ppc_st16(mem, BUF_A, v0); ppc_st16(mem, BUF_A + 2, v1); }
                ppc_psq_l(ctx, mem, 5, BUF_A, 0, 3);
                check(PS0(5) == v0 / pow(2, scale) && PS1(5) == v1 / pow(2, scale), "psq_l dequant", t, scale);
                ppc_psq_st(ctx, mem, 5, BUF_B, 0, 3);
                check(memcmp(g(BUF_A), g(BUF_B), t == 4 || t == 6 ? 2 : 4) == 0, "psq_st round trip", t, scale);
            }
        }
    report("psq quant", f0, c0);
}

int main(int argc, char **argv)
{
    mem = calloc(1, PPC_MEM_SIZE);
    if (!mem) return 2;
    load_dol(argc > 1 ? argv[1] : "main.dol");
    reset();
    test_copy("memcpy", fn_80004000, 0);
    test_copy("__fill_mem", fn_8000429c, 1);
    test_copy("memset", fn_80004350, 1);
    test_strings();
    test_crc();
    test_mtx();
    test_quant();
    printf("TOTAL %d cases, %d failed, %lu runtime faults\n", cases, fails, ppc_fault_count);
    return fails || ppc_fault_count;
}
