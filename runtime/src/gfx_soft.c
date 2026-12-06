// gfx_soft.c: CPU rasterizer for decoded GX draws: XF transform, TEV, EFB, XFB copies to PNG files
// SPDX-License-Identifier: GPL-3.0-or-later
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../gx/gx_state.h"
#include "gfx_int.h"
#include "gfx_layout.h"
#include "rt.h"
#include "present.h"
#include "game_prompts.h"
#include "mp_det.h"

int rt_exe_dir(char *out, size_t n);

#define VP_OFS 342.0f
#define NA 36    // clip vertex floats: pos 4, colour 2x4, texcoord 8x3

unsigned gfx_dump_every, gfx_dump_max = 120, gfx_dump_from;
uint64_t gfx_draws, gfx_tris, gfx_pixels, gfx_xfb_copies, gfx_tex_copies, gfx_dumped, gfx_skipped_prims;
extern uint8_t *gmem;

static uint8_t efb[EFB_H * EFB_W * 4];
static uint32_t zbuf[EFB_H * EFB_W];
static char frame_dir[1024];

static float xf_f(const gx_state *st, unsigned a)
{
    float f;
    uint32_t v = a < 0x1000 ? st->xf_mem[a] : st->xf_reg[a - 0x1000];
    memcpy(&f, &v, 4);
    return f;
}

#define WARM 2      // frames drawn before each dumped one, so copies from the frame before hold data

int gfx_draw_every_frame;

int gfx_frame_dumped(void)
{
    return gfx_dump_every && gfx_dumped < gfx_dump_max && gfx_xfb_copies >= gfx_dump_from && gfx_xfb_copies % gfx_dump_every == 0;
}

int gfx_frame_active(void)
{
    if (gfx_draw_every_frame) return 1;
    if (!gfx_dump_every || gfx_dumped >= gfx_dump_max || gfx_xfb_copies < gfx_dump_from) return 0;
    unsigned r = (unsigned)(gfx_xfb_copies % gfx_dump_every);
    return r == 0 || r + WARM >= gfx_dump_every;
}

// EFB pixel format from PE control: 0 RGB8_Z24, 1 RGBA6_Z24, 2 RGB565_Z16, 3 Z24.
static int efb_fmt(const gx_state *st) { return (int)(st->bp[0x43] & 7); }
static int efb_has_alpha(int f) { return f == 1; }

// Texture cache: decoded RGBA8 per texture image and its mip levels, dropped at each XFB copy and on BP 0x66.
typedef struct tex_ent {
    uint32_t addr, w, h, fmt, tlut, tfmt, nlev, bytes;
    uint8_t *px, *lev[MAXLEV];
    uint32_t lw[MAXLEV], lh[MAXLEV];
} tex_ent;
static tex_ent tcache[64];
static int ntcache;

static void tex_flush(void)
{
    for (int i = 0; i < ntcache; i++) free(tcache[i].px);
    ntcache = 0;
}

static const tex_ent *tex_get(const gx_state *st, int unit, uint32_t nlev)
{
    gx_texinfo ti;
    gx_tex_info(st, unit, &ti);
    for (int i = 0; i < ntcache; i++) {
        tex_ent *e = &tcache[i];
        if (e->addr == ti.addr && e->w == ti.width && e->h == ti.height && e->fmt == ti.format &&
            e->tlut == ti.tlut_tmem && e->tfmt == ti.tlut_format && e->nlev == nlev)
            return e->px ? e : 0;
    }
    if (ntcache == 64) tex_flush();
    tex_ent *e = &tcache[ntcache++];
    *e = (tex_ent){ti.addr, ti.width, ti.height, ti.format, ti.tlut_tmem, ti.tlut_format, nlev, 0, 0, {0}, {0}, {0}};
    if (ti.tlut_tmem + 0x8000u > GX_TMEM_SIZE) return 0;
    size_t npx = 0;
    uint32_t bytes = 0;
    for (uint32_t l = 0; l < nlev; l++) {
        uint32_t w = ti.width >> l, h = ti.height >> l;
        e->lw[l] = w ? w : 1; e->lh[l] = h ? h : 1;
        npx += (size_t)e->lw[l] * e->lh[l];
        uint32_t sz = gx_tex_size(ti.format, e->lw[l], e->lh[l]);
        if (!sz) return 0;
        bytes += sz;
    }
    if (ti.addr + (uint64_t)bytes > 0x20000000u) return 0;
    uint8_t *px = malloc(npx * 4);
    if (!px) return 0;
    uint32_t src = ti.addr;
    size_t o = 0;
    for (uint32_t l = 0; l < nlev; l++) {
        e->lev[l] = px + o;
        if (gx_tex_decode(e->lev[l], gmem + src, ti.format, e->lw[l], e->lh[l], st->tmem + ti.tlut_tmem, ti.tlut_format, 0)) {
            free(px);
            return 0;
        }
        o += (size_t)e->lw[l] * e->lh[l] * 4;
        src += gx_tex_size(ti.format, e->lw[l], e->lh[l]);
    }
    // the controller atlas: the soft path draws the active set at 1x
    if (ti.width == 256 && ti.height == 256 && ti.format == GX_TF_RGBA8 && nlev == 1 && gfx_hash_mem(gmem + ti.addr, bytes) == PROMPTS_WII_HASH) {
        uint32_t serial;
        const uint8_t *a = prompts_atlas(prompts_set(), 1, &serial);
        if (a) memcpy(px, a, (size_t)256 * 256 * 4);
    }
    e->px = px;
    e->bytes = bytes;
    return e;
}


static int wrapc(int i, int n, int mode)
{
    if (mode == 1) { i %= n; return i < 0 ? i + n : i; }
    if (mode == 2) {
        int p = 2 * n;
        i %= p;
        if (i < 0) i += p;
        return i < n ? i : p - 1 - i;
    }
    return i < 0 ? 0 : i >= n ? n - 1 : i;
}

static void texel(const tex_ent *t, int l, int x, int y, const drawst *ds, int map, int o[4])
{
    x = wrapc(x, (int)t->lw[l], ds->wrap_s[map]);
    y = wrapc(y, (int)t->lh[l], ds->wrap_t[map]);
    const uint8_t *p = t->lev[l] + 4 * ((size_t)y * t->lw[l] + x);
    o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = p[3];
}

static void sample_lev(const drawst *ds, int map, int l, int lin, float s, float t_, float o[4])
{
    const tex_ent *t = ds->tex[map];
    float sc = 1.0f / (float)(1 << l);
    s *= sc; t_ *= sc;
    int q[4];
    if (!lin) {
        texel(t, l, (int)floorf(s), (int)floorf(t_), ds, map, q);
        for (int i = 0; i < 4; i++) o[i] = (float)q[i];
        return;
    }
    s -= 0.5f; t_ -= 0.5f;
    float fs = floorf(s), ft = floorf(t_), as = s - fs, at = t_ - ft;
    int x = (int)fs, y = (int)ft, q1[4], q2[4], q3[4];
    texel(t, l, x, y, ds, map, q);
    texel(t, l, x + 1, y, ds, map, q1);
    texel(t, l, x, y + 1, ds, map, q2);
    texel(t, l, x + 1, y + 1, ds, map, q3);
    for (int i = 0; i < 4; i++)
        o[i] = (q[i] * (1 - as) + q1[i] * as) * (1 - at) + (q2[i] * (1 - as) + q3[i] * as) * at;
}

// s and t are in texels, as the setup unit scales them; lod is log2 of the texel footprint, or NAN for none.
static void sample(const drawst *ds, int map, float s, float t_, float lod, int out[4])
{
    const tex_ent *t = ds->tex[map];
    if (!t) { out[0] = out[1] = out[2] = out[3] = 255; return; }
    float o[4];
    if (isnan(lod)) sample_lev(ds, map, 0, ds->magl[map], s, t_, o);
    else {
        lod += ds->lbias[map];
        if (lod <= 0 || t->nlev == 1) sample_lev(ds, map, 0, lod <= 0 ? ds->magl[map] : ds->minl[map], s, t_, o);
        else {
            lod = fminf(fmaxf(lod, ds->lmin[map]), fminf(ds->lmax[map], (float)(t->nlev - 1)));
            int l0 = ds->mipl[map] ? (int)floorf(lod) : (int)floorf(lod + 0.5f);
            sample_lev(ds, map, l0, ds->minl[map], s, t_, o);
            float f = lod - (float)l0;
            if (ds->mipl[map] && f > 0 && l0 + 1 < (int)t->nlev) {
                float o2[4];
                sample_lev(ds, map, l0 + 1, ds->minl[map], s, t_, o2);
                for (int i = 0; i < 4; i++) o[i] += (o2[i] - o[i]) * f;
            }
        }
    }
    for (int i = 0; i < 4; i++) out[i] = (int)(o[i] + 0.5f);
}

