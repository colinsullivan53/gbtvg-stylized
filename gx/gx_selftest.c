// gx_selftest.c: unit checks for the GX core on hand-built streams with hand-computed answers.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_state.h"

#define GM_BASE 0x00100000u   // physical, as GX sees addresses
static uint8_t gm[0x10000];
static int fails, checks;

#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static const uint8_t *mem(void *u, uint32_t a, uint32_t n)
{
    (void)u;
    return a >= GM_BASE && a - GM_BASE + n <= sizeof gm ? gm + (a - GM_BASE) : NULL;
}

static gx_vertex last_v[16];
static gx_draw last_d;
static int tokens[8], ntok, bps, done, errs;

static void on_draw(void *u, const gx_state *st, const gx_draw *d)
{
    (void)u; (void)st;
    last_d = *d;
    memcpy(last_v, d->v, (d->nverts < 16 ? d->nverts : 16) * sizeof *d->v);
}
static void on_token(void *u, uint16_t t, int irq) { (void)u; if (ntok < 8) tokens[ntok++] = t | irq << 16; }
static void on_bp(void *u) { (void)u; bps++; }
static void on_done(void *u) { (void)u; done++; }
static void on_err(void *u, const char *w, uint32_t v) { (void)u; (void)w; (void)v; errs++; }

static uint8_t sb[4096];
static size_t sn;
static void b8(uint32_t v) { sb[sn++] = (uint8_t)v; }
static void b16(uint32_t v) { b8(v >> 8); b8(v); }
static void b32(uint32_t v) { b16(v >> 16); b16(v); }
static void cp(uint8_t r, uint32_t v) { b8(0x08); b8(r); b32(v); }
static void bp(uint32_t v) { b8(0x61); b32(v); }
static void flush(gx_ctx *c) { gx_fifo_write(c, sb, sn); sn = 0; }

static gx_ctx *fresh(void)
{
    gx_ctx *c = gx_create();
    gx_events ev = {.draw = on_draw, .token = on_token, .breakpoint = on_bp, .draw_done = on_done, .error = on_err};
    gx_set_mem_reader(c, mem, NULL);
    gx_set_events(c, &ev);
    ntok = bps = done = errs = 0;
    return c;
}

