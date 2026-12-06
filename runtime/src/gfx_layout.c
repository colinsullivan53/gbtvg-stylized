// gfx_layout.c: screen layout of each draw for the widescreen 2D fix and the per-player view of a split screen
// SPDX-License-Identifier: GPL-3.0-or-later
// The rules and their reasons are in GFX.md, section "Widescreen 2D and the per-player view".
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx_layout.h"
#include "game_patch.h"
#include "mp_session.h"
#include "photo_mode.h"
#include "settings.h"

extern uint8_t *gmem;

#define VIEW_COUNT 0x80768650u      // r13-0x4750: views drawn this frame, 2 = two-player split
#define VP_OFS 342.0f
#define FW 640.0f
#define CELL 4                      // grid cell in EFB pixels
#define GW (EFB_W / CELL)
#define GH (EFB_H / CELL)
#define DX 12                       // pieces closer than about this join into one element
#define DY 4
#define EDGE 64.0f                 // per-player view: HUD this close to an edge of the half keeps its offset
#define WIDE 600.0f                 // an element this wide is a screen-wide bar, fade or video: no x scale
#define MAXP 65536

static uint32_t g32(uint32_t a)
{
    uint32_t v;
    memcpy(&v, gmem + (a & 0x1FFFFFFFu), 4);
    return __builtin_bswap32(v);
}

int gfx_ws_hud(void)
{
    static int env = -2;
    if (env == -2) { const char *s = getenv("GBWII_WS_HUD"); env = s ? atoi(s) != 0 : -1; }
    return env >= 0 ? env : settings.ws_hud != 0;
}

int gfx_view_player(void)
{
    static int env = -2;    // -2 not read yet, -3 not set
    int p = mp_local_player();
    if (p >= 0) return p;
    if (env == -2) {
        const char *s = getenv("GBWII_VIEW_PLAYER");
        env = s ? atoi(s) - 1 : -3;
        if (s && (env < -1 || env > 1)) env = -1;
    }
    if (env != -3) return env;
    return settings.view_player >= 1 && settings.view_player <= 2 ? settings.view_player - 1 : -1;
}

// GBWII_VIEW_SIM=0 is a test switch: split views keep their stock aspect. All peers must use the same value.
int gfx_view_sim(void)
{
    static int env = -1;
    if (env < 0) { const char *e = getenv("GBWII_VIEW_SIM"); env = e ? atoi(e) != 0 : 1; }
    return env && gfx_view_player() >= 0;
}

// ---- picture shape: 16:9, 4:3, or the window shape with [graphics] aspect = window ----

static volatile int win_w, win_h;

static int ew = -1, eh;     // GBWII_GL_DUMP_WIN: the stand-in window of a headless run

static void dump_win(void)
{
    if (ew < 0) { const char *e = getenv("GBWII_GL_DUMP_WIN"); if (!e || sscanf(e, "%dx%d", &ew, &eh) != 2) ew = eh = 0; }
}

// 0 for a window that is not the picture's: the 640x480 window of scripted input in a headless run
int gfx_aspect_window(int w, int h)
{
    dump_win();
    if (ew > 0) return w == ew && h == eh;
    if (w > 0 && h > 0) { win_w = w; win_h = h; }
    return 1;
}

// The window shape when the picture fills it, else 0 (stock 16:9). An online session keeps 16:9 on all peers.
double gfx_aspect_fill(void)
{
    if (settings.aspect != ASPECT_WINDOW || !gw_widescreen || mp_local_player() >= 0) return 0;
    dump_win();
    int w = ew > 0 ? ew : win_w, h = ew > 0 ? eh : win_h;
    if (w <= 0 || h <= 0) return 0;
    double a = (double)w / h, n = 16.0 / 9.0;
    if (fabs(a - n) * 100 <= n) return 0;
    return a < 4.0 / 3.0 ? 4.0 / 3.0 : a > 4.0 ? 4.0 : a;
}

double gfx_aspect(void)
{
    double a = gfx_aspect_fill();
    return a > 0 ? a : gw_widescreen ? 16.0 / 9.0 : 4.0 / 3.0;
}

typedef struct { float b[4], m[4]; int skip; } comp;

static struct {
    int skip, cpu, aff, split, lk, ws, ncs, local_vp, planned, stock;
    float m[4], vp[4];
    float s, hl, hw;    // 2D x scale; the HUD area left edge and width
} P;

static float vx[MAXP], vy[MAXP], pb[MAXP][4];
static int par[MAXP], pc[MAXP];
static comp cs[MAXP];
static uint32_t stamp[GH * GW], gen;
static int owner[GH * GW];

// Elements seen in the last AGE drawn frames, grouped at each frame end; a draw maps each element by its group.
// Blinking text and pieces drawn before their neighbours then keep one mapping.
#define MAXF 4096
#define AGE 20
#define HASH 16384
static float fb[MAXF][4], pbox[MAXF][4];
static int nfb, fage[MAXF], fpar[MAXF], npbox, fhash[HASH];
static uint32_t fhgen[HASH], fhg = 1;
static uint32_t fstamp[GH * GW], fgen = 1;
static int16_t pgrid[GH * GW];
static int log_on = -1;
// GL: an element drawn at the same place, or with the same centre (a pulsing glow), in the last 30 frames keeps its
// mapping, so a group that changes as highlights come and go does not move it.
#define NSTICK 8192
#define STICK_AGE 30
static struct { int k[4]; uint32_t frame; float m[4]; } stick[NSTICK];
static uint32_t lay_frame = 2;
static int lay_menu, lay_menu_on = -1;
static uint32_t screen_copy[4], screen_copy_frame[4];