static void sample_nearest(const drawst *ds, int map, float s, float t_, int out[4])
{
    const tex_ent *t = ds->tex[map];
    if (!t) { out[0] = out[1] = out[2] = out[3] = 255; return; }
    texel(t, 0, (int)floorf(s), (int)floorf(t_), ds, map, out);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static const int kfrac[8] = {255, 223, 191, 159, 128, 96, 64, 32};

static void cin(int sel, int r[4][4], const int *tex, const int *ras, const int *kon, int o[3])
{
    for (int i = 0; i < 3; i++) {
        int v;
        switch (sel) {
        case 8: v = tex[i]; break;
        case 9: v = tex[3]; break;
        case 10: v = ras[i]; break;
        case 11: v = ras[3]; break;
        case 12: v = 255; break;
        case 13: v = 128; break;
        case 14: v = kon[i]; break;
        case 15: v = 0; break;
        default: v = (sel & 1) ? r[sel >> 1][3] : r[sel >> 1][i]; break;
        }
        o[i] = v;
    }
}

static int ain(int sel, int r[4][4], const int *tex, const int *ras, const int *kon)
{
    switch (sel) {
    case 4: return tex[3];
    case 5: return ras[3];
    case 6: return kon[3];
    case 7: return 0;
    default: return r[sel][3];
    }
}

// One combiner channel: same integer math as the GLSL from gx_tev.c.
static int comb(uint32_t env, int a, int b, int c, int d, int cmp)
{
    int bias = (env >> 16) & 3, sub = (env >> 18) & 1, cl = (env >> 19) & 1, scale = (env >> 20) & 3;
    int lo = cl ? 0 : -1024, hi = cl ? 255 : 1023;
    if (bias == 3) return clampi(d + (cmp ? c : 0), lo, hi);
    int bs = bias == 1 ? 128 : bias == 2 ? -128 : 0;
    int lerp = (a << 8) + (b - a) * (c + (c >> 7));
    int v;
    if (scale == 3) v = ((d + bs) + (sub ? -(lerp >> 8) : (lerp >> 8))) >> 1;
    else {
        int l = ((lerp << scale) + (sub ? 127 : 128)) >> 8;
        v = ((d + bs) << scale) + (sub ? -l : l);
    }
    return clampi(v, lo, hi);
}

static int cmp_test(int op, int v, int ref)
{
    switch (op) {
    case 0: return 0;
    case 1: return v < ref;
    case 2: return v == ref;
    case 3: return v <= ref;
    case 4: return v > ref;
    case 5: return v != ref;
    case 6: return v >= ref;
    default: return 1;
    }
}

static float wrap_ind(float v, int w)
{
    if (!w) return v;
    if (w == 6) return 0;
    float n = (float)(256 >> (w - 1));
    v = fmodf(v, n);
    return v < 0 ? v + n : v;
}

// Indirect stage: offsets the stage texcoord by a matrix times a texel of the indirect map (Dolphin SW Tev rules).
static void indirect(const drawst *ds, uint32_t cmd, const float uv[8][2], float *ts, float *tt, float prev[2])
{
    int bt = cmd & 3, fmt = (cmd >> 2) & 3, bias = (cmd >> 4) & 7, mid = (cmd >> 9) & 15;
    int sw = (cmd >> 13) & 7, tw = (cmd >> 16) & 7, addprev = (cmd >> 20) & 1;
    int ic = ds->iref_coord[bt], im = ds->iref_map[bt];
    float is = uv[ic][0] * ds->cscale[ic][0] / (float)(1 << ds->ind_ss[bt][0]);
    float it = uv[ic][1] * ds->cscale[ic][1] / (float)(1 << ds->ind_ss[bt][1]);
    int px[4], ind[3];
    sample_nearest(ds, im, is, it, px);
    static const int fmask[4] = {255, 31, 15, 7};
    ind[0] = px[3] & fmask[fmt]; ind[1] = px[2] & fmask[fmt]; ind[2] = px[1] & fmask[fmt];
    int b = fmt ? 1 : -128;
    for (int i = 0; i < 3; i++) if (bias >> i & 1) ind[i] += b;
    float off[2] = {0, 0};
    if ((mid & 3) && !(mid & 12)) {
        const float (*m)[3] = ds->imtx[(mid & 3) - 1];
        for (int k = 0; k < 2; k++) off[k] = m[k][0] * ind[0] + m[k][1] * ind[1] + m[k][2] * ind[2];
    }
    if (addprev) { off[0] += prev[0]; off[1] += prev[1]; }
    prev[0] = off[0]; prev[1] = off[1];
    *ts = wrap_ind(*ts, sw) + off[0];
    *tt = wrap_ind(*tt, tw) + off[1];
}

// Runs the TEV for one pixel; returns 0 when the alpha test discards it.
static int tev(const drawst *ds, const float c[2][4], const float uv[8][2], const float *lod, int out[4])
{
    int r[4][4];
    float prev_off[2] = {0, 0};
    memcpy(r, ds->reg, sizeof r);
    for (int s = 0; s < ds->nstages; s++) {
        int tex[4], ras[4], kon[4], raw[4];
        int tc = ds->tcoord[s];
        float ts = uv[tc][0] * ds->cscale[tc][0], tt = uv[tc][1] * ds->cscale[tc][1];
        if (ds->indcmd[s]) indirect(ds, ds->indcmd[s], uv, &ts, &tt, prev_off);
        if (ds->ten[s]) {
            sample(ds, ds->tmap[s], ts, tt, lod[tc], raw);
            for (int i = 0; i < 4; i++) tex[i] = raw[ds->tswap[s][i]];
        } else tex[0] = tex[1] = tex[2] = tex[3] = ds->ntexgen ? 255 : 0;
        if (ds->rsel[s] < 2) {
            for (int i = 0; i < 4; i++) raw[i] = (int)lrintf(c[ds->rsel[s]][i] * 255.0f);
            for (int i = 0; i < 4; i++) ras[i] = raw[ds->rswap[s][i]];
        } else ras[0] = ras[1] = ras[2] = ras[3] = 0;
        int kc = ds->kc[s], ka = ds->ka[s];
        for (int i = 0; i < 3; i++)
            kon[i] = kc < 8 ? kfrac[kc] : kc < 12 ? 0 : kc < 16 ? ds->kon[kc - 12][i] : ds->kon[kc & 3][(kc - 16) >> 2];
        kon[3] = ka < 8 ? kfrac[ka] : ka < 16 ? 0 : ds->kon[ka & 3][(ka - 16) >> 2];
        uint32_t ce = ds->cenv[s], ae = ds->aenv[s];
        int ca[3], cb[3], cc[3], cd[3];
        cin((ce >> 12) & 15, r, tex, ras, kon, ca);
        cin((ce >> 8) & 15, r, tex, ras, kon, cb);
        cin((ce >> 4) & 15, r, tex, ras, kon, cc);
        cin(ce & 15, r, tex, ras, kon, cd);
        int aa = ain((ae >> 13) & 7, r, tex, ras, kon) & 255, ab = ain((ae >> 10) & 7, r, tex, ras, kon) & 255;
        int ac = ain((ae >> 7) & 7, r, tex, ras, kon) & 255, ad = ain((ae >> 4) & 7, r, tex, ras, kon);
        for (int i = 0; i < 3; i++) { ca[i] &= 255; cb[i] &= 255; cc[i] &= 255; }
        // Compare modes: scale picks R8, GR16, BGR24 or per channel.
        int csub = (ce >> 18) & 1, cscale = (ce >> 20) & 3, asub = (ae >> 18) & 1, ascale = (ae >> 20) & 3;
        long ka_ = ca[0], kb_ = cb[0];
        if (cscale >= 1) { ka_ += ca[1] * 256L; kb_ += cb[1] * 256L; }
        if (cscale >= 2) { ka_ += ca[2] * 65536L; kb_ += cb[2] * 65536L; }
        int ccond = csub ? ka_ == kb_ : ka_ > kb_;
        int res[4];
        for (int i = 0; i < 3; i++) {
            int cm = cscale == 3 ? (csub ? ca[i] == cb[i] : ca[i] > cb[i]) : ccond;
            res[i] = comb(ce, ca[i], cb[i], cc[i], cd[i], cm);
        }
        long xa = ca[0], xb = cb[0];
        if (ascale >= 1) { xa += ca[1] * 256L; xb += cb[1] * 256L; }
        if (ascale >= 2) { xa += ca[2] * 65536L; xb += cb[2] * 65536L; }
        int acm = ascale == 3 ? (asub ? aa == ab : aa > ab) : (asub ? xa == xb : xa > xb);
        res[3] = comb(ae, aa, ab, ac, ad, acm);
        int cdst = (ce >> 22) & 3, adst = (ae >> 22) & 3;
        for (int i = 0; i < 3; i++) r[cdst][i] = res[i];
        r[adst][3] = res[3];
    }
    for (int i = 0; i < 4; i++) out[i] = r[0][i] & 255;
    int t0 = cmp_test(ds->ac0, out[3], ds->aref0), t1 = cmp_test(ds->ac1, out[3], ds->aref1);
    switch (ds->alogic) {
    case 0: return t0 && t1;
    case 1: return t0 || t1;
    case 2: return t0 != t1;
    default: return t0 == t1;
    }
}

static float bfac(int f, int is_src, const int *s, const int *d, int i)
{
    switch (f) {
    case 0: return 0;
    case 1: return 1;
    case 2: return (is_src ? d[i] : s[i]) / 255.0f;
    case 3: return 1 - (is_src ? d[i] : s[i]) / 255.0f;
    case 4: return s[3] / 255.0f;
    case 5: return 1 - s[3] / 255.0f;
    case 6: return d[3] / 255.0f;
    default: return 1 - d[3] / 255.0f;
    }
}

static int ztest(const drawst *ds, size_t o, uint32_t z)
{
    if (!ds->zen) return 1;
    if (!cmp_test(ds->zfunc, (int)z, (int)zbuf[o])) return 0;
    if (ds->zupd) zbuf[o] = z;
    return 1;
}

static int logic_op(int op, int s, int d)
{
    int r;
    switch (op & 15) {
    case 0: r = 0; break;
    case 1: r = s & d; break;
    case 2: r = s & ~d; break;
    case 3: r = s; break;
    case 4: r = ~s & d; break;
    case 5: r = d; break;
    case 6: r = s ^ d; break;
    case 7: r = s | d; break;
    case 8: r = ~(s | d); break;
    case 9: r = ~(s ^ d); break;
    case 10: r = ~d; break;
    case 11: r = s | ~d; break;
    case 12: r = ~s; break;
    case 13: r = ~s | d; break;
    case 14: r = ~(s & d); break;
    default: r = 255; break;
    }
    return r & 255;
}

// GBWII_GFX_PROBE="x,y;x,y": logs each write to those EFB pixels in dumped frames.
static int probe_n = -1, probe_xy[8][2], drawlog;
static uint32_t idmap[EFB_H * EFB_W];   // GBWII_GFX_DRAWLOG: last z-tested draw that wrote each pixel
static const gx_state *probe_st;

static void probe_init(void)
{
    const char *e = getenv("GBWII_GFX_PROBE");
    probe_n = 0;
    drawlog = getenv("GBWII_GFX_DRAWLOG") != 0;
    while (e && *e && probe_n < 8) {
        char *q;
        probe_xy[probe_n][0] = (int)strtol(e, &q, 10);
        if (*q != ',') break;
        probe_xy[probe_n][1] = (int)strtol(q + 1, &q, 10);
        probe_n++;
        e = *q ? q + 1 : q;
    }
}

static void probe(const drawst *ds, int x, int y, uint32_t z, const int *col, const int *r)
{
    for (int i = 0; i < probe_n; i++) {
        if (probe_xy[i][0] != x || probe_xy[i][1] != y || !gfx_frame_dumped()) continue;
        printf("probe %d,%d draw %llu z %06x tev %08x/%08x out %d %d %d %d -> %d %d %d st %d tg %d blend %d%d%d%d z %d%d%d", x, y,
               (unsigned long long)gfx_draws, z, ds->cenv[ds->nstages - 1], ds->aenv[ds->nstages - 1], col[0], col[1], col[2],
               col[3], r[0], r[1], r[2], ds->nstages, ds->ntexgen, ds->blend, ds->bsrc, ds->bdst, ds->bsub, ds->zen, ds->zfunc,
               ds->zupd);
        for (int s = 0; s < ds->nstages; s++) {
            if (!ds->ten[s]) continue;
            gx_texinfo ti;
            gx_tex_info(probe_st, ds->tmap[s], &ti);
            printf(" [s%d m%d c%d %08x %ux%u f%u tl%05x/%u mode %06x %06x tg %08x]", s, ds->tmap[s], ds->tcoord[s], ti.addr, ti.width,
                   ti.height, ti.format, ti.tlut_tmem, ti.tlut_format, probe_st->bp[0x80 + (ds->tmap[s] < 4 ? ds->tmap[s] : 0x1C + ds->tmap[s])],
                   probe_st->bp[0x84 + (ds->tmap[s] < 4 ? ds->tmap[s] : 0x1C + ds->tmap[s])], probe_st->xf_reg[0x40 + ds->tcoord[s]]);
        }
        printf("\n");
    }
}

static float fog_float(uint32_t r)
{
    uint32_t u = (r >> 19 & 1) << 31 | (r >> 11 & 255) << 23 | (r & 0x7FF) << 12;
    float f;
    memcpy(&f, &u, 4);
    return f;
}

// GX fog on the TEV output (Dolphin pixel shader rules, no range adjust).
static void fog(const drawst *ds, uint32_t z, int c[4])
{
    float ze = ds->fproj ? ds->fa * (float)z / 16777216.0f
                         : ds->fa * 16777216.0f / (float)(ds->fbmag - (int)(z >> ds->fbsh));
    float f = fminf(fmaxf(ze - ds->fc, 0), 1);
    switch (ds->fsel) {
    case 4: f = 1 - exp2f(-8 * f); break;
    case 5: f = 1 - exp2f(-8 * f * f); break;
    case 6: f = exp2f(-8 * (1 - f)); break;
    case 7: f = exp2f(-8 * (1 - f) * (1 - f)); break;
    default: break;
    }
    int k = (int)lrintf(f * 256);
    for (int i = 0; i < 3; i++) c[i] = (c[i] * (256 - k) + ds->fcol[i] * k) >> 8;
}

static int q6(int v) { v >>= 2; return v << 2 | v >> 4; }
static int q5(int v) { v >>= 3; return v << 3 | v >> 2; }

static void plot(const drawst *ds, int x, int y, uint32_t z, const int col[4])
{
    size_t o = (size_t)y * EFB_W + x;
    if (!ds->zearly && !ztest(ds, o, z)) return;
    uint8_t *p = efb + 4 * o;
    int d[4] = {p[0], p[1], p[2], efb_has_alpha(ds->efmt) ? p[3] : 255}, r[4];
    if (ds->logic) {
        for (int i = 0; i < 4; i++) r[i] = logic_op(ds->lop, col[i], d[i]);
    } else if (ds->blend && ds->bsub) {
        for (int i = 0; i < 4; i++) r[i] = clampi(d[i] - col[i], 0, 255);
    } else if (ds->blend) {
        for (int i = 0; i < 4; i++) {
            float sv = col[i] * bfac(ds->bsrc, 1, col, d, i), dv = d[i] * bfac(ds->bdst, 0, col, d, i);
            r[i] = clampi((int)lrintf(sv + dv), 0, 255);
        }
    } else memcpy(r, col, sizeof r);
    if (ds->kalpha >= 0) r[3] = ds->kalpha;
    if (ds->efmt == 1) for (int i = 0; i < 4; i++) r[i] = q6(r[i]);
    if (ds->efmt == 2) { r[0] = q5(r[0]); r[1] = q6(r[1]); r[2] = q5(r[2]); }
    if (ds->cupd) { p[0] = (uint8_t)r[0]; p[1] = (uint8_t)r[1]; p[2] = (uint8_t)r[2]; }
    if (ds->aupd) p[3] = (uint8_t)r[3];
    gfx_pixels++;
    if (probe_n) probe(ds, x, y, z, col, r);
    if (drawlog && ds->zen) idmap[o] = (uint32_t)gfx_draws;
}

static void raster_tri(const drawst *ds, const sv *a, const sv *b, const sv *c)
{
    float area = (b->sx - a->sx) * (c->sy - a->sy) - (b->sy - a->sy) * (c->sx - a->sx);
    if (fabsf(area) < 1e-8f) return;
    int x0 = (int)floorf(fminf(a->sx, fminf(b->sx, c->sx))), x1 = (int)ceilf(fmaxf(a->sx, fmaxf(b->sx, c->sx)));
    int y0 = (int)floorf(fminf(a->sy, fminf(b->sy, c->sy))), y1 = (int)ceilf(fmaxf(a->sy, fmaxf(b->sy, c->sy)));
    if (x0 < ds->sx0) x0 = ds->sx0;
    if (y0 < ds->sy0) y0 = ds->sy0;
    if (x1 > ds->sx1) x1 = ds->sx1;
    if (y1 > ds->sy1) y1 = ds->sy1;
    if (x0 > x1 || y0 > y1) return;
    gfx_tris++;
    float inv = 1.0f / area;
    // Screen derivatives of the barycentric weights, for mip selection.
    float d0x = (b->sy - c->sy) * inv, d0y = (c->sx - b->sx) * inv, d1x = (c->sy - a->sy) * inv, d1y = (a->sx - c->sx) * inv;
    float tdx[8][3], tdy[8][3];
    for (int k = 0; k < ds->ntexgen; k++)
        for (int i = 0; i < 3; i++) {
            tdx[k][i] = d0x * (a->t[k][i] - c->t[k][i]) + d1x * (b->t[k][i] - c->t[k][i]);
            tdy[k][i] = d0y * (a->t[k][i] - c->t[k][i]) + d1y * (b->t[k][i] - c->t[k][i]);
        }
    for (int y = y0; y <= y1; y++) {
        float py = (float)y + 0.5f;
        for (int x = x0; x <= x1; x++) {
            float px = (float)x + 0.5f;
            float w0 = ((b->sx - px) * (c->sy - py) - (b->sy - py) * (c->sx - px)) * inv;
            float w1 = ((c->sx - px) * (a->sy - py) - (c->sy - py) * (a->sx - px)) * inv;
            float w2 = 1.0f - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            float iw = w0 * a->iw + w1 * b->iw + w2 * c->iw;
            float pw = iw != 0 ? 1.0f / iw : 0;
            float col[2][4], uv[8][2], lod[8];
            for (int k = 0; k < 2; k++)
                for (int i = 0; i < 4; i++) {
                    float v = (w0 * a->c[k][i] + w1 * b->c[k][i] + w2 * c->c[k][i]) * pw;
                    col[k][i] = v < 0 ? 0 : v > 1 ? 1 : v;
                }
            for (int k = 0; k < ds->ntexgen; k++) {
                float s = w0 * a->t[k][0] + w1 * b->t[k][0] + w2 * c->t[k][0];
                float t = w0 * a->t[k][1] + w1 * b->t[k][1] + w2 * c->t[k][1];
                float q = w0 * a->t[k][2] + w1 * b->t[k][2] + w2 * c->t[k][2];
                if (q == 0) q = 1e-9f;
                uv[k][0] = s / q;
                uv[k][1] = t / q;
                lod[k] = NAN;
                if (!ds->needlod[k]) continue;
                float qx = q + tdx[k][2], qy = q + tdy[k][2];
                if (qx == 0) qx = 1e-9f;
                if (qy == 0) qy = 1e-9f;
                float sx = ((s + tdx[k][0]) / qx - uv[k][0]) * ds->cscale[k][0], tx = ((t + tdx[k][1]) / qx - uv[k][1]) * ds->cscale[k][1];
                float sy = ((s + tdy[k][0]) / qy - uv[k][0]) * ds->cscale[k][0], ty = ((t + tdy[k][1]) / qy - uv[k][1]) * ds->cscale[k][1];
                float rho = fmaxf(sx * sx + tx * tx, sy * sy + ty * ty);
                lod[k] = rho > 0 ? 0.5f * log2f(rho) : -16.0f;
            }
            for (int k = ds->ntexgen; k < 8; k++) { uv[k][0] = uv[k][1] = 0; lod[k] = NAN; }
            float z = w0 * a->sz + w1 * b->sz + w2 * c->sz;
            uint32_t zi = z <= 0 ? 0 : z >= 16777215.0f ? 0xFFFFFF : (uint32_t)z;
            if (ds->zearly && !ztest(ds, (size_t)y * EFB_W + x, zi)) continue;
            int out[4];
            if (!tev(ds, (const float (*)[4])col, (const float (*)[2])uv, lod, out)) continue;
            if (ds->fsel >= 2) fog(ds, zi, out);
            plot(ds, x, y, zi, out);
        }
    }
}

// Homogeneous clip against w > 0 and the near and far planes.
static int clip_poly(float in[][NA], int n, float out[][NA])
{
    static const float pl[3][4] = {{0, 0, 0, 1}, {0, 0, 1, 1}, {0, 0, -1, 0}};
    float tmp[12][NA];
    float (*src)[NA] = in, (*dst)[NA] = tmp;
    for (int p = 0; p < 3; p++) {
        int m = 0;
        float eps = p == 0 ? 1e-6f : 0;
        for (int i = 0; i < n; i++) {
            float *A = src[i], *B = src[(i + 1) % n];
            float da = pl[p][0] * A[0] + pl[p][1] * A[1] + pl[p][2] * A[2] + pl[p][3] * A[3] - eps;
            float db = pl[p][0] * B[0] + pl[p][1] * B[1] + pl[p][2] * B[2] + pl[p][3] * B[3] - eps;
            if (da >= 0 && m < 12) memcpy(dst[m++], A, sizeof(float) * NA);
            if ((da >= 0) != (db >= 0) && m < 12) {
                float t = da / (da - db);
                for (int k = 0; k < NA; k++) dst[m][k] = A[k] + (B[k] - A[k]) * t;
                m++;
            }
        }
        n = m;
        if (!n) return 0;
        src = dst;
        dst = (dst == tmp) ? out : tmp;
    }
    if (src != out) memcpy(out, src, sizeof(float) * NA * (size_t)n);
    return n;
}

static void lit(const gx_state *st, int ch, const float *pos, const float *nrm, const uint8_t *vc, int has_vc, float out[4])
{
    uint32_t cc = st->xf_reg[0x0E + ch], acc = st->xf_reg[0x10 + ch];
    uint32_t matr = st->xf_reg[0x0C + ch], ambr = st->xf_reg[0x0A + ch];
    float mat[4], amb[4], one = 1.0f;
    for (int i = 0; i < 4; i++) {
        float vcol = has_vc ? vc[i] / 255.0f : one;
        uint32_t ctl = i < 3 ? cc : acc;
        mat[i] = (ctl & 1) ? vcol : ((matr >> (24 - 8 * i)) & 255) / 255.0f;
        amb[i] = (ctl & 0x40) ? vcol : ((ambr >> (24 - 8 * i)) & 255) / 255.0f;
    }
    for (int i = 0; i < 4; i++) {
        uint32_t ctl = i < 3 ? cc : acc;
        if (!(ctl & 2)) { out[i] = mat[i]; continue; }
        uint32_t mask = ((ctl >> 2) & 15) | ((ctl >> 11) & 15) << 4;
        int dfn = (ctl >> 7) & 3, atten = ctl >> 9 & 1, spot = ctl >> 10 & 1;
        float sum = amb[i];
        for (int l = 0; l < 8; l++) {
            if (!(mask >> l & 1)) continue;
            unsigned b = 0x600 + 0x10 * l;
            float lc = ((st->xf_mem[b + 3] >> (24 - 8 * i)) & 255) / 255.0f;
            float a0 = xf_f(st, b + 4), a1 = xf_f(st, b + 5), a2 = xf_f(st, b + 6);
            float k0 = xf_f(st, b + 7), k1 = xf_f(st, b + 8), k2 = xf_f(st, b + 9);
            float L[3] = {xf_f(st, b + 10), xf_f(st, b + 11), xf_f(st, b + 12)};
            float D[3] = {xf_f(st, b + 13), xf_f(st, b + 14), xf_f(st, b + 15)};
            float att = 1, ld[3];
            if (atten && !spot) {
                // specular: the light position is a direction
                float len = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
                for (int k = 0; k < 3; k++) ld[k] = len > 0 ? L[k] / len : 0;
                float nd = ld[0] * nrm[0] + ld[1] * nrm[1] + ld[2] * nrm[2];
                float c = nd >= 0 ? fmaxf(0, nrm[0] * D[0] + nrm[1] * D[1] + nrm[2] * D[2]) : 0;
                float den = k0 + k1 * c + k2 * c * c;
                att = den != 0 ? fmaxf(0, a0 + a1 * c + a2 * c * c) / den : 0;
            } else {
                for (int k = 0; k < 3; k++) ld[k] = L[k] - pos[k];
                float d2 = ld[0] * ld[0] + ld[1] * ld[1] + ld[2] * ld[2], dist = sqrtf(d2);
                for (int k = 0; k < 3; k++) ld[k] = dist > 0 ? ld[k] / dist : 0;
                if (atten) {
                    float c = fmaxf(0, ld[0] * D[0] + ld[1] * D[1] + ld[2] * D[2]);
                    float den = k0 + k1 * dist + k2 * d2;
                    att = den != 0 ? fmaxf(0, a0 + a1 * c + a2 * c * c) / den : 0;
                }
            }
            float d = 1;
            if (dfn) {
                d = ld[0] * nrm[0] + ld[1] * nrm[1] + ld[2] * nrm[2];
                if (dfn == 2 && d < 0) d = 0;
            }
            sum += d * att * lc;
        }
        if (sum < 0) sum = 0;
        if (sum > 1) sum = 1;
        out[i] = mat[i] * sum;
    }
}

static void load_map(const gx_state *st, drawst *ds, int m, int load_tex)
{
    if (ds->used[m]) return;
    ds->used[m] = 1;
    int r = m < 4 ? m : 0x20 + m - 4;
    uint32_t mode = st->bp[0x80 + r], m1 = st->bp[0x84 + r];
    ds->wrap_s[m] = (int)(mode & 3);
    ds->wrap_t[m] = (int)((mode >> 2) & 3);
    ds->magl[m] = (int)(mode >> 4 & 1);
    ds->minl[m] = (int)(mode >> 7 & 1);
    ds->mip[m] = (mode >> 5 & 3) != 0;
    ds->mipl[m] = (mode >> 5 & 3) == 2;
    ds->lbias[m] = (float)((int32_t)(mode << 15) >> 24) / 32.0f;
    ds->lmin[m] = (float)(m1 & 255) / 16.0f;
    ds->lmax[m] = (float)(m1 >> 8 & 255) / 16.0f;
    uint32_t nlev = 1;
    if (ds->mip[m]) {
        gx_texinfo ti;
        gx_tex_info(st, m, &ti);
        uint32_t big = ti.width > ti.height ? ti.width : ti.height;
        while ((big >> nlev) && nlev < MAXLEV && (float)nlev <= ds->lmax[m]) nlev++;
    }
    ds->nlev[m] = nlev;
    if (load_tex) ds->tex[m] = tex_get(st, m, nlev);
}

void gfx_setup(const gx_state *st, drawst *ds, int load_tex)
{
    uint32_t gen = st->bp[0x00];
    memset(ds, 0, sizeof *ds);
    ds->nstages = (int)((gen >> 10) & 15) + 1;
    ds->ntexgen = (int)(st->xf_reg[0x3F] & 15);
    if (ds->ntexgen > 8) ds->ntexgen = 8;
    ds->ncol = (int)(st->xf_reg[0x09] & 3);
    for (int s = 0; s < ds->nstages; s++) {
        uint32_t t = st->bp[0x28 + s / 2] >> (s & 1 ? 12 : 0);
        uint32_t ks = st->bp[0xF6 + s / 2] >> (s & 1 ? 10 : 0);
        ds->cenv[s] = st->bp[0xC0 + 2 * s];
        ds->aenv[s] = st->bp[0xC1 + 2 * s];
        ds->tmap[s] = (int)(t & 7);
        ds->tcoord[s] = (int)((t >> 3) & 7);
        ds->ten[s] = (int)((t >> 6) & 1);
        ds->rsel[s] = (int)((t >> 7) & 7);
        ds->kc[s] = (int)((ks >> 4) & 31);
        ds->ka[s] = (int)((ks >> 9) & 31);
        for (int k = 0; k < 2; k++) {
            int table = (int)((ds->aenv[s] >> (2 * k)) & 3);
            uint32_t lo = st->bp[0xF6 + 2 * table], hi = st->bp[0xF7 + 2 * table];
            uint8_t *sw = k ? ds->tswap[s] : ds->rswap[s];
            sw[0] = lo & 3; sw[1] = (lo >> 2) & 3; sw[2] = hi & 3; sw[3] = (hi >> 2) & 3;
        }
        if (ds->ten[s]) load_map(st, ds, ds->tmap[s], load_tex);
    }
    for (int s = 0; s < ds->nstages; s++)
        if (ds->ten[s] && ds->tcoord[s] < ds->ntexgen && (ds->mip[ds->tmap[s]] || ds->magl[ds->tmap[s]] != ds->minl[ds->tmap[s]]))
            ds->needlod[ds->tcoord[s]] = 1;
    for (int k = 0; k < 8; k++) {
        ds->cscale[k][0] = (float)((st->bp[0x30 + 2 * k] & 0xFFFF) + 1);
        ds->cscale[k][1] = (float)((st->bp[0x31 + 2 * k] & 0xFFFF) + 1);
    }
    int nind = ds->nind = (int)((gen >> 16) & 7);
    uint32_t iref = st->bp[0x27];
    for (int i = 0; i < 4; i++) {
        ds->iref_map[i] = (int)((iref >> (6 * i)) & 7);
        ds->iref_coord[i] = (int)((iref >> (6 * i + 3)) & 7);
        uint32_t ss = st->bp[0x25 + i / 2] >> (8 * (i & 1));
        ds->ind_ss[i][0] = (int)(ss & 15);
        ds->ind_ss[i][1] = (int)((ss >> 4) & 15);
        if (i < nind) load_map(st, ds, ds->iref_map[i], load_tex);
    }
    for (int m = 0; m < 3; m++) {
        uint32_t r0 = st->bp[0x06 + 3 * m], r1 = st->bp[0x07 + 3 * m], r2 = st->bp[0x08 + 3 * m];
        int sc = (int)((r0 >> 22) & 3) | (int)((r1 >> 22) & 3) << 2 | (int)((r2 >> 22) & 3) << 4;
        float f = ldexpf(1.0f / 1024.0f, sc - 17);
        uint32_t rr[3] = {r0, r1, r2};
        for (int c = 0; c < 3; c++) {
            ds->imtx[m][0][c] = (float)(((int32_t)(rr[c] << 21)) >> 21) * f;
            ds->imtx[m][1][c] = (float)(((int32_t)(rr[c] << 10)) >> 21) * f;
        }
    }
    for (int s = 0; s < ds->nstages; s++) ds->indcmd[s] = nind ? st->bp[0x10 + s] & 0x1FFFFF : 0;
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++) { ds->reg[i][k] = st->tev_reg[i][k]; ds->kon[i][k] = st->tev_konst[i][k]; }
    uint32_t ac = st->bp[0xF3];
    ds->aref0 = (int)(ac & 255); ds->aref1 = (int)((ac >> 8) & 255);
    ds->ac0 = (int)((ac >> 16) & 7); ds->ac1 = (int)((ac >> 19) & 7); ds->alogic = (int)((ac >> 22) & 3);
    uint32_t zm = st->bp[0x40], bm = st->bp[0x41];
    ds->zen = zm & 1; ds->zfunc = (int)((zm >> 1) & 7); ds->zupd = (zm >> 4) & 1;
    ds->blend = bm & 1; ds->bdst = (int)((bm >> 5) & 7); ds->bsrc = (int)((bm >> 8) & 7); ds->bsub = (bm >> 11) & 1;
    ds->cupd = (bm >> 3) & 1; ds->aupd = (bm >> 4) & 1;
    ds->logic = !ds->blend && (bm >> 1 & 1); ds->lop = (int)((bm >> 12) & 15);
    ds->kalpha = st->bp[0x42] >> 8 & 1 ? (int)(st->bp[0x42] & 255) : -1;
    ds->efmt = efb_fmt(st);
    uint32_t f3 = st->bp[0xF1], fc = st->bp[0xF2];
    ds->fsel = (int)(f3 >> 21 & 7); ds->fproj = (int)(f3 >> 20 & 1);
    ds->fa = fog_float(st->bp[0xEE]); ds->fc = fog_float(f3);
    ds->fbmag = (int)(st->bp[0xEF] & 0xFFFFFF); ds->fbsh = (int)(st->bp[0xF0] & 31);
    ds->fcol[0] = fc >> 16 & 255; ds->fcol[1] = fc >> 8 & 255; ds->fcol[2] = fc & 255;
    ds->zearly = (int)(st->bp[0x43] >> 6 & 1);
    uint32_t tl = st->bp[0x20], br = st->bp[0x21], so = st->bp[0x59];
    int ox = (int)(so & 0x3FF) * 2 - 342, oy = (int)((so >> 10) & 0x3FF) * 2 - 342;
    ds->sx0 = (int)((tl >> 12) & 0x7FF) - 342 - ox; ds->sy0 = (int)(tl & 0x7FF) - 342 - oy;
    ds->sx1 = (int)((br >> 12) & 0x7FF) - 342 - ox; ds->sy1 = (int)(br & 0x7FF) - 342 - oy;
    if (ds->sx0 < 0) ds->sx0 = 0;
    if (ds->sy0 < 0) ds->sy0 = 0;
    if (ds->sx1 > EFB_W - 1) ds->sx1 = EFB_W - 1;
    if (ds->sy1 > EFB_H - 1) ds->sy1 = EFB_H - 1;
}

