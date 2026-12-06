// gfx_interp.c: frame interpolation: records each guest frame's GL commands, matches draws, blends their matrices
// SPDX-License-Identifier: GPL-3.0-or-later
// The method and its limits are in GFX_V2.md, section "Frame interpolation".
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx.h"
#include "gfx_interp.h"
#include "mp_det.h"
#include "settings.h"

#define MAX_BYTES ((size_t)96 << 20)
#define NO_X 0xFFFFFFFFu
#define ROWS (GI_XM_ROWS + GI_XR_ROWS + 1)

typedef struct { uint32_t type, hoff, hlen, doff, dlen; int draw; } ent;
typedef struct { uint64_t key; uint32_t xoff; int raw, pn, match, blend; } drw;
typedef struct {
    uint8_t *buf;
    size_t n, cap;
    ent *e;
    int ne, ecap;
    drw *d;
    int nd, dcap;
    uint32_t last_x;
    int valid;
    uint64_t t_end;
} frame;

static frame fr[3];
static frame *rec = &fr[0], *cur = &fr[1], *prv = &fr[2];
static int ready, cut;
static uint64_t next_due, last_end, period_set;
static double dur_ns = 1e9 / 30;

// counters for the interp: line
static volatile uint64_t n_rep, n_forced, rep_cpu, rep_gpu, n_gpu, n_frames, n_draws, n_match, n_blend, n_cuts;

int gi_wanted(void)
{
    static int env = -2;
    if (env == -2) { const char *e = getenv("GBWII_INTERP"); env = e ? atoi(e) != 0 : -1; }
    return env >= 0 ? env : settings.interpolation != 0;
}

// Deterministic mode (and so netplay) keeps the cap that every peer has: only the display side changes.
int gi_guest_cap(int cap) { return gi_wanted() && !mp_det && gfx_backend != GFX_SOFT ? 30 : cap; }

static void clear(frame *f)
{
    f->n = 0;
    f->ne = f->nd = 0;
    f->last_x = NO_X;
    f->valid = 1;
}

void gi_reset(void)
{
    for (int i = 0; i < 3; i++) clear(&fr[i]);
    cur->valid = prv->valid = 0;
    ready = 0;
}

static void *grow(void *p, int need, int *cap, size_t el)
{
    if (need <= *cap) return p;
    int c = *cap ? *cap * 2 : 1024;
    while (c < need) c *= 2;
    void *q = realloc(p, (size_t)c * el);
    if (q) *cap = c;
    return q;
}

static uint32_t put(frame *f, const void *p, size_t n)
{
    size_t off = (f->n + 15) & ~(size_t)15;
    if (off + n > MAX_BYTES) { f->valid = 0; return 0; }
    if (off + n > f->cap) {
        size_t c = f->cap ? f->cap : (size_t)4 << 20;
        while (c < off + n) c *= 2;
        uint8_t *b = realloc(f->buf, c);
        if (!b) { f->valid = 0; return 0; }
        f->buf = b;
        f->cap = c;
    }
    if (n) memcpy(f->buf + off, p, n);
    f->n = off + n;
    return (uint32_t)off;
}

void gi_record(uint32_t type, const void *hdr, size_t hlen, const void *data, size_t dlen, const gi_drawinfo *di)
{
    frame *f = rec;
    if (!f->valid) return;
    ent *e = grow(f->e, f->ne + 1, &f->ecap, sizeof *f->e);
    if (!e) { f->valid = 0; return; }
    f->e = e;
    e = &f->e[f->ne];
    e->type = type;
    e->hlen = (uint32_t)hlen;
    e->hoff = put(f, hdr, hlen);
    e->dlen = (uint32_t)dlen;
    e->doff = dlen ? put(f, data, dlen) : 0;
    e->draw = -1;
    if (di) {
        drw *d = grow(f->d, f->nd + 1, &f->dcap, sizeof *f->d);
        if (!d) { f->valid = 0; return; }
        f->d = d;
        d = &f->d[f->nd];
        *d = (drw){di->key, NO_X, di->raw, di->pn, -1, 0};
        if (di->raw && di->x) {
            // a copy only when the block changed since the last raw draw
            if (f->last_x == NO_X || memcmp(f->buf + f->last_x, di->x, GI_XUBO_BYTES)) f->last_x = put(f, di->x, GI_XUBO_BYTES);
            d->xoff = f->last_x;
        }
        e->draw = f->nd++;
    }
    if (f->valid) f->ne++;
}

static const uint32_t *xrow(const frame *f, const drw *d) { return d->xoff == NO_X ? 0 : (const uint32_t *)(f->buf + d->xoff); }

static float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