static int bars_seen;

// on: bit 0 a menu screen draws, bit 1 it wants black bars beside the 4:3 picture
void gfx_lay_menu(int on)
{
    lay_menu = on & 1;
    bars_seen |= (on & 3) == 3;
}

// At the XFB copy, before the present: black bars beside the 4:3 menu picture of this frame.
static uint8_t *q_efb;
static int q_gl;

// A 3-view split draws no fourth quarter, so it would keep an old picture. Cleared after the XFB copy,
// the pause and other full-screen screens of the next frame still draw over it.
static void clear_fourth_quarter(void)
{
    if (g32(VIEW_COUNT) != 3 || gfx_view_player() >= 0) return;
    if (q_gl) gl_fill_black(320, 240, 320, 240);
    for (int y = 240; q_efb && y < 480; y++)
        for (int x = 320; x < 640; x++) memset(q_efb + 4 * ((size_t)y * EFB_W + x), 0, 3);
}

void gfx_lay_bars(uint8_t *soft_efb, int gl)
{
    q_efb = soft_efb, q_gl = gl;
    if (!bars_seen || !gw_widescreen || !gfx_ws_hud() || !lay_menu_on) return;
    double s = 4.0 / 3.0 / gfx_aspect();
    int x0 = (int)floor(FW * (1 - s) / 2), x1 = (int)ceil(FW * (1 + s) / 2);
    if (x0 <= 0) return;
    if (gl) { gl_fill_black(0, 0, x0, EFB_H); gl_fill_black(x1, 0, EFB_W - x1, EFB_H); }
    for (int y = 0; soft_efb && y < EFB_H; y++)
        for (int x = 0; x < EFB_W; x++)
            if (x < x0 || x >= x1) memset(soft_efb + 4 * ((size_t)y * EFB_W + x), 0, 3);
}

// Photo mode drops the 2D draws of the full viewport, except those that read a recent EFB copy or cover the screen.
static uint32_t efb_copy[16], efb_copy_frame[16];

// Map 0 only: the other maps keep the address of an earlier draw.
static int reads_efb_copy(const gx_state *st)
{
    uint32_t t = st->bp[0x94] << 5 & 0x1FFFFFFFu;
    for (int i = 0; t && i < 16; i++)
        if (efb_copy[i] == t && efb_copy_frame[i] + 2 >= lay_frame) return 1;
    return 0;
}

// The post effects draw into small viewports (256x256 and 272x272 work areas). The HUD uses the whole screen.
static int full_viewport(const gx_state *st)
{
    float wd, ht;
    memcpy(&wd, &st->xf_reg[0x1A], 4);
    memcpy(&ht, &st->xf_reg[0x1B], 4);
    return 2 * fabsf(wd) >= 600 && 2 * fabsf(ht) >= 440;
}

// A quad over the whole screen is a screen effect (tone, fade), not HUD.
static void xform_pos(const gx_state *st, const gx_vertex *v, float *sx, float *sy);
static int full_screen_quad(const gx_state *st, const gx_draw *d)
{
    float b[4] = {1e30f, 1e30f, -1e30f, -1e30f}, x, y;
    for (uint32_t i = 0; i < d->nverts && i < MAXP; i++) {
        xform_pos(st, &d->v[i], &x, &y);
        b[0] = fminf(b[0], x); b[1] = fminf(b[1], y); b[2] = fmaxf(b[2], x); b[3] = fmaxf(b[3], y);
    }
    return b[0] <= 0.5f && b[1] <= 0.5f && b[2] >= FW - 0.5f && b[3] >= 479.5f;
}

void gfx_lay_copy(uint32_t dst, int w, int h)
{
    static int next;
    efb_copy[next] = dst & 0x1FFFFFFFu;
    efb_copy_frame[next++ & 15] = lay_frame;
    next &= 15;
    if (w < (int)FW || h < 480) return;
    int k = 0;
    for (int i = 1; i < 4; i++)
        if (screen_copy[i] == dst || (screen_copy[k] != dst && screen_copy_frame[i] < screen_copy_frame[k])) k = i;
    screen_copy[k] = dst;
    screen_copy_frame[k] = lay_frame;
}

static void map_rect(const float m[4], drawst *ds);
static int joins(const float *a, const float *b);

static int find(int *p, int i)
{
    while (p[i] != i) i = p[i] = p[p[i]];
    return i;
}

static void cells(const float b[4], int dx, int dy, int r[4])
{
    r[0] = (int)floorf((b[0] - dx) / CELL); r[1] = (int)floorf((b[1] - dy) / CELL);
    r[2] = (int)floorf((b[2] + dx) / CELL); r[3] = (int)floorf((b[3] + dy) / CELL);
    if (r[0] < 0) r[0] = 0;
    if (r[1] < 0) r[1] = 0;
    if (r[2] > GW - 1) r[2] = GW - 1;
    if (r[3] > GH - 1) r[3] = GH - 1;
}

static int cell_at(float x, float y)
{
    int cx = (int)floorf(x / CELL), cy = (int)floorf(y / CELL);
    return cx < 0 || cy < 0 || cx >= GW || cy >= GH ? -1 : cy * GW + cx;
}