static void mtx34(const gx_state *st, unsigned base, const float *v, float *o, int rows)
{
    for (int r = 0; r < rows; r++)
        o[r] = xf_f(st, base + 4 * r) * v[0] + xf_f(st, base + 4 * r + 1) * v[1] + xf_f(st, base + 4 * r + 2) * v[2] +
               xf_f(st, base + 4 * r + 3) * v[3];
}

// Position, colours and texgens of one vertex into a clip vertex.
static void xform(const gx_state *st, const gx_draw *d, const gx_vertex *v, float *cv)
{
    float p4[4] = {v->pos[0], v->pos[1], v->pos[2], 1}, e[3];
    mtx34(st, (unsigned)v->pnmtx * 4, p4, e, 3);
    float n[3] = {0, 0, 1};
    if (d->attrs >> GX_A_NRM & 1) {
        unsigned nb = 0x400 + (unsigned)(v->pnmtx & 31) * 3;
        for (int r = 0; r < 3; r++)
            n[r] = xf_f(st, nb + 3 * r) * v->nrm[0] + xf_f(st, nb + 3 * r + 1) * v->nrm[1] + xf_f(st, nb + 3 * r + 2) * v->nrm[2];
        float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (l > 0) { n[0] /= l; n[1] /= l; n[2] /= l; }
    }
    float pr[6];
    for (int i = 0; i < 6; i++) pr[i] = xf_f(st, 0x1020 + i);
    if (st->xf_reg[0x26] & 1) {
        cv[0] = pr[0] * e[0] + pr[1]; cv[1] = pr[2] * e[1] + pr[3]; cv[2] = pr[4] * e[2] + pr[5]; cv[3] = 1;
    } else {
        cv[0] = pr[0] * e[0] + pr[1] * e[2]; cv[1] = pr[2] * e[1] + pr[3] * e[2]; cv[2] = pr[4] * e[2] + pr[5]; cv[3] = -e[2];
    }
    for (int ch = 0; ch < 2; ch++) {
        if (ch < (int)(st->xf_reg[0x09] & 3)) lit(st, ch, e, n, v->clr[ch], d->attrs >> (GX_A_CLR0 + ch) & 1, cv + 4 + 4 * ch);
        else for (int i = 0; i < 4; i++) cv[4 + 4 * ch + i] = 0;
    }
    int ntg = (int)(st->xf_reg[0x3F] & 15);
    for (int k = 0; k < 8; k++) {
        float *t = cv + 12 + 3 * k;
        t[0] = t[1] = 0; t[2] = 1;
        if (k >= ntg) continue;
        uint32_t info = st->xf_reg[0x40 + k];
        int proj = (info >> 1) & 1, form = (info >> 2) & 1, type = (info >> 4) & 7, row = (info >> 7) & 31;
        float src[4] = {0, 0, 1, 1};
        if (row == 0) { src[0] = v->pos[0]; src[1] = v->pos[1]; src[2] = v->pos[2]; }
        else if (row == 1) { src[0] = v->nrm[0]; src[1] = v->nrm[1]; src[2] = v->nrm[2]; }
        else if (row >= 5 && row <= 12) { src[0] = v->uv[row - 5][0]; src[1] = v->uv[row - 5][1]; }
        if (!form) src[2] = 1;
        if (type == 2 || type == 3) {
            t[0] = cv[4 + 4 * (type - 2)]; t[1] = cv[5 + 4 * (type - 2)];
            continue;
        }
        if (type == 1) { t[0] = src[0]; t[1] = src[1]; continue; }
        float o[3];
        mtx34(st, (unsigned)v->texmtx[k] * 4, src, o, proj ? 3 : 2);
        if (!proj) o[2] = 1;
        if (st->xf_reg[0x12] & 1) {
            uint32_t pi = st->xf_reg[0x50 + k];
            float q[4] = {o[0], o[1], o[2], 1};
            if (pi >> 8 & 1) {
                float l = sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
                if (l > 0) { q[0] /= l; q[1] /= l; q[2] /= l; }
            }
            mtx34(st, 0x500 + (pi & 63) * 4, q, o, 3);
        }
        t[0] = o[0]; t[1] = o[1]; t[2] = o[2];
    }
}