// XF register 0x20.. (projection) sits in row 8 of the register part.
static const uint32_t *proj(const uint32_t *x) { return x + 4 * (GI_XM_ROWS + 8); }

// 0: same view, 1: a jump too large to blend (a cut, a teleport, a matrix slot used for something else)
static int jump(const uint32_t *a, const uint32_t *b, int pn)
{
    const uint32_t *pa = proj(a), *pb = proj(b);
    if (pa[6] != pb[6] || pa[6] != 0) return 1;     // both perspective
    for (int i = 0; i < 6; i += 2) {
        float x = u2f(pa[i]), y = u2f(pb[i]);
        if (!isfinite(x) || !isfinite(y) || fabsf(x - y) > 0.15f * fmaxf(fabsf(x), fabsf(y)) + 1e-6f) return 1;
    }
    if (pn < 0 || pn > 61) return 0;
    float rot = 0, big = 1e-6f, t2 = 0, ta = 0, tb = 0;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++) {
            float x = u2f(a[4 * (pn + r) + c]), y = u2f(b[4 * (pn + r) + c]);
            if (!isfinite(x) || !isfinite(y)) return 1;
            if (c < 3) { rot = fmaxf(rot, fabsf(x - y)); big = fmaxf(big, fmaxf(fabsf(x), fabsf(y))); }
            else { t2 += (x - y) * (x - y); ta += x * x; tb += y * y; }
        }
    if (rot > 0.6f * big) return 1;
    return t2 > 0.36f * fmaxf(ta, tb) && t2 > 1.0f;
}

typedef struct { uint64_t key; int idx; } kv;
static int kv_cmp(const void *a, const void *b)
{
    const kv *x = a, *y = b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    return x->idx - y->idx;
}

// Draw k of a key in this frame takes draw k of the same key in the frame before.
static void match(void)
{
    static kv *s;
    static int scap;
    static int *used;
    static int ucap;
    int np = prv->nd, nc = cur->nd, m = 0, blends = 0, jumps = 0, cands = 0;
    kv *ns = grow(s, np + 1, &scap, sizeof *s);
    int *nu = grow(used, np + 1, &ucap, sizeof *used);
    if (ns) s = ns;
    if (nu) used = nu;
    if (!ns || !nu) { for (int i = 0; i < nc; i++) cur->d[i].match = -1; return; }
    for (int i = 0; i < np; i++) { s[i].key = prv->d[i].key; s[i].idx = i; used[i] = 0; }
    qsort(s, (size_t)np, sizeof *s, kv_cmp);
    for (int i = 0; i < nc; i++) {
        drw *d = &cur->d[i];
        d->match = -1;
        d->blend = 0;
        int lo = 0, hi = np;
        while (lo < hi) { int mid = (lo + hi) / 2; if (s[mid].key < d->key) lo = mid + 1; else hi = mid; }
        // used[] counts how many of this key's run are taken already
        if (lo < np && s[lo].key == d->key) {
            int k = used[lo]++;
            if (lo + k < np && s[lo + k].key == d->key) d->match = s[lo + k].idx;
        }
        if (d->match < 0) continue;
        m++;
        const drw *p = &prv->d[d->match];
        const uint32_t *a = xrow(prv, p), *b = xrow(cur, d);
        if (!d->raw || !p->raw || !a || !b || proj(b)[6] != 0) continue;
        cands++;
        if (jump(a, b, d->pn == p->pn ? d->pn : -1)) { jumps++; continue; }
        d->blend = 1;
        blends++;
    }
    // most of the 3D moved too far: a camera cut
    cut = cands >= 4 && jumps * 2 > cands;
    if (cut) { for (int i = 0; i < nc; i++) cur->d[i].blend = 0; blends = 0; n_cuts++; }
    n_draws += (uint64_t)nc;
    n_match += (uint64_t)m;
    n_blend += (uint64_t)blends;
}

int gi_frame_end(uint64_t now, int frame_ok)
{
    n_frames++;
    if (last_end && now > last_end) {
        double d = (double)(now - last_end);
        if (d > 5e6 && d < 2e8) dur_ns = dur_ns * 0.9 + d * 0.1;
    }
    last_end = now;
    if (!frame_ok || !rec->valid) {
        gi_reset();
        return 0;
    }
    frame *old = prv;
    prv = cur;
    cur = rec;
    rec = old;
    clear(rec);
    cur->t_end = now;
    ready = prv->valid && cur->valid;
    if (ready) match();
    return ready;
}

int gi_ready(void) { return ready; }

uint64_t gi_period(void)
{
    int fps = settings.fps_cap;
    if (fps == 0) return 2000000;               // no cap: as fast as the present allows
    if (fps <= 30) fps = 60;
    return (uint64_t)(1e9 / fps);
}