// The cell of a triangle: its centroid, kept on the grid, since a panel that slides off the edge has centroids outside it.
static int tri_cell(const sv *a, const sv *b, const sv *c)
{
    float x = (a->sx + b->sx + c->sx) / 3, y = (a->sy + b->sy + c->sy) / 3;
    x = x < 0 ? 0 : x > EFB_W - 1 ? EFB_W - 1 : x;
    y = y < 0 ? 0 : y > EFB_H - 1 ? EFB_H - 1 : y;
    return cell_at(x, y);
}

static int near(float a, float b) { return fabsf(a - b) < 1.5f; }

static int is_half(int k) { return near(P.vp[0], 0) && near(P.vp[2], FW) && near(P.vp[1], 240.0f * k) && near(P.vp[3], 240); }
// Quarter k of a 3- or 4-view split: 0 top left, 1 top right, 2 bottom left, 3 bottom right.
static int is_quarter(int k) { return near(P.vp[0], FW / 2 * (k & 1)) && near(P.vp[1], 240.0f * (k >> 1)) && near(P.vp[2], FW / 2) && near(P.vp[3], 240); }

// Proportional anchors: the margins on both sides of the group keep their ratio, the size keeps its shape.
static void map_elem(const float G[4], comp *c)
{
    float x0 = G[0] < 0 ? 0 : G[0], x1 = G[2] > FW ? FW : G[2], w = x1 - x0, h = G[3] - G[1];
    c->m[0] = 1; c->m[1] = 0; c->m[2] = 1; c->m[3] = 0;
    c->skip = 0;
    if (P.split) {
        float top = 240.0f * P.lk, ot = 240.0f * (1 - P.lk);
        int in = P.local_vp;
        if (!in) {
            if (G[1] >= ot - 2 && G[3] <= ot + 242) { c->skip = 1; return; }
            in = G[1] >= top - 2 && G[3] <= top + 242;
        }
        if (in) {
            // a full-view effect of the half stretches with the 3D
            if ((h >= 216 && w >= 576) || h >= 238) { c->m[2] = 2; c->m[3] = -2 * top; return; }
            // near an edge the HUD keeps its single-player offset; in between it follows the 3D (reticle, markers)
            float t = G[1] - top, b = top + 240 - G[3];
            if (t <= EDGE) c->m[3] = -top;
            else if (b <= EDGE) c->m[3] = -top + 240;
            else c->m[3] = -top + (t + h / 2);
        }
    }
    if (P.ws && w < WIDE && P.stock) {
        c->m[0] = 0.75f;
        c->m[1] = 0.25f * x0 * FW / (FW - w);
    } else if (P.ws && w < WIDE) {
        // the same rule in the HUD area: the group keeps the ratio of its margins
        float nx0 = P.hl + x0 / (FW - w) * (P.hw - P.s * w);
        c->m[0] = P.s;
        c->m[1] = nx0 - P.s * x0;
    }
}

static void xform_pos(const gx_state *st, const gx_vertex *v, float *sx, float *sy)
{
    float f[8], pr[4], wd, ht, xo, yo;
    memcpy(f, &st->xf_mem[(unsigned)v->pnmtx * 4], sizeof f);
    float e0 = f[0] * v->pos[0] + f[1] * v->pos[1] + f[2] * v->pos[2] + f[3];
    float e1 = f[4] * v->pos[0] + f[5] * v->pos[1] + f[6] * v->pos[2] + f[7];
    memcpy(pr, &st->xf_reg[0x20], sizeof pr);
    memcpy(&wd, &st->xf_reg[0x1A], 4); memcpy(&ht, &st->xf_reg[0x1B], 4);
    memcpy(&xo, &st->xf_reg[0x1D], 4); memcpy(&yo, &st->xf_reg[0x1E], 4);
    *sx = xo - VP_OFS + wd * (pr[0] * e0 + pr[1]);
    *sy = yo - VP_OFS + ht * (pr[2] * e1 + pr[3]);
}

static uint32_t box_hash(const float b[4], int k[4])
{
    for (int i = 0; i < 4; i++) k[i] = (int)lroundf(b[i]);
    return ((uint32_t)k[0] * 73856093u ^ (uint32_t)k[1] * 19349663u ^ (uint32_t)k[2] * 83492791u ^ (uint32_t)k[3] * 2654435761u) % HASH;
}

static void remember(const float b[4])
{
    int k[4], e[4];
    uint32_t h = box_hash(b, k);
    for (int n = 0; n < HASH && fhgen[h] == fhg; n++, h = (h + 1) % HASH) {
        box_hash(fb[fhash[h]], e);
        if (!memcmp(e, k, sizeof k)) { fage[fhash[h]] = 0; return; }
    }
    if (nfb >= MAXF) return;
    fhgen[h] = fhg;
    fhash[h] = nfb;
    fage[nfb] = 0;
    memcpy(fb[nfb++], b, sizeof fb[0]);
}