static void to_screen(const gx_state *st, const float *cv, sv *s)
{
    float wd = xf_f(st, 0x101A), ht = xf_f(st, 0x101B), zr = xf_f(st, 0x101C);
    float xo = xf_f(st, 0x101D), yo = xf_f(st, 0x101E), fz = xf_f(st, 0x101F);
    float iw = 1.0f / cv[3];
    s->sx = xo - VP_OFS + wd * cv[0] * iw;
    s->sy = yo - VP_OFS + ht * cv[1] * iw;
    s->sz = fz + zr * cv[2] * iw;
    s->iw = iw;
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 4; i++) s->c[k][i] = cv[4 + 4 * k + i] * iw;
    for (int k = 0; k < 8; k++)
        for (int i = 0; i < 3; i++) s->t[k][i] = cv[12 + 3 * k + i] * iw;
}

// One-shot print of a multi-stage draw (GBWII_GFX_DEBUG set).
static void debug_draw(const gx_state *st, const gx_draw *d, const drawst *ds)
{
    static int n;
    if (n++ >= 2) return;
    printf("gfxdbg: prim %02x vat %u attrs %x nverts %u stages %d texgens %d colors %d\n", d->prim, d->vat, d->attrs, d->nverts,
           ds->nstages, ds->ntexgen, ds->ncol);
    for (int m = 0; m < 8; m++) {
        gx_texinfo ti;
        gx_tex_info(st, m, &ti);
        int r = m < 4 ? m : 0x20 + m - 4;
        printf("gfxdbg: map %d addr %08x %ux%u fmt %u mode0 %06x mode1 %06x img1 %06x img2 %06x\n", m, ti.addr, ti.width, ti.height,
               ti.format, st->bp[0x80 + r], st->bp[0x84 + r], st->bp[0x8C + r], st->bp[0x90 + r]);
    }
    for (int s = 0; s < ds->nstages; s++)
        printf("gfxdbg: stage %d cenv %06x aenv %06x map %d coord %d en %d ras %d kc %d ka %d\n", s, ds->cenv[s], ds->aenv[s],
               ds->tmap[s], ds->tcoord[s], ds->ten[s], ds->rsel[s], ds->kc[s], ds->ka[s]);
    for (int k = 0; k < 4; k++)
        printf("gfxdbg: reg%d %d %d %d %d konst %d %d %d %d\n", k, ds->reg[k][0], ds->reg[k][1], ds->reg[k][2], ds->reg[k][3],
               ds->kon[k][0], ds->kon[k][1], ds->kon[k][2], ds->kon[k][3]);
    for (int k = 0; k < ds->ntexgen; k++) printf("gfxdbg: texgen %d info %08x\n", k, st->xf_reg[0x40 + k]);
    printf("gfxdbg: genmode %06x ind %06x %06x %06x %06x iref %06x mtx30 %g %g %g %g / %g %g %g %g dual %x\n", st->bp[0], st->bp[0x10],
           st->bp[0x11], st->bp[0x12], st->bp[0x13], st->bp[0x27], xf_f(st, 120), xf_f(st, 121), xf_f(st, 122), xf_f(st, 123),
           xf_f(st, 124), xf_f(st, 125), xf_f(st, 126), xf_f(st, 127), st->xf_reg[0x12]);
    printf("gfxdbg: ss %06x %06x imtx0 %06x %06x %06x su %06x %06x %06x %06x %06x %06x %06x %06x\n", st->bp[0x25], st->bp[0x26],
           st->bp[6], st->bp[7], st->bp[8], st->bp[0x30], st->bp[0x31], st->bp[0x32], st->bp[0x33], st->bp[0x34], st->bp[0x35],
           st->bp[0x36], st->bp[0x37]);
    for (uint32_t i = 0; i < d->nverts && i < 4; i++)
        printf("gfxdbg: v%u pos %g %g %g uv0 %g %g uv1 %g %g clr %02x%02x%02x%02x pn %u tm %u\n", i, d->v[i].pos[0], d->v[i].pos[1],
               d->v[i].pos[2], d->v[i].uv[0][0], d->v[i].uv[0][1], d->v[i].uv[1][0], d->v[i].uv[1][1], d->v[i].clr[0][0],
               d->v[i].clr[0][1], d->v[i].clr[0][2], d->v[i].clr[0][3], d->v[i].pnmtx, d->v[i].texmtx[0]);
}