int gi_due(uint64_t now, uint64_t *wait_ns)
{
    *wait_ns = 0;
    if (!ready) return 0;
    uint64_t p = gi_period();
    if (p != period_set) { period_set = p; next_due = now; }
    if (now >= next_due) return 1;
    *wait_ns = next_due - now;
    return 0;
}

double gi_frame_ns(void) { return dur_ns; }

float gi_phase(uint64_t now)
{
    if (!ready || now <= cur->t_end) return 0;
    double t = (double)(now - cur->t_end) / dur_ns;
    return t >= 1 ? 1.0f : (float)t;
}

int gi_count(void) { return ready ? cur->ne : 0; }

uint32_t gi_entry(int i, const void **hdr, size_t *hlen, const void **data, size_t *dlen, int *draw)
{
    const ent *e = &cur->e[i];
    *hdr = cur->buf + e->hoff;
    *hlen = e->hlen;
    *data = e->dlen ? cur->buf + e->doff : 0;
    *dlen = e->dlen;
    *draw = e->draw;
    return e->type;
}

const void *gi_draw_x(int i, const void *cx, float t, void *out)
{
    const drw *d = &cur->d[i];
    const uint32_t *b = xrow(cur, d);
    if (b) cx = b;
    if (!d->blend || t >= 1.0f || !b) return cx;
    const uint32_t *a = xrow(prv, &prv->d[d->match]);
    uint32_t *o = out;
    memcpy(o, b, GI_XUBO_BYTES);
    // matrices (position, texture, normal, post), light positions and directions, the projection values
    for (int k = 0; k < 152 * 4; k++) {
        float x = u2f(a[k]), y = u2f(b[k]);
        if (isfinite(x) && isfinite(y)) o[k] = f2u(x + (y - x) * t);
    }
    for (int l = 0; l < 8; l++)
        for (int w = 10; w < 16; w++) {
            int k = 152 * 4 + 16 * l + w;
            float x = u2f(a[k]), y = u2f(b[k]);
            if (isfinite(x) && isfinite(y)) o[k] = f2u(x + (y - x) * t);
        }
    const uint32_t *pa = proj(a), *pb = proj(b);
    uint32_t *po = o + 4 * (GI_XM_ROWS + 8);
    for (int k = 0; k < 6; k++) {
        float x = u2f(pa[k]), y = u2f(pb[k]);
        if (isfinite(x) && isfinite(y)) po[k] = f2u(x + (y - x) * t);
    }
    return o;
}

void gi_presented(uint64_t now, uint64_t cpu_ns, int forced)
{
    uint64_t p = gi_period();
    next_due += p;
    if (next_due < now) next_due = now + p;
    n_rep++;
    rep_cpu += cpu_ns;
    if (forced) n_forced++;
}

void gi_gpu_ns(uint64_t ns) { rep_gpu += ns; n_gpu++; }

int gi_dump_frame(uint64_t n)
{
    static long lo = -2, hi, step = 1;
    if (lo == -2) {
        const char *e = getenv("GBWII_INTERP_DUMP");
        lo = -1;
        if (e && sscanf(e, "%ld,%ld,%ld", &lo, &hi, &step) < 2) lo = -1;
        if (step < 1) step = 1;
    }
    return lo >= 0 && (long)n >= lo && (long)n <= hi && ((long)n - lo) % step == 0;
}

void gi_perf_text(char *b, size_t n)
{
    static uint64_t r0, f0, c0, g0, gn0, fr0, d0, m0, bl0, cu0;
    uint64_t r = n_rep, f = n_forced, c = rep_cpu, g = rep_gpu, gn = n_gpu, frm = n_frames, d = n_draws, m = n_match, bl = n_blend, cu = n_cuts;
    uint64_t dr = r - r0, dg = gn - gn0;
    snprintf(b, n, "interp: %llu presents for %llu guest frames (%llu forced), cpu %.2f ms gpu %.2f ms per present, draws %llu matched %llu blended %llu, %llu cuts",
             (unsigned long long)dr, (unsigned long long)(frm - fr0), (unsigned long long)(f - f0),
             dr ? (double)(c - c0) / 1e6 / (double)dr : 0.0, dg ? (double)(g - g0) / 1e6 / (double)dg : 0.0,
             (unsigned long long)(d - d0), (unsigned long long)(m - m0), (unsigned long long)(bl - bl0), (unsigned long long)(cu - cu0));
    r0 = r; f0 = f; c0 = c; g0 = g; gn0 = gn; fr0 = frm; d0 = d; m0 = m; bl0 = bl; cu0 = cu;
}