static void plan_2d(const gx_state *st, const gx_draw *d)
{
    int k = d->kind == GX_KIND_TRI ? 3 : d->kind == GX_KIND_LINE ? 2 : 1;
    int np = (int)(d->nidx / (uint32_t)k);
    if (d->nverts > MAXP || np > MAXP || np <= 0) return;
    for (uint32_t i = 0; i < d->nverts; i++) xform_pos(st, &d->v[i], &vx[i], &vy[i]);
    if (++gen == 0) { memset(stamp, 0, sizeof stamp); gen = 1; }
    for (int p = 0; p < np; p++) {
        float *b = pb[p];
        b[0] = b[1] = 1e30f; b[2] = b[3] = -1e30f;
        par[p] = p;
        int bad = 0;
        for (int j = 0; j < k; j++) {
            uint32_t vi = d->idx[p * k + j];
            if (d->v[vi].flags & GX_VF_SKIP) bad = 1;
            if (vx[vi] < b[0]) b[0] = vx[vi];
            if (vx[vi] > b[2]) b[2] = vx[vi];
            if (vy[vi] < b[1]) b[1] = vy[vi];
            if (vy[vi] > b[3]) b[3] = vy[vi];
        }
        if (bad) { par[p] = -1; continue; }
        int r[4];
        cells(b, DX, DY, r);
        for (int cy = r[1]; cy <= r[3]; cy++)
            for (int cx = r[0]; cx <= r[2]; cx++) {
                int c = cy * GW + cx;
                if (stamp[c] != gen) { stamp[c] = gen; owner[c] = p; continue; }
                int a = find(par, owner[c]), bb = find(par, p);
                if (a != bb) par[a] = bb;
            }
    }
    P.ncs = 0;
    for (int p = 0; p < np; p++) {
        if (par[p] < 0) continue;
        int r = find(par, p);
        if (r == p) {
            pc[p] = P.ncs;
            comp *c = &cs[P.ncs++];
            memcpy(c->b, pb[p], sizeof c->b);
        }
    }
    for (int p = 0; p < np; p++) {
        if (par[p] < 0) continue;
        comp *c = &cs[pc[find(par, p)]];
        if (pb[p][0] < c->b[0]) c->b[0] = pb[p][0];
        if (pb[p][1] < c->b[1]) c->b[1] = pb[p][1];
        if (pb[p][2] > c->b[2]) c->b[2] = pb[p][2];
        if (pb[p][3] > c->b[3]) c->b[3] = pb[p][3];
    }
    int changed = 0;
    for (int i = 0; i < P.ncs; i++) {
        comp *c = &cs[i];
        float G[4];
        memcpy(G, c->b, sizeof G);
        int pc_ = cell_at((c->b[0] + c->b[2]) / 2, (c->b[1] + c->b[3]) / 2);
        int g = pc_ >= 0 ? pgrid[pc_] : -1;
        if (g >= 0 && g < npbox) {
            if (pbox[g][0] < G[0]) G[0] = pbox[g][0];
            if (pbox[g][1] < G[1]) G[1] = pbox[g][1];
            if (pbox[g][2] > G[2]) G[2] = pbox[g][2];
            if (pbox[g][3] > G[3]) G[3] = pbox[g][3];
        } else if (G[3] - G[1] >= 240 && (fabsf(G[0] - FW / 2) < 2 || fabsf(G[2] - FW / 2) < 2)) {
            // the first frame of a screen drawn as two mirrored halves: take the half for the whole
            float x0 = fminf(G[0], FW - G[2]), x1 = fmaxf(G[2], FW - G[0]);
            G[0] = x0;
            G[2] = x1;
        }
        map_elem(G, c);
        changed |= c->skip || c->m[0] != 1 || c->m[1] != 0 || c->m[2] != 1 || c->m[3] != 0;
        // screen-wide pieces would join every element of the frame into one group
        if (c->b[2] - c->b[0] < WIDE) remember(c->b);
    }
    P.cpu = changed;
    if (log_on && gfx_frame_dumped())
        for (int i = 0; i < P.ncs; i++)
            printf("lay: draw %llu vp %g %g %g %g comp %d box %.0f %.0f %.0f %.0f map %.3f %.1f %.3f %.1f blend %u tex %08x%s\n",
                   (unsigned long long)gfx_draws, P.vp[0], P.vp[1], P.vp[2], P.vp[3], i, cs[i].b[0], cs[i].b[1], cs[i].b[2],
                   cs[i].b[3], cs[i].m[0], cs[i].m[1], cs[i].m[2], cs[i].m[3], st->bp[0x41] & 1, st->bp[0x94] << 5,
                   cs[i].skip ? " skip" : "");
    if (log_on > 0 && gfx_frame_dumped()) {
        float pr[4], mv[12];
        memcpy(pr, &st->xf_reg[0x20], sizeof pr);
        memcpy(mv, &st->xf_mem[(unsigned)d->v[0].pnmtx * 4], sizeof mv);
        printf("lay: state %llu z %x proj %g %g %g %g mv %g %g %g %g | %g %g %g %g pn %u gen %08x\n", (unsigned long long)gfx_draws,
               st->bp[0x40] & 0xF, pr[0], pr[1], pr[2], pr[3], mv[0], mv[1], mv[2], mv[3], mv[4], mv[5], mv[6], mv[7], d->v[0].pnmtx,
               st->bp[0x00]);
    }
}