static void log_draw(const gx_state *st, const gx_draw *d, const drawst *ds)
{
    printf("gfxdraw %llu prim %02x nv %u attrs %x st %d tg %d col %d ind %06x cull %u blend %06x z %02x pe %06x", (unsigned long long)gfx_draws,
           d->prim, d->nverts, d->attrs, ds->nstages, ds->ntexgen, ds->ncol, st->bp[0x27], st->bp[0] >> 14 & 3, st->bp[0x41],
           st->bp[0x40], st->bp[0x43]);
    for (int s = 0; s < ds->nstages; s++) {
        printf(" | s%d c%06x a%06x ras%d", s, ds->cenv[s], ds->aenv[s], ds->rsel[s]);
        if (ds->indcmd[s]) printf(" ind%06x", ds->indcmd[s]);
        if (!ds->ten[s]) continue;
        gx_texinfo ti;
        int m = ds->tmap[s], r = m < 4 ? m : 0x1C + m;
        gx_tex_info(st, m, &ti);
        printf(" m%d tc%d %08x %ux%u f%u tl%05x/%u md %06x %06x tg %08x/%08x", m, ds->tcoord[s], ti.addr, ti.width, ti.height, ti.format,
               ti.tlut_tmem, ti.tlut_format, st->bp[0x80 + r], st->bp[0x84 + r], st->xf_reg[0x40 + ds->tcoord[s]],
               st->xf_reg[0x50 + ds->tcoord[s]]);
    }
    printf(" | chan %06x %06x mat %08x amb %08x v0 pn%u tm%u\n", st->xf_reg[0x0E], st->xf_reg[0x10], st->xf_reg[0x0C], st->xf_reg[0x0A],
           d->nverts ? d->v[0].pnmtx : 0, d->nverts ? d->v[0].texmtx[0] : 0);
}