static void test_vertex(void)
{
    gx_ctx *c = fresh();
    struct { int fmt; uint8_t d[12]; int n; float x, y, z; } pf[] = {
        {0, {16, 8, 255}, 3, 2, 1, 31.875f}, {1, {0xF8, 8, 0}, 3, -1, 1, 0},
        {2, {0x80, 0, 0, 8, 0, 0}, 6, 4096, 1, 0}, {3, {0xFF, 0xF8, 0, 0, 0, 16}, 6, -1, 0, 2},
        {4, {0x3F, 0xC0, 0, 0, 0xBF, 0x80, 0, 0, 0, 0, 0, 0}, 12, 1.5f, -1, 0},
    };
    cp(0x50, 1u << 9);
    for (int i = 0; i < 5; i++) {
        cp(0x70, 1 | (uint32_t)pf[i].fmt << 1 | 3u << 4 | 1u << 30);
        b8(0xB8); b16(1);
        for (int k = 0; k < pf[i].n; k++) b8(pf[i].d[k]);
        flush(c);
        CHECK(last_v[0].pos[0] == pf[i].x && last_v[0].pos[1] == pf[i].y && last_v[0].pos[2] == pf[i].z);
    }
    cp(0x70, 1);    // U8 without byte dequant: frac ignored
    b8(0xB8); b16(1); b8(16); b8(0); b8(0); flush(c);
    CHECK(last_v[0].pos[0] == 16);

    struct { int fmt; uint8_t d[4]; int n; uint8_t o[4]; } cf[] = {
        {0, {0xF8, 0x1F}, 2, {255, 0, 255, 255}}, {1, {0x12, 0x34, 0x56}, 3, {0x12, 0x34, 0x56, 255}},
        {2, {0x12, 0x34, 0x56, 0x78}, 4, {0x12, 0x34, 0x56, 255}}, {3, {0x12, 0x34}, 2, {0x11, 0x22, 0x33, 0x44}},
        {4, {0xFC, 0x08, 0x01}, 3, {255, 0, 130, 4}}, {5, {1, 2, 3, 4}, 4, {1, 2, 3, 4}},
    };
    cp(0x50, 1u << 13);
    for (int i = 0; i < 6; i++) {
        cp(0x70, (uint32_t)cf[i].fmt << 14 | 1u << 13);
        b8(0xB8); b16(1);
        for (int k = 0; k < cf[i].n; k++) b8(cf[i].d[k]);
        flush(c);
        CHECK(!memcmp(last_v[0].clr[0], cf[i].o, 4));
    }

    cp(0x50, 1u << 11);     // NRM S16 direct
    cp(0x70, 3u << 10);
    b8(0xB8); b16(1); b16(0x4000); b16(0xC000); b16(0); flush(c);
    CHECK(last_v[0].nrm[0] == 1 && last_v[0].nrm[1] == -1 && last_v[0].nrm[2] == 0);
    cp(0x70, 1u << 9 | 1u << 10);   // NBT S8 direct
    b8(0xB8); b16(1);
    uint8_t nbt[9] = {64, 0, 0, 0, 64, 0, 0, 0, 64};
    for (int k = 0; k < 9; k++) b8(nbt[k]);
    flush(c);
    CHECK(last_v[0].nrm[0] == 1 && last_v[0].bin[1] == 1 && last_v[0].tan[2] == 1);

    memset(gm + 0x100, 0, 27);      // NBT, three indices
    gm[0x100] = 64; gm[0x100 + 9 + 4] = 32; gm[0x100 + 18 + 8] = 0xC0;
    cp(0x50, 2u << 11);
    cp(0x70, 1u << 9 | 1u << 10 | 1u << 31);
    cp(0xA1, GM_BASE + 0x100); cp(0xB1, 9);
    b8(0xB8); b16(1); b8(0); b8(1); b8(2); flush(c);
    CHECK(last_v[0].nrm[0] == 1 && last_v[0].bin[1] == 0.5f && last_v[0].tan[2] == -1);

    // PNMTXIDX, TEX0MTXIDX, POS S16, TEX0 U16 s only frac 8, TEX1 S16 st.
    cp(0x30, 3u << 12);
    cp(0x50, 1 | 2 | 1u << 9);
    cp(0x60, 1 | 1u << 2);
    cp(0x70, 1 | 3u << 1 | 2u << 22 | 8u << 25);
    cp(0x80, 1 | 3u << 1);
    b8(0xB8); b16(1); b8(9); b8(30); b16(1); b16(2); b16(3); b16(0x0180); b16(3); b16(0xFFFE);
    flush(c);
    CHECK(last_v[0].pnmtx == 9 && last_v[0].texmtx[0] == 30 && last_v[0].texmtx[1] == 3);
    CHECK(last_v[0].pos[2] == 3 && last_v[0].uv[0][0] == 1.5f && last_v[0].uv[1][0] == 3 && last_v[0].uv[1][1] == -2);
    CHECK(last_d.attrs == (1u | 2u | 1u << 9 | 1u << 13 | 1u << 14));

    // INDEX16 position: 0xFFFF marks the vertex skipped.
    gm[0x206] = 0; gm[0x207] = 5;
    cp(0x50, 3u << 9); cp(0x60, 0); cp(0x70, 1 | 3u << 1);
    cp(0xA0, GM_BASE + 0x200); cp(0xB0, 6);
    b8(0xB8); b16(2); b16(0xFFFF); b16(1); flush(c);
    CHECK((last_v[0].flags & GX_VF_SKIP) && !(last_v[1].flags & GX_VF_SKIP) && last_v[1].pos[0] == 5);
    CHECK(errs == 0);
    gx_destroy(c);
}

static void test_prims(void)
{
    uint32_t ix[64];
    uint8_t k;
    uint32_t strip[] = {0, 1, 2, 2, 1, 3, 2, 3, 4}, fan[] = {0, 1, 2, 0, 2, 3, 0, 3, 4};
    uint32_t quad[] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
    CHECK(gx_prim_indices(GX_TRISTRIP, 5, ix, &k) == 9 && k == 3 && !memcmp(ix, strip, sizeof strip));
    CHECK(gx_prim_indices(GX_TRIFAN, 5, ix, &k) == 9 && !memcmp(ix, fan, sizeof fan));
    CHECK(gx_prim_indices(GX_QUADS, 8, ix, &k) == 12 && !memcmp(ix, quad, sizeof quad));
    CHECK(gx_prim_indices(GX_TRIANGLES, 7, ix, &k) == 6);
    CHECK(gx_prim_indices(GX_LINES, 5, ix, &k) == 4 && k == 2);
    CHECK(gx_prim_indices(GX_LINESTRIP, 4, ix, &k) == 6 && ix[5] == 3);
    CHECK(gx_prim_indices(GX_POINTS, 3, ix, &k) == 3 && k == 1);
}