// A menu screen is one 4:3 picture: all its 2D takes one centred pillarbox mapping, as on a 4:3 TV.
// A copy of the whole screen drawn back over it (post effects, the blurred world behind the pause) stays as it is.
static void menu_draw(const gx_state *st, const gx_draw *d)
{
    float b[4] = {1e30f, 1e30f, -1e30f, -1e30f}, x, y;
    for (uint32_t i = 0; i < d->nverts && i < MAXP; i++) {
        xform_pos(st, &d->v[i], &x, &y);
        b[0] = fminf(b[0], x); b[1] = fminf(b[1], y); b[2] = fmaxf(b[2], x); b[3] = fmaxf(b[3], y);
    }
    int back = 0;
    uint32_t tex = st->bp[0x94] << 5 & 0x1FFFFFFFu;
    if (b[0] <= 0.5f && b[1] <= 0.5f && b[2] >= FW - 0.5f && b[3] >= 479.5f)
        for (int i = 0; i < 4; i++) back |= screen_copy[i] == tex && screen_copy_frame[i] + 2 >= lay_frame;
    P.aff = !back;
    P.m[0] = P.s; P.m[1] = P.stock ? 80 : FW * (1 - P.s) / 2; P.m[2] = 1; P.m[3] = 0;
    if (log_on && gfx_frame_dumped()) {
        printf("lay: menu draw %llu vp %g %g %g %g box %.0f %.0f %.0f %.0f tex %08x%s\n", (unsigned long long)gfx_draws,
               P.vp[0], P.vp[1], P.vp[2], P.vp[3], b[0], b[1], b[2], b[3], tex, back ? " screen copy" : "");
    }
}

void gfx_lay_begin(const gx_state *st, const gx_draw *d)
{
    P.skip = P.cpu = P.aff = P.ncs = P.planned = 0;
    if (photo_hide_2d() && (st->xf_reg[0x26] & 1) && full_viewport(st) && !reads_efb_copy(st) && !full_screen_quad(st, d)) { P.skip = 1; return; }
    P.ws = gw_widescreen && gfx_ws_hud();
    P.lk = gfx_view_player();
    P.split = P.lk >= 0 && P.lk < 2 && g32(VIEW_COUNT) == 2;
    int quad = P.lk >= 0 && P.lk < 4 && (g32(VIEW_COUNT) == 3 || g32(VIEW_COUNT) == 4);
    if (!P.ws && !P.split && !quad) return;
    double fa = P.ws ? gfx_aspect_fill() : 0;
    P.stock = fa <= 0;
    P.s = P.stock ? 0.75f : (float)(4.0 / 3.0 / fa);
    P.hl = 0;
    P.hw = FW;
    if (fa > 16.0 / 9.0 && settings.hud_area == HUD_AREA_16_9) {
        P.hw = (float)(FW * 16.0 / 9.0 / fa);
        P.hl = (FW - P.hw) / 2;
    }
    if (log_on < 0) log_on = getenv("GBWII_LAY_LOG") != 0;
    float wd, ht, xo, yo;
    memcpy(&wd, &st->xf_reg[0x1A], 4); memcpy(&ht, &st->xf_reg[0x1B], 4);
    memcpy(&xo, &st->xf_reg[0x1D], 4); memcpy(&yo, &st->xf_reg[0x1E], 4);
    P.vp[0] = xo - VP_OFS - fabsf(wd); P.vp[1] = yo - VP_OFS - fabsf(ht);
    P.vp[2] = 2 * fabsf(wd); P.vp[3] = 2 * fabsf(ht);
    int ortho = st->xf_reg[0x26] & 1;
    // the own quarter fills the frame, 3D and HUD alike; the other quarters are not drawn
    if (quad) {
        for (int k = 0; k < 4; k++) if (k != P.lk && is_quarter(k)) { P.skip = 1; return; }
        if (is_quarter(P.lk)) { P.aff = 1; P.m[0] = 2; P.m[1] = -(float)FW * (P.lk & 1); P.m[2] = 2; P.m[3] = -480.0f * (P.lk >> 1); return; }
    }
    if (P.split && is_half(1 - P.lk)) { P.skip = 1; return; }
    P.local_vp = P.split && is_half(P.lk);
    if (!ortho && log_on > 0 && gfx_frame_dumped()) printf("lay: draw %llu 3D\n", (unsigned long long)gfx_draws);
    if (!ortho) {
        if (P.local_vp) {
            P.aff = 1;
            P.m[0] = 1; P.m[1] = 0; P.m[2] = 2; P.m[3] = -480.0f * P.lk;
        }
        return;
    }
    int full = near(P.vp[0], 0) && near(P.vp[1], 0) && near(P.vp[2], FW) && near(P.vp[3], 480);
    if (lay_menu_on < 0) { const char *e = getenv("GBWII_LAY_MENU"); lay_menu_on = !e || atoi(e) != 0; }
    // The screen of the pause device has a viewport of its own, of the full width. Render-to-texture passes are narrower.
    if (P.ws && !P.split && lay_menu && lay_menu_on && near(P.vp[0], 0) && near(P.vp[2], FW)) {
        menu_draw(st, d);
        return;
    }
    if (full || P.local_vp) {
        plan_2d(st, d);
        P.planned = !P.split && P.ncs > 0;
    }
}

// ---- mapping by the groups of the current frame (GL): the renderer holds the 2D draws back until a barrier ----

int gfx_lay_planned(void) { return P.planned; }
int gfx_lay_ncomp(void) { return P.ncs; }
void gfx_lay_comp_box(int i, float b[4]) { memcpy(b, cs[i].b, sizeof cs[i].b); }