static int inside(const float *cv) { return cv[3] > 0 && cv[2] + cv[3] >= 0 && cv[2] <= 0; }

// Lines and points as screen quads: width and size from BP 0x22 in sixths of a pixel. Clipped by dropping.
static void draw_lp(const gx_state *st, const gx_draw *d, float (*cvs)[NA], gfx_tri_fn tri, void *u)
{
    int k = d->kind;
    float lw = (float)(st->bp[0x22] & 255) / 6.0f, ps = (float)(st->bp[0x22] >> 8 & 255) / 6.0f;
    for (uint32_t i = 0; i + k - 1 < d->nidx; i += k) {
        sv q[4], e[2];
        int ok = 1;
        for (int j = 0; j < k; j++) {
            uint32_t vi = d->idx[i + j];
            if ((d->v[vi].flags & GX_VF_SKIP) || !inside(cvs[vi])) ok = 0;
            else to_screen(st, cvs[vi], &e[j]);
        }
        if (!ok) { gfx_skipped_prims++; continue; }
        float h = (k == 1 ? ps : lw) * 0.5f, ox[4], oy[4];
        if (k == 1) {
            q[0] = q[1] = q[2] = q[3] = e[0];
            ox[0] = -h; oy[0] = -h; ox[1] = h; oy[1] = -h; ox[2] = h; oy[2] = h; ox[3] = -h; oy[3] = h;
        } else {
            q[0] = q[3] = e[0];
            q[1] = q[2] = e[1];
            int horiz = fabsf(e[1].sx - e[0].sx) >= fabsf(e[1].sy - e[0].sy);
            for (int j = 0; j < 4; j++) {
                float sg = (j == 0 || j == 1) ? -h : h;
                ox[j] = horiz ? 0 : sg;
                oy[j] = horiz ? sg : 0;
            }
        }
        for (int j = 0; j < 4; j++) { q[j].sx += ox[j]; q[j].sy += oy[j]; }
        tri(u, &q[0], &q[1], &q[2]);
        tri(u, &q[0], &q[2], &q[3]);
    }
}

static int cull_mode(const gx_state *st) { return (int)((st->bp[0x00] >> 14) & 3); }
int gfx_cull = 1;

uint64_t gfx_ns;

static void draw(const gx_state *st, const gx_draw *d);

#ifdef _WIN32
int gfx_backend = GFX_GL;
#else
int gfx_backend = GFX_SOFT;
#endif
int gfx_scale = 1;

void gfx_draw(const gx_state *st, const gx_draw *d)
{
    gfx_draws++;
    if (!gfx_frame_active()) return;
    uint64_t t = rt_host_ns();
    gfx_lay_begin(st, d);
    if (gfx_backend != GFX_GL) draw(st, d);
    if (gfx_backend != GFX_SOFT) gl_draw(st, d);
    gfx_ns += rt_host_ns() - t;
}

static void soft_tri(void *u, const sv *a, const sv *b, const sv *c) { raster_tri(u, a, b, c); }