static void test_fifo(void)
{
    gx_ctx *c = fresh();
    gx_state *st = gx_get_state(c);
    b8(0x10); b16(1); b16(0x1020); b32(0x11111111); b32(0x22222222); flush(c);
    CHECK(st->xf_reg[0x20] == 0x11111111 && st->xf_reg[0x21] == 0x22222222);

    for (int i = 0; i < 4; i++) { gm[0x300 + 32 + 4 * i] = 0xA0; gm[0x300 + 35 + 4 * i] = (uint8_t)i; }
    cp(0xAC, GM_BASE + 0x300); cp(0xBC, 16);
    b8(0x20); b32(2u << 16 | 3u << 12 | 0x10); flush(c);
    CHECK(st->xf_mem[0x10] == 0xA0000000 && st->xf_mem[0x13] == 0xA0000003);

    bp(0xFE00000F); bp(0x41FFFFFF); flush(c);
    CHECK(st->bp[0x41] == 0x00000F);
    bp(0x41000100); flush(c);
    CHECK(st->bp[0x41] == 0x000100);

    bp(0xE2000000u | 200u << 12 | 0x7FB); bp(0xE5000000u | 1u << 23 | 20u << 12 | 10); flush(c);
    CHECK(st->tev_reg[1][0] == -5 && st->tev_reg[1][3] == 200);
    CHECK(st->tev_konst[2][2] == 10 && st->tev_konst[2][1] == 20);

    bp(0x47001234); bp(0x48000042); bp(0x45000002); flush(c);
    CHECK(ntok == 2 && tokens[0] == 0x1234 && tokens[1] == (0x42 | 1 << 16) && done == 1);

    b8(0x01); flush(c);
    CHECK(gx_get_stats(c)->unknown == 1 && errs == 1);

    uint8_t dl[32] = {0x61, 0x47, 0, 0, 0x77};
    memcpy(gm + 0x400, dl, 32);
    ntok = 0;
    b8(0x40); b32(GM_BASE + 0x400); b32(32); flush(c);
    CHECK(ntok == 1 && tokens[0] == 0x77);
    uint8_t self[9] = {0x40, 0x00, 0x10, 0x05, 0, 0, 0, 0, 9};    // calls itself
    memcpy(gm + 0x500, self, 9);
    errs = 0;
    b8(0x40); b32(GM_BASE + 0x500); b32(9); flush(c);
    CHECK(errs == 1);

    // One byte per write across an XF load.
    b8(0x10); b16(2); b16(0x1030); b32(1); b32(2); b32(3);
    for (size_t i = 0; i < sn; i++)
        gx_fifo_write(c, sb + i, 1);
    sn = 0;
    CHECK(st->xf_reg[0x30] == 1 && st->xf_reg[0x32] == 3 && gx_fifo_pending(c) == 0);

    ntok = bps = 0;
    gx_fifo_set_breakpoint(c, gx_fifo_write_pos(c) + 5);
    bp(0x47000001); bp(0x47000002); flush(c);
    CHECK(ntok == 1 && bps == 1 && gx_fifo_pending(c) == 5);
    gx_fifo_clear_breakpoint(c);
    CHECK(ntok == 2 && tokens[1] == 2 && gx_fifo_pending(c) == 0);

    memset(gm + 0x600, 0, 64);      // TLUT load: 1 line of 32 bytes to TMEM 0x200 * 512
    gm[0x600] = 0xAB;
    bp(0x64000000u | (GM_BASE + 0x600) >> 5); bp(0x65000000u | 1u << 10 | 0x200); flush(c);
    CHECK(st->tmem[0x200 << 9] == 0xAB);
    gx_destroy(c);
}

static void px(const uint8_t *img, uint32_t w, uint32_t x, uint32_t y, uint8_t *o) { memcpy(o, img + 4 * (y * w + x), 4); }