int gfx_lay_comp_of(const sv *a, const sv *b, const sv *c)
{
    int cl = tri_cell(a, b, c);
    if (cl < 0 || stamp[cl] != gen) return -1;
    return pc[find(par, owner[cl])];
}

// 1 when the scissor is smaller than the viewport: it then follows the first element
int gfx_lay_scissor_small(const drawst *ds)
{
    int vx0 = (int)lroundf(P.vp[0]), vy0 = (int)lroundf(P.vp[1]);
    int vx1 = vx0 + (int)lroundf(P.vp[2]) - 1, vy1 = vy0 + (int)lroundf(P.vp[3]) - 1;
    return !(ds->sx0 <= vx0 && ds->sy0 <= vy0 && ds->sx1 >= vx1 && ds->sy1 >= vy1);
}

void gfx_lay_map_sc(const float m[4], int sc[4])
{
    drawst ds;
    ds.sx0 = sc[0]; ds.sy0 = sc[1]; ds.sx1 = sc[2]; ds.sy1 = sc[3];
    map_rect(m, &ds);
    sc[0] = ds.sx0; sc[1] = ds.sy0; sc[2] = ds.sx1; sc[3] = ds.sy1;
}

static int stick_find(const float b[4], int insert, int centre)
{
    int k[4], fr = -1;
    float c[4] = {(b[0] + b[2]) / 2, (b[1] + b[3]) / 2, -1e6f, -1e6f};
    uint32_t h0 = box_hash(centre ? c : b, k) % NSTICK, h = h0;
    for (int t = 0; t < 16; t++, h = (h + 1) % NSTICK) {
        if (!memcmp(stick[h].k, k, sizeof k)) return (int)h;
        if (fr < 0 && stick[h].frame + STICK_AGE < lay_frame) fr = (int)h;
    }
    if (!insert || fr < 0) return -1;
    memcpy(stick[fr].k, k, sizeof k);
    stick[fr].frame = 0;
    return fr;
}

// The kept mapping of a box, by its place first, then by its centre; 0 when there is none.
static const float *stick_get(const float b[4])
{
    for (int c = 0; c < 2; c++) {
        int i = stick_find(b, 0, c);
        if (i >= 0 && stick[i].frame + STICK_AGE >= lay_frame) return stick[i].m;
    }
    return 0;
}

static uint32_t rstamp[GH * GW], rgen;
static float rbest[MAXF][5];
static int rlist[MAXF], rpar[MAXF], rord[MAXF], rinv[MAXF];
static float rgrp[MAXF][4];

static int by_rx0(const void *a, const void *b)
{
    float x = fb[rlist[*(const int *)a]][0], y = fb[rlist[*(const int *)b]][0];
    return x < y ? -1 : x > y;
}

// Mapping of each box by its group among the boxes of this frame so far and the old boxes that nothing covers.
void gfx_lay_regroup(int n, const float (*box)[4], float (*m)[4])
{
    int r[4], nl = 0;
    if (++rgen == 0) { memset(rstamp, 0, sizeof rstamp); rgen = 1; }
    for (int i = 0; i < nfb; i++) {
        if (fage[i]) continue;
        cells(fb[i], 0, 0, r);
        for (int cy = r[1]; cy <= r[3]; cy++)
            for (int cx = r[0]; cx <= r[2]; cx++) rstamp[cy * GW + cx] = rgen;
    }
    for (int i = 0; i < nfb; i++) {
        int keep = !fage[i];
        if (!keep && fage[i] < AGE) {
            keep = 1;
            cells(fb[i], 0, 0, r);
            for (int cy = r[1]; cy <= r[3] && keep; cy++)
                for (int cx = r[0]; cx <= r[2]; cx++)
                    if (rstamp[cy * GW + cx] == rgen) { keep = 0; break; }
        }
        rinv[i] = keep ? nl : -1;
        if (keep) rlist[nl++] = i;
    }
    for (int i = 0; i < nl; i++) { rpar[i] = i; rord[i] = i; }
    qsort(rord, (size_t)nl, sizeof *rord, by_rx0);
    for (int a = 0; a < nl; a++)
        for (int b = a + 1; b < nl && fb[rlist[rord[b]]][0] <= fb[rlist[rord[a]]][2] + 2 * DX; b++)
            if (joins(fb[rlist[rord[a]]], fb[rlist[rord[b]]])) {
                int x = find(rpar, rord[a]), y = find(rpar, rord[b]);
                if (x != y) rpar[x] = y;
            }
    for (int i = 0; i < nl; i++) { rgrp[i][0] = rgrp[i][1] = 1e30f; rgrp[i][2] = rgrp[i][3] = -1e30f; rbest[i][4] = -1; }
    // per group, the mapping of its largest member that kept its place
    for (int i = 0; i < nl; i++) {
        const float *f = fb[rlist[i]], *sm = stick_get(f);
        float a = (f[2] - f[0]) * (f[3] - f[1]), *bb = rbest[find(rpar, i)];
        if (sm && a > bb[4]) { memcpy(bb, sm, 4 * sizeof(float)); bb[4] = a; }
    }
    for (int i = 0; i < nl; i++) {
        float *g = rgrp[find(rpar, i)], *f = fb[rlist[i]];
        if (f[0] < g[0]) g[0] = f[0];
        if (f[1] < g[1]) g[1] = f[1];
        if (f[2] > g[2]) g[2] = f[2];
        if (f[3] > g[3]) g[3] = f[3];
    }
    for (int i = 0; i < n; i++) {
        float G[4];
        memcpy(G, box[i], sizeof G);
        int k[4], e[4], g = -1;
        uint32_t h = box_hash(box[i], k);
        for (int t = 0; t < HASH && fhgen[h] == fhg; t++, h = (h + 1) % HASH) {
            box_hash(fb[fhash[h]], e);
            if (!memcmp(e, k, sizeof k)) { g = fhash[h]; break; }
        }
        int li = g >= 0 && g < nfb ? rinv[g] : -1;
        if (li >= 0) {
            float *u = rgrp[find(rpar, li)];
            if (u[0] < G[0]) G[0] = u[0];
            if (u[1] < G[1]) G[1] = u[1];
            if (u[2] > G[2]) G[2] = u[2];
            if (u[3] > G[3]) G[3] = u[3];
        }
        if (G[3] - G[1] >= 240 && (fabsf(G[0] - FW / 2) < 2 || fabsf(G[2] - FW / 2) < 2)) {
            float x0 = fminf(G[0], FW - G[2]), x1 = fmaxf(G[2], FW - G[0]);
            G[0] = x0;
            G[2] = x1;
        }
        comp c;
        map_elem(G, &c);
        const float *sm = stick_get(box[i]);
        if (!sm && li >= 0 && rbest[find(rpar, li)][4] >= 0) sm = rbest[find(rpar, li)];
        if (sm && box[i][2] - box[i][0] < WIDE) memcpy(c.m, sm, sizeof c.m);
        memcpy(m[i], c.m, sizeof c.m);
        // an unscaled mapping comes from a screen-wide group; such a group can be transient, so it is not kept
        for (int k = 0; k < 2 && c.m[0] != 1.0f; k++) {
            int si = stick_find(box[i], 1, k);
            if (si >= 0) { memcpy(stick[si].m, c.m, sizeof c.m); stick[si].frame = lay_frame; }
        }
        if (log_on > 0 && gfx_frame_dumped())
            printf("lay: regroup %d/%d box %.0f %.0f %.0f %.0f group %.0f %.0f %.0f %.0f map %.3f %.1f (%d listed)\n", i, n, box[i][0],
                   box[i][1], box[i][2], box[i][3], G[0], G[1], G[2], G[3], c.m[0], c.m[1], nl);
    }
}