static void draw(const gx_state *st, const gx_draw *d)
{
    drawst ds;
    if (gfx_lay_skip()) return;
    if (probe_n < 0) probe_init();
    probe_st = st;
    gfx_setup(st, &ds, 1);
    gfx_lay_scissor(&ds);
    if (getenv("GBWII_GFX_DEBUG") && ds.nstages >= 3) debug_draw(st, d, &ds);
    if (drawlog && gfx_frame_dumped()) log_draw(st, d, &ds);
    gfx_lay_geom(st, d, soft_tri, &ds);
}

// Transform, clip and cull one draw; each screen triangle goes to tri.
void gfx_geom(const gx_state *st, const gx_draw *d, gfx_tri_fn tri, void *u)
{
    int cm = cull_mode(st);
    if (cm == 3) return;
    static float (*cvs)[NA];
    static uint32_t cap;
    if (d->nverts > cap) {
        free(cvs);
        cap = d->nverts + 64;
        cvs = malloc(sizeof *cvs * cap);
        if (!cvs) { cap = 0; return; }
    }
    for (uint32_t i = 0; i < d->nverts; i++) xform(st, d, &d->v[i], cvs[i]);
    if (d->kind != GX_KIND_TRI) { draw_lp(st, d, cvs, tri, u); return; }
    for (uint32_t i = 0; i + 2 < d->nidx; i += 3) {
        uint32_t ia = d->idx[i], ib = d->idx[i + 1], ic = d->idx[i + 2];
        if ((d->v[ia].flags | d->v[ib].flags | d->v[ic].flags) & GX_VF_SKIP) continue;
        float in[3][NA], out[12][NA];
        memcpy(in[0], cvs[ia], sizeof in[0]);
        memcpy(in[1], cvs[ib], sizeof in[1]);
        memcpy(in[2], cvs[ic], sizeof in[2]);
        int n = clip_poly(in, 3, out);
        if (n < 3) continue;
        sv s[12];
        for (int k = 0; k < n; k++) to_screen(st, out[k], &s[k]);
        if (gfx_cull && cm) {
            float area = (s[1].sx - s[0].sx) * (s[2].sy - s[0].sy) - (s[1].sy - s[0].sy) * (s[2].sx - s[0].sx);
            // GX front faces are clockwise on screen (y down), which is a positive area here.
            if (cm == 1 && area < 0) continue;
            if (cm == 2 && area > 0) continue;
        }
        for (int k = 1; k + 1 < n; k++) tri(u, &s[0], &s[k], &s[k + 1]);
    }
}

// PNG with stored (uncompressed) deflate blocks: no zlib in the link.
static uint32_t crc_tab[256];

static uint32_t crc(uint32_t c, const uint8_t *p, size_t n)
{
    if (!crc_tab[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            crc_tab[i] = v;
        }
    c = ~c;
    for (size_t i = 0; i < n; i++) c = crc_tab[(c ^ p[i]) & 255] ^ (c >> 8);
    return ~c;
}

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }

static void chunk(FILE *f, const char *type, const uint8_t *data, size_t n)
{
    uint8_t h[8];
    be32(h, (uint32_t)n);
    memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    uint32_t c = crc(crc(0, (const uint8_t *)type, 4), data, n);
    be32(h, c);
    fwrite(h, 1, 4, f);
}

int gfx_png_write(const char *path, const uint8_t *rgb, int w, int h)
{
    size_t raw = (size_t)(w * 3 + 1) * h, nblk = (raw + 65534) / 65535;
    uint8_t *z = malloc(raw + nblk * 5 + 6), *row = malloc(raw);
    if (!z || !row) { free(z); free(row); return -1; }
    for (int y = 0; y < h; y++) {
        row[(size_t)y * (w * 3 + 1)] = 0;
        memcpy(row + (size_t)y * (w * 3 + 1) + 1, rgb + (size_t)y * w * 3, (size_t)w * 3);
    }
    size_t o = 0;
    z[o++] = 0x78; z[o++] = 0x01;
    uint32_t s1 = 1, s2 = 0;
    for (size_t i = 0; i < raw; i++) { s1 = (s1 + row[i]) % 65521; s2 = (s2 + s1) % 65521; }
    for (size_t p = 0; p < raw; p += 65535) {
        size_t n = raw - p < 65535 ? raw - p : 65535;
        z[o++] = p + n >= raw;
        z[o++] = (uint8_t)n; z[o++] = (uint8_t)(n >> 8);
        z[o++] = (uint8_t)~n; z[o++] = (uint8_t)(~n >> 8);
        memcpy(z + o, row + p, n);
        o += n;
    }
    be32(z + o, s2 << 16 | s1);
    o += 4;
    FILE *f = fopen(path, "wb");
    if (!f) { free(z); free(row); return -1; }
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    uint8_t ih[13];
    be32(ih, (uint32_t)w); be32(ih + 4, (uint32_t)h);
    ih[8] = 8; ih[9] = 2; ih[10] = ih[11] = ih[12] = 0;
    fwrite(sig, 1, 8, f);
    chunk(f, "IHDR", ih, 13);
    chunk(f, "IDAT", z, o);
    chunk(f, "IEND", 0, 0);
    fclose(f);
    free(z);
    free(row);
    return 0;
}

// The frames folder next to the exe, made on first use; 0 when the exe folder is unknown.
const char *gfx_frame_dir(void)
{
    if (!frame_dir[0]) {
        char exe[900];
        if (rt_exe_dir(exe, sizeof exe)) return 0;
        snprintf(frame_dir, sizeof frame_dir, "%s/frames", exe);
        mkdir(frame_dir, 0755);
    }
    return frame_dir;
}

static void dump(int x0, int y0, int w, int h)
{
    if (!gfx_frame_dir()) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x0 + w > EFB_W) w = EFB_W - x0;
    if (y0 + h > EFB_H) h = EFB_H - y0;
    if (w <= 0 || h <= 0) return;
    uint8_t *rgb = malloc((size_t)w * h * 3);
    if (!rgb) return;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t *p = efb + 4 * ((size_t)(y0 + y) * EFB_W + x0 + x);
            memcpy(rgb + 3 * ((size_t)y * w + x), p, 3);
        }
    char path[1100];
    if (drawlog) {
        snprintf(path, sizeof path, "%s/frame_%05llu.ids", frame_dir, (unsigned long long)gfx_xfb_copies);
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(idmap, 4, sizeof idmap / 4, f); fclose(f); }
        memset(idmap, 0, sizeof idmap);
    }
    snprintf(path, sizeof path, "%s/frame_%05llu.png", frame_dir, (unsigned long long)gfx_xfb_copies);
    if (!gfx_png_write(path, rgb, w, h)) {
        gfx_dumped++;
        printf("gfx: wrote %s (%dx%d, %llu draws, %llu tris, %llu pixels so far)\n", path, w, h,
               (unsigned long long)gfx_draws, (unsigned long long)gfx_tris, (unsigned long long)gfx_pixels);
    }
    free(rgb);
}

// Drops cached textures that overlap guest memory [a, a + n).
static void tex_invalidate(uint32_t a, uint32_t n)
{
    for (int i = 0; i < ntcache; ) {
        tex_ent *e = &tcache[i];
        uint32_t sz = e->bytes ? e->bytes : gx_tex_size(e->fmt, e->w, e->h);
        if (e->addr < a + n && a < e->addr + sz) {
            free(e->px);
            *e = tcache[--ntcache];
        } else i++;
    }
}

// One EFB texel for a copy: colour, or depth as (high, mid, low) bytes.
static void efb_px(int x, int y, int depth, int efmt, int o[4])
{
    x = clampi(x, 0, EFB_W - 1);
    y = clampi(y, 0, EFB_H - 1);
    size_t i = (size_t)y * EFB_W + x;
    if (depth) {
        uint32_t z = zbuf[i];
        o[0] = z >> 16 & 255; o[1] = z >> 8 & 255; o[2] = z & 255; o[3] = 255;
        return;
    }
    const uint8_t *p = efb + 4 * i;
    o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = efb_has_alpha(efmt) ? p[3] : 255;
}

// Decodes the copy command and its BP registers; 0 when the copy is empty or out of memory.
int gfx_copy_parse(const gx_state *st, uint32_t v, gfx_copyinfo *c)
{
    uint32_t tl = st->bp[0x49], wh = st->bp[0x4A];
    c->x0 = (int)(tl & 0x3FF); c->y0 = (int)((tl >> 10) & 0x3FF);
    c->w = (int)(wh & 0x3FF) + 1; c->h = (int)((wh >> 10) & 0x3FF) + 1;
    int fmt = (int)(v >> 3 & 15);
    c->fmt = fmt = fmt >> 1 | (fmt & 1) << 3;
    c->half = v >> 9 & 1; c->efmt = efb_fmt(st); c->depth = c->efmt == 3;
    c->inten = !c->depth && (v >> 15 & 1) && (fmt <= 3 || fmt == 8);
    c->dst = (st->bp[0x4B] & 0xFFFFFF) << 5 & 0x1FFFFFFF; c->stride = (st->bp[0x4D] & 0x3FF) << 5;
    c->cw = c->half ? c->w >> 1 : c->w; c->ch = c->half ? c->h >> 1 : c->h;
    if (c->cw <= 0 || c->ch <= 0) return 0;
    // Copy filter: 7 taps of 6 bits, folded to rows y-1, y, y+1 as Dolphin does.
    uint32_t f0 = st->bp[0x53], f1 = st->bp[0x54];
    int k[7] = {(int)(f0 & 63), (int)(f0 >> 6 & 63), (int)(f0 >> 12 & 63), (int)(f0 >> 18 & 63),
                (int)(f1 & 63), (int)(f1 >> 6 & 63), (int)(f1 >> 12 & 63)};
    c->tap[0] = k[0] + k[1]; c->tap[1] = k[2] + k[3] + k[4]; c->tap[2] = k[5] + k[6];
    c->filt = !c->depth && !(c->tap[0] == 0 && c->tap[1] == 64 && c->tap[2] == 0);
    c->ctop = v & 1; c->cbot = v >> 1 & 1;
    switch (fmt) {
    case 0: c->bw = 8; c->bh = 8; c->bpp = 4; break;
    case 1: case 2: case 7: case 8: case 9: case 10: c->bw = 8; c->bh = 4; c->bpp = 8; break;
    case 6: c->bw = 4; c->bh = 4; c->bpp = 32; break;
    default: c->bw = 4; c->bh = 4; c->bpp = 16; break;
    }
    c->tiles_x = (c->cw + c->bw - 1) / c->bw; c->tiles_y = (c->ch + c->bh - 1) / c->bh;
    c->tbytes = (uint32_t)(c->bw * c->bh * c->bpp / 8);
    if (!c->stride) c->stride = (uint32_t)c->tiles_x * c->tbytes;
    return (uint64_t)c->dst + (uint64_t)c->stride * c->tiles_y <= 0x20000000u;
}