static void test_tex(void)
{
    static uint8_t tl[2 << 14];   // room for every C14X2 index
    uint8_t src[256], out[64 * 4], p[4];
    memset(src, 0, sizeof src);
    src[0] = 0x1F;
    gx_tex_decode(out, src, GX_TF_I4, 8, 8, NULL, 0, 0);
    px(out, 8, 0, 0, p); CHECK(p[0] == 0x11 && p[3] == 0x11);
    px(out, 8, 1, 0, p); CHECK(p[0] == 0xFF);
    for (int i = 0; i < 32; i++) src[i] = (uint8_t)i;
    gx_tex_decode(out, src, GX_TF_I8, 8, 4, NULL, 0, 0);
    px(out, 8, 5, 3, p); CHECK(p[0] == 29 && p[3] == 29);
    src[0] = 0x3C;
    gx_tex_decode(out, src, GX_TF_IA4, 8, 4, NULL, 0, 0);
    px(out, 8, 0, 0, p); CHECK(p[0] == 0xCC && p[3] == 0x33);
    src[0] = 0x80; src[1] = 0x40;
    gx_tex_decode(out, src, GX_TF_IA8, 4, 4, NULL, 0, 0);
    px(out, 4, 0, 0, p); CHECK(p[0] == 0x40 && p[3] == 0x80);
    src[0] = 0xF8; src[1] = 0;
    gx_tex_decode(out, src, GX_TF_RGB565, 4, 4, NULL, 0, 0);
    px(out, 4, 0, 0, p); CHECK(p[0] == 255 && p[1] == 0 && p[3] == 255);
    uint8_t a53[6] = {0x7F, 0x00, 0xFC, 0x00, 0x3A, 0xBC};
    memcpy(src, a53, 6);
    gx_tex_decode(out, src, GX_TF_RGB5A3, 4, 4, NULL, 0, 0);
    px(out, 4, 0, 0, p); CHECK(p[0] == 255 && p[1] == 0 && p[3] == 255);
    px(out, 4, 1, 0, p); CHECK(p[0] == 255 && p[3] == 255);
    px(out, 4, 2, 0, p); CHECK(p[0] == 170 && p[1] == 187 && p[2] == 204 && p[3] == 109);

    memset(tl, 0, sizeof tl);
    tl[2] = 0xF8;                   // entry 1 red
    tl[4] = 0x07; tl[5] = 0xE0;     // entry 2 green
    tl[6] = 0x00; tl[7] = 0x1F;     // entry 3 blue
    src[0] = 0x12;
    gx_tex_decode(out, src, GX_TF_C4, 8, 8, tl, GX_TL_RGB565, 0);
    px(out, 8, 0, 0, p); CHECK(p[0] == 255 && p[1] == 0);
    px(out, 8, 1, 0, p); CHECK(p[1] == 255 && p[0] == 0);
    src[0] = 3;
    gx_tex_decode(out, src, GX_TF_C8, 8, 4, tl, GX_TL_RGB565, 0);
    px(out, 8, 0, 0, p); CHECK(p[2] == 255 && p[0] == 0);
    src[0] = 0xC0; src[1] = 0x03;
    gx_tex_decode(out, src, GX_TF_C14X2, 4, 4, tl, GX_TL_RGB565, 0);
    px(out, 4, 0, 0, p); CHECK(p[2] == 255);
    tl[2] = 0x40; tl[3] = 0x90;
    gx_tex_decode(out, src, GX_TF_C8, 8, 4, tl, GX_TL_IA8, 0);   // src[0] = 0xC0: entry 0xC0 is 0
    src[0] = 1;
    gx_tex_decode(out, src, GX_TF_C8, 8, 4, tl, GX_TL_IA8, 0);
    px(out, 8, 0, 0, p); CHECK(p[0] == 0x90 && p[3] == 0x40);
    CHECK(gx_tex_decode(out, src, GX_TF_C8, 8, 4, NULL, 0, 0) == -1);

    memset(src, 0, 64);
    src[0] = 0x11; src[1] = 0x22; src[32] = 0x33; src[33] = 0x44;
    gx_tex_decode(out, src, GX_TF_RGBA8, 4, 4, NULL, 0, 0);
    px(out, 4, 0, 0, p); CHECK(p[0] == 0x22 && p[1] == 0x33 && p[2] == 0x44 && p[3] == 0x11);

    memset(src, 0, 32);
    src[0] = 0xF8; src[1] = 0x00; src[2] = 0x00; src[3] = 0x1F;
    memset(src + 4, 0xAA, 4);
    gx_tex_decode(out, src, GX_TF_CMPR, 8, 8, NULL, 0, 0);
    px(out, 8, 0, 0, p); CHECK(p[0] == 159 && p[1] == 0 && p[2] == 95 && p[3] == 255);
    gx_tex_decode(out, src, GX_TF_CMPR, 8, 8, NULL, 0, GX_TEXF_CMPR_THIRDS);
    px(out, 8, 0, 0, p); CHECK(p[0] == 170 && p[2] == 85);
    src[0] = 0; src[1] = 0x1F; src[2] = 0xF8; src[3] = 0; memset(src + 4, 0xFF, 4);   // c0 < c1, index 3
    gx_tex_decode(out, src, GX_TF_CMPR, 8, 8, NULL, 0, 0);
    px(out, 8, 0, 0, p); CHECK(p[0] == 127 && p[2] == 128 && p[3] == 0);
    CHECK(gx_tex_size(GX_TF_CMPR, 4, 4) == 32 && gx_tex_size(GX_TF_RGBA8, 4, 4) == 64);
    CHECK(gx_tex_size(GX_TF_I4, 10, 10) == 128);
}