int gfx_lay_skip(void) { return P.skip; }
int gfx_lay_cpu(void) { return P.cpu; }

int gfx_lay_affine(float m[4])
{
    if (!P.aff) return 0;
    memcpy(m, P.m, sizeof P.m);
    return 1;
}

static void map_rect(const float m[4], drawst *ds)
{
    float x0 = m[0] * ds->sx0 + m[1], x1 = m[0] * (ds->sx1 + 1) + m[1] - 1;
    float y0 = m[2] * ds->sy0 + m[3], y1 = m[2] * (ds->sy1 + 1) + m[3] - 1;
    ds->sx0 = (int)floorf(x0); ds->sx1 = (int)ceilf(x1);
    ds->sy0 = (int)floorf(y0); ds->sy1 = (int)ceilf(y1);
    if (ds->sx0 < 0) ds->sx0 = 0;
    if (ds->sy0 < 0) ds->sy0 = 0;
    if (ds->sx1 > EFB_W - 1) ds->sx1 = EFB_W - 1;
    if (ds->sy1 > EFB_H - 1) ds->sy1 = EFB_H - 1;
}

void gfx_lay_scissor(drawst *ds)
{
    if (P.aff) { map_rect(P.m, ds); return; }
    if (!P.cpu) return;
    // a scissor that holds the viewport holds every mapped element; a smaller one follows the first element
    int vx0 = (int)lroundf(P.vp[0]), vy0 = (int)lroundf(P.vp[1]);
    int vx1 = vx0 + (int)lroundf(P.vp[2]) - 1, vy1 = vy0 + (int)lroundf(P.vp[3]) - 1;
    if (ds->sx0 <= vx0 && ds->sy0 <= vy0 && ds->sx1 >= vx1 && ds->sy1 >= vy1) {
        if (P.local_vp) { ds->sx0 = 0; ds->sy0 = 0; ds->sx1 = (int)FW - 1; ds->sy1 = 479; }
        return;
    }
    for (int i = 0; i < P.ncs; i++)
        if (!cs[i].skip) { map_rect(cs[i].m, ds); return; }
}

static gfx_tri_fn w_tri;
static void *w_u;

static void lay_tri(void *u, const sv *a, const sv *b, const sv *c)
{
    (void)u;
    sv q[3] = {*a, *b, *c};
    const float *m = P.m;
    if (!P.aff) {
        int cl = tri_cell(a, b, c);
        if (cl < 0 || stamp[cl] != gen) { w_tri(w_u, a, b, c); return; }
        const comp *e = &cs[pc[find(par, owner[cl])]];
        if (e->skip) return;
        m = e->m;
    }
    for (int i = 0; i < 3; i++) {
        q[i].sx = m[0] * q[i].sx + m[1];
        q[i].sy = m[2] * q[i].sy + m[3];
    }
    w_tri(w_u, &q[0], &q[1], &q[2]);
}

void gfx_lay_geom(const gx_state *st, const gx_draw *d, gfx_tri_fn tri, void *u)
{
    if (!P.aff && !P.cpu) { gfx_geom(st, d, tri, u); return; }
    w_tri = tri;
    w_u = u;
    gfx_geom(st, d, lay_tri, 0);
}