// Stores texel i of a tile in the copy format; the tile starts zeroed.
void gfx_copy_encode(int fmt, uint8_t *out, int i, const int px[4])
{
    int r = px[0], g = px[1], b = px[2], a = px[3];
    switch (fmt) {
    case 0: out[i / 2] |= (uint8_t)((r >> 4) << (i & 1 ? 0 : 4)); break;
    case 1: case 8: out[i] = (uint8_t)r; break;
    case 2: out[i] = (uint8_t)((a & 0xF0) | r >> 4); break;
    case 7: out[i] = (uint8_t)a; break;
    case 9: out[i] = (uint8_t)g; break;
    case 10: out[i] = (uint8_t)b; break;
    case 3: out[2 * i] = (uint8_t)a; out[2 * i + 1] = (uint8_t)r; break;
    case 11: out[2 * i] = (uint8_t)g; out[2 * i + 1] = (uint8_t)r; break;
    case 12: out[2 * i] = (uint8_t)b; out[2 * i + 1] = (uint8_t)g; break;
    case 4: {
        int p = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3;
        out[2 * i] = (uint8_t)(p >> 8); out[2 * i + 1] = (uint8_t)p;
        break;
    }
    case 5: {
        int p = a >= 0xE0 ? 0x8000 | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3
                          : (a >> 5) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | b >> 4;
        out[2 * i] = (uint8_t)(p >> 8); out[2 * i + 1] = (uint8_t)p;
        break;
    }
    case 6:
        out[2 * i] = (uint8_t)a; out[2 * i + 1] = (uint8_t)r;
        out[32 + 2 * i] = (uint8_t)g; out[33 + 2 * i] = (uint8_t)b;
        break;
    default: break;
    }
}

// EFB copy into guest memory in GX tile layout, with the vertical copy filter and the 2x2 box filter.
static void copy_to_tex(const gx_state *st, uint32_t v)
{
    gfx_copyinfo c;
    if (!gfx_copy_parse(st, v, &c)) return;
    int x0 = c.x0, y0 = c.y0, w = c.w, h = c.h, half = c.half, depth = c.depth, efmt = c.efmt;
    for (int ty = 0; ty < c.tiles_y; ty++)
        for (int tx = 0; tx < c.tiles_x; tx++) {
            uint8_t *out = gmem + c.dst + (size_t)ty * c.stride + (size_t)tx * c.tbytes;
            memset(out, 0, c.tbytes);
            for (int i = 0; i < c.bw * c.bh; i++) {
                int ox = tx * c.bw + i % c.bw, oy = ty * c.bh + i / c.bw;
                int px[4] = {0, 0, 0, 0}, n = half ? 2 : 1;
                for (int sy = 0; sy < n; sy++)
                    for (int sx = 0; sx < n; sx++) {
                        int x = x0 + clampi(ox * n + sx, 0, w - 1), y = y0 + clampi(oy * n + sy, 0, h - 1), q[4];
                        if (!c.filt) {
                            efb_px(x, y, depth, efmt, q);
                            for (int k = 0; k < 4; k++) px[k] += q[k];
                            continue;
                        }
                        int acc[4] = {0, 0, 0, 0};
                        for (int t = 0; t < 3; t++) {
                            int yy = y + t - 1;
                            if (c.ctop && yy < y0) yy = y0;
                            if (c.cbot && yy > y0 + h - 1) yy = y0 + h - 1;
                            efb_px(x, yy, 0, efmt, q);
                            for (int k = 0; k < 3; k++) acc[k] += q[k] * c.tap[t];
                            if (t == 1) acc[3] = q[3];
                        }
                        for (int k = 0; k < 3; k++) px[k] += clampi(acc[k] >> 6, 0, 255);
                        px[3] += acc[3];
                    }
                for (int k = 0; k < 4; k++) px[k] /= n * n;
                if (c.inten) {
                    int y = ((66 * px[0] + 129 * px[1] + 25 * px[2] + 128) >> 8) + 16;
                    px[0] = px[1] = px[2] = clampi(y, 0, 255);
                }
                gfx_copy_encode(c.fmt, out, i, px);
            }
        }
    tex_invalidate(c.dst, c.stride * (uint32_t)c.tiles_y);
    if (getenv("GBWII_GFX_COPYLOG") || (drawlog && gfx_frame_dumped()))
        printf("gfxcopy: frame %llu src %d,%d %dx%d fmt %d%s%s half %d -> %08x stride %u clear %u filt %d\n",
               (unsigned long long)gfx_xfb_copies, x0, y0, w, h, c.fmt, depth ? " z" : "", c.inten ? " i" : "", half, c.dst,
               c.stride, v >> 11 & 1, c.filt);
}

// BP 0x52: EFB copy to the XFB or to a texture, then the optional clear.
static void efb_copy(const gx_state *st, uint32_t v)
{
    uint32_t tl = st->bp[0x49], wh = st->bp[0x4A];
    int x0 = (int)(tl & 0x3FF), y0 = (int)((tl >> 10) & 0x3FF);
    int w = (int)(wh & 0x3FF) + 1, h = (int)((wh >> 10) & 0x3FF) + 1;
    int soft = gfx_backend != GFX_GL, gl = gfx_backend != GFX_SOFT;
    if (v >> 14 & 1) {
        if (gfx_frame_active()) gfx_lay_bars(soft ? efb : 0, gl);
        int dumped = gfx_frame_dumped();
        if (soft && dumped) dump(x0, y0, w, h);
        if (!soft && dumped) gfx_dumped++;
        int act = gfx_frame_active();
        if (soft && act) gfx_present_frame(efb, EFB_W, x0, y0, w, h);
        if (gl && (act || dumped)) gl_xfb(x0, y0, w, h, dumped, act);
        gfx_xfb_copies++;
        if (act) gfx_lay_frame_end();
        if (soft) tex_flush();
        if (gl) gl_tex_flush();
    } else {
        gfx_tex_copies++;
        gfx_copyinfo ci;
        if (mp_det && gx_guest_side() && gfx_copy_parse(st, v, &ci)) mp_hash_exclude(ci.dst, ci.stride * (uint32_t)ci.tiles_y);
        if (gfx_copy_parse(st, v, &ci)) gfx_lay_copy(ci.dst, ci.w, ci.h);
        if (getenv("GBWII_LAY_LOG") && gfx_frame_dumped() && gfx_copy_parse(st, v, &ci))
            printf("lay: copy at draw %llu src %d %d %d %d half %d fmt %d dst %08x\n", (unsigned long long)gfx_draws, ci.x0, ci.y0, ci.w, ci.h,
                   ci.half, ci.fmt, ci.dst);
        // soft goes first: in both mode the GL copy cache hashes the memory that soft wrote
        if (soft && gfx_frame_active()) copy_to_tex(st, v);
        if (gl && gfx_frame_active()) gl_copy(st, v);
    }
    if (!(v >> 11 & 1) || !gfx_frame_active()) return;
    if (gl) gl_clear(st);
    if (!soft) return;
    uint32_t ar = st->bp[0x4F], gb = st->bp[0x50], zc = st->bp[0x51] & 0xFFFFFF;
    uint8_t c[4] = {(uint8_t)ar, (uint8_t)(gb >> 8), (uint8_t)gb, (uint8_t)(ar >> 8)};
    int cu = st->bp[0x41] >> 3 & 1, au = st->bp[0x41] >> 4 & 1, zu = st->bp[0x40] >> 4 & 1;
    for (int y = y0; y < y0 + h && y < EFB_H; y++)
        for (int x = x0; x < x0 + w && x < EFB_W; x++) {
            uint8_t *p = efb + 4 * ((size_t)y * EFB_W + x);
            if (cu) memcpy(p, c, 3);
            if (au) p[3] = c[3];
            if (zu) zbuf[(size_t)y * EFB_W + x] = zc;
        }
}

void gfx_bp(const gx_state *st, uint8_t reg, uint32_t val)
{
    if (reg == 0x52) { uint64_t t = rt_host_ns(); efb_copy(st, val); gfx_ns += rt_host_ns() - t; }
    else if (reg == 0x66) {
        if (gfx_backend != GFX_GL) tex_flush();
        if (gfx_backend != GFX_SOFT) gl_tex_flush();
    }
}