static void tev_state(gx_state *st, int variant)
{
    memset(st, 0, sizeof *st);
    st->bp[0xF6] = 0 | 1u << 2;
    st->bp[0xF7] = 2 | 3u << 2;
    st->bp[0x28] = 0 | 0u << 3 | 1u << 6 | 0u << 7;
    st->bp[0xC0] = 15 | 10u << 4 | 8u << 8 | 15u << 12;
    st->bp[0xC1] = 7u << 4 | 5u << 7 | 4u << 10 | 7u << 13;
    st->bp[0xF3] = 7u << 16 | 7u << 19;
    st->bp[0x00] = 1;
    if (variant >= 1) {
        st->bp[0x00] = 1 | 1u << 10;
        st->bp[0x28] |= (1u << 12 | 1u << 15 | 1u << 18 | 7u << 19);
        st->bp[0xC2] = 0 | 14u << 4 | 2u << 8 | 0u << 12 | 3u << 16 | 1u << 18 | 2u << 20 | 1u << 19;
        st->bp[0xC3] = 0u << 4 | 6u << 7 | 1u << 10 | 0u << 13 | 3u << 16 | 3u << 20;
        st->bp[0xF6] |= 0x0Cu << 14 | 0x1Fu << 19;
        st->bp[0xF3] = 128 | 4u << 16 | 7u << 19;
        st->bp[0xF1] = 4u << 21;
    }
    if (variant >= 2) {
        st->bp[0x00] |= 1u << 16;
        st->bp[0x10] = 1;
        st->bp[0xC0] |= 1u << 16 | 3u << 20;
    }
}

static void test_tev(void)
{
    static gx_state st;
    gx_shader s[3], again;
    uint64_t h[3];
    for (int v = 0; v < 3; v++) {
        tev_state(&st, v);
        CHECK(gx_tev_gen(&st, &s[v]) == 0);
        h[v] = s[v].hash;
        char path[64];
        snprintf(path, sizeof path, "out/tev_%d.frag", v);
        FILE *f = fopen(path, "w");
        if (f) { fwrite(s[v].text, 1, s[v].len, f); fclose(f); }
        printf("tev variant %d: %zu bytes, hash %016llx, unsupported %d\n", v, s[v].len,
               (unsigned long long)h[v], s[v].unsupported);
    }
    tev_state(&st, 1);
    gx_tev_gen(&st, &again);
    CHECK(again.hash == h[1] && again.len == s[1].len && !memcmp(again.text, s[1].text, again.len));
    CHECK(h[0] != h[1] && h[1] != h[2] && h[0] != h[2]);
    CHECK(s[0].unsupported == 0 && s[2].unsupported > 0);
    CHECK(strstr(s[1].text, "discard") && strstr(s[1].text, "exp2") && !strstr(s[0].text, "discard"));
    for (int v = 0; v < 3; v++) gx_shader_free(&s[v]);
    gx_shader_free(&again);
}

int main(void)
{
    test_vertex();
    test_prims();
    test_fifo();
    test_tex();
    test_tev();
    printf("selftest: %d/%d checks passed\n%s\n", checks - fails, checks, fails ? "FAIL" : "PASS");
    return fails != 0;
}