// A box not seen this frame stays while nothing seen this frame covers its place: blinking text stays,
// the trail of a sliding panel goes.
static int covered(const float b[4])
{
    int r[4];
    cells(b, 0, 0, r);
    for (int cy = r[1]; cy <= r[3]; cy++)
        for (int cx = r[0]; cx <= r[2]; cx++)
            if (fstamp[cy * GW + cx] == fgen) return 1;
    return 0;
}

static int ford[MAXF];

static int by_x0(const void *a, const void *b)
{
    float x = fb[*(const int *)a][0], y = fb[*(const int *)b][0];
    return x < y ? -1 : x > y;
}

// Two boxes are one element when they overlap, sit side by side on one line, or stack as lines of one block.
static int joins(const float *a, const float *b)
{
    float ox = fminf(a[2], b[2]) - fmaxf(a[0], b[0]), oy = fminf(a[3], b[3]) - fmaxf(a[1], b[1]);
    float mw = fminf(a[2] - a[0], b[2] - b[0]), mh = fminf(a[3] - a[1], b[3] - b[1]);
    if (ox > 0 && oy > 0) return 1;
    if (ox > -2 * DX && oy >= 0.5f * mh) return 1;
    return oy > -2 * DY && ox >= 0.5f * mw;
}

void gfx_lay_frame_end(void)
{
    int n = 0, r[4];
    clear_fourth_quarter();
    lay_frame++;
    lay_menu = 0;
    bars_seen = 0;
    if (++fgen == 0) { memset(fstamp, 0, sizeof fstamp); fgen = 1; }
    for (int i = 0; i < nfb; i++) {
        if (fage[i]) continue;
        cells(fb[i], 0, 0, r);
        for (int cy = r[1]; cy <= r[3]; cy++)
            for (int cx = r[0]; cx <= r[2]; cx++) fstamp[cy * GW + cx] = fgen;
    }
    for (int i = 0; i < nfb; i++)
        if (!fage[i] || (fage[i] < AGE && !covered(fb[i]))) { memcpy(fb[n], fb[i], sizeof fb[0]); fage[n++] = fage[i] + 1; }
    nfb = n;
    // the hash holds the boxes of this frame; refill it for the next one
    if (++fhg == 0) { memset(fhgen, 0, sizeof fhgen); fhg = 1; }
    for (int i = 0; i < n; i++) {
        int k[4];
        uint32_t h = box_hash(fb[i], k);
        while (fhgen[h] == fhg) h = (h + 1) % HASH;
        fhgen[h] = fhg;
        fhash[h] = i;
    }
    for (int i = 0; i < n; i++) { fpar[i] = i; ford[i] = i; }
    qsort(ford, (size_t)n, sizeof *ford, by_x0);
    for (int a = 0; a < n; a++)
        for (int b = a + 1; b < n && fb[ford[b]][0] <= fb[ford[a]][2] + 2 * DX; b++)
            if (joins(fb[ford[a]], fb[ford[b]])) {
                int x = find(fpar, ford[a]), y = find(fpar, ford[b]);
                if (x != y) fpar[x] = y;
            }
    static int gid[MAXF];
    npbox = 0;
    for (int i = 0; i < n; i++)
        if (find(fpar, i) == i && npbox < 32767) {
            gid[i] = npbox;
            memcpy(pbox[npbox++], fb[i], sizeof fb[i]);
        } else gid[i] = -1;
    for (int i = 0; i < n; i++) {
        float *g = pbox[gid[find(fpar, i)]];
        if (fb[i][0] < g[0]) g[0] = fb[i][0];
        if (fb[i][1] < g[1]) g[1] = fb[i][1];
        if (fb[i][2] > g[2]) g[2] = fb[i][2];
        if (fb[i][3] > g[3]) g[3] = fb[i][3];
    }
    if (++fgen == 0) { memset(fstamp, 0, sizeof fstamp); fgen = 1; }
    for (int i = 0; i < n; i++) {
        int r[4], g = gid[find(fpar, i)];
        cells(fb[i], 0, 0, r);
        for (int cy = r[1]; cy <= r[3]; cy++)
            for (int cx = r[0]; cx <= r[2]; cx++) { fstamp[cy * GW + cx] = fgen; pgrid[cy * GW + cx] = (int16_t)g; }
    }
    for (int c = 0; c < GH * GW; c++)
        if (fstamp[c] != fgen) pgrid[c] = -1;
    if (log_on > 0 && gfx_frame_dumped()) {
        char lv[48] = "";
        uint32_t game = g32(0x80768638u), mgr = game ? g32(game + 0x224) : 0, p = mgr ? g32(mgr + 0x44) : 0;
        for (int i = 0; (p >> 28) >= 8 && i < 47; i++) { uint8_t c = gmem[(p + i) & 0x1FFFFFFFu]; if (c < 32 || c > 126) break; lv[i] = (char)c; lv[i + 1] = 0; }
        printf("lay: frame end, %d boxes, %d groups, level \"%s\"\n", n, npbox, lv);
    }
    if (log_on > 0 && gfx_frame_dumped())
        for (int g = 0; g < npbox; g++) printf("lay: group %d box %.0f %.0f %.0f %.0f\n", g, pbox[g][0], pbox[g][1], pbox[g][2], pbox[g][3]);
}
