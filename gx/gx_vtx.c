// gx_vtx.c: GX vertex loader (VCD + VAT, direct and indexed attributes) and primitive expansion.
// SPDX-License-Identifier: GPL-3.0-or-later
// Normal scales and quad split order follow Dolphin Source/Core/VideoCommon/VertexLoader_Normal.cpp and IndexGenerator.cpp.
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"

typedef struct {
    uint8_t attr, type, fmt, cnt, frac, nidx;
    uint8_t elem;           // bytes of one element in the array or the stream
} plan_ent;

typedef struct {
    plan_ent e[GX_A_COUNT];
    int n;
    uint32_t size;
    int dequant8;
} plan;

static const uint8_t comp_size[8] = {1, 1, 2, 2, 4, 0, 0, 0};
static const uint8_t clr_size[8] = {2, 3, 4, 2, 3, 4, 0, 0};

static void vat_fields(const gx_state *st, int vat, int attr, int *cnt, int *fmt, int *frac)
{
    uint32_t a = st->cp[GX_CP_VAT_A + vat], b = st->cp[GX_CP_VAT_B + vat], c = st->cp[GX_CP_VAT_C + vat];
    *frac = 0;
    switch (attr) {
    case GX_A_POS: *cnt = a & 1; *fmt = gx_bits(a, 1, 3); *frac = gx_bits(a, 4, 5); break;
    case GX_A_NRM: *cnt = gx_bits(a, 9, 1); *fmt = gx_bits(a, 10, 3); break;
    case GX_A_CLR0: *cnt = gx_bits(a, 13, 1); *fmt = gx_bits(a, 14, 3); break;
    case GX_A_CLR1: *cnt = gx_bits(a, 17, 1); *fmt = gx_bits(a, 18, 3); break;
    case GX_A_TEX0: *cnt = gx_bits(a, 21, 1); *fmt = gx_bits(a, 22, 3); *frac = gx_bits(a, 25, 5); break;
    case GX_A_TEX0 + 1: *cnt = b & 1; *fmt = gx_bits(b, 1, 3); *frac = gx_bits(b, 4, 5); break;
    case GX_A_TEX0 + 2: *cnt = gx_bits(b, 9, 1); *fmt = gx_bits(b, 10, 3); *frac = gx_bits(b, 13, 5); break;
    case GX_A_TEX0 + 3: *cnt = gx_bits(b, 18, 1); *fmt = gx_bits(b, 19, 3); *frac = gx_bits(b, 22, 5); break;
    case GX_A_TEX0 + 4: *cnt = gx_bits(b, 27, 1); *fmt = gx_bits(b, 28, 3); *frac = c & 0x1F; break;
    case GX_A_TEX0 + 5: *cnt = gx_bits(c, 5, 1); *fmt = gx_bits(c, 6, 3); *frac = gx_bits(c, 9, 5); break;
    case GX_A_TEX0 + 6: *cnt = gx_bits(c, 14, 1); *fmt = gx_bits(c, 15, 3); *frac = gx_bits(c, 18, 5); break;
    case GX_A_TEX0 + 7: *cnt = gx_bits(c, 23, 1); *fmt = gx_bits(c, 24, 3); *frac = gx_bits(c, 27, 5); break;
    default: *cnt = 0; *fmt = 0; break;
    }
}

static int vcd_type(const gx_state *st, int attr)
{
    uint32_t lo = st->cp[GX_CP_VCD_LO], hi = st->cp[GX_CP_VCD_HI];
    if (attr <= 8)
        return (lo >> attr) & 1;
    if (attr <= GX_A_CLR1)
        return gx_bits(lo, 9 + 2 * (attr - GX_A_POS), 2);
    return gx_bits(hi, 2 * (attr - GX_A_TEX0), 2);
}

static void make_plan(const gx_state *st, int vat, plan *pl)
{
    uint32_t a = st->cp[GX_CP_VAT_A + vat];
    pl->n = 0;
    pl->size = 0;
    pl->dequant8 = gx_bits(a, 30, 1);
    for (int at = 0; at < GX_A_COUNT; at++) {
        int t = vcd_type(st, at), cnt, fmt, frac;
        if (!t)
            continue;
        plan_ent *e = &pl->e[pl->n++];
        vat_fields(st, vat, at, &cnt, &fmt, &frac);
        e->attr = (uint8_t)at;
        e->type = (uint8_t)t;
        e->fmt = (uint8_t)fmt;
        e->cnt = (uint8_t)cnt;
        e->frac = (uint8_t)frac;
        e->nidx = 1;
        if (at <= 8)
            e->elem = 1;
        else if (at == GX_A_POS)
            e->elem = (uint8_t)((cnt ? 3 : 2) * comp_size[fmt]);
        else if (at == GX_A_NRM) {
            e->elem = (uint8_t)((cnt ? 9 : 3) * comp_size[fmt]);
            if (cnt && gx_bits(a, 31, 1) && t != GX_DIRECT)
                e->nidx = 3;
        } else if (at <= GX_A_CLR1)
            e->elem = clr_size[fmt];
        else
            e->elem = (uint8_t)((cnt ? 2 : 1) * comp_size[fmt]);
        pl->size += t == GX_DIRECT || at <= 8 ? e->elem : e->nidx * (t == GX_INDEX8 ? 1 : 2);
    }
}

// The plan is a pure function of these five CP words. The FIFO asks for it again for each partial draw.
// Per thread: in deterministic mode two parsers run at the same time.
static const plan *get_plan(const gx_state *st, int vat)
{
    static __thread struct { uint32_t key[5]; int ok; plan pl; } cache[8];
    uint32_t k[5] = {st->cp[GX_CP_VCD_LO], st->cp[GX_CP_VCD_HI], st->cp[GX_CP_VAT_A + vat], st->cp[GX_CP_VAT_B + vat],
                     st->cp[GX_CP_VAT_C + vat]};
    vat &= 7;
    if (!cache[vat].ok || memcmp(cache[vat].key, k, sizeof k)) {
        make_plan(st, vat, &cache[vat].pl);
        memcpy(cache[vat].key, k, sizeof k);
        cache[vat].ok = 1;
    }
    return &cache[vat].pl;
}

uint32_t gx_vtx_size(const gx_state *st, int vat)
{
    return get_plan(st, vat)->size;
}

// n components of one format: the switch sits outside the loop.
static inline __attribute__((always_inline)) void comps(float *o, const uint8_t *p, int fmt, int n, float scale)
{
    switch (fmt) {
    case GX_U8: for (int k = 0; k < n; k++) o[k] = p[k] * scale; break;
    case GX_S8: for (int k = 0; k < n; k++) o[k] = (int8_t)p[k] * scale; break;
    case GX_U16: for (int k = 0; k < n; k++) o[k] = gx_be16(p + 2 * k) * scale; break;
    case GX_S16: for (int k = 0; k < n; k++) o[k] = (int16_t)gx_be16(p + 2 * k) * scale; break;
    case GX_F32:
        for (int k = 0; k < n; k++) {
            uint32_t u = gx_be32(p + 4 * k);
            memcpy(&o[k], &u, 4);
        }
        break;
    default: for (int k = 0; k < n; k++) o[k] = 0.0f; break;
    }
}

static float frac_scale(int fmt, int frac, int dequant8)
{
    if (fmt == GX_F32 || (fmt <= GX_S8 && !dequant8))
        return 1.0f;
    return 1.0f / (float)(1u << frac);
}

static void color(const uint8_t *p, int fmt, uint8_t *o)
{
    uint32_t v;
    switch (fmt) {
    case GX_RGB565:
        v = gx_be16(p);
        o[0] = (uint8_t)((v >> 11) << 3 | (v >> 13));
        o[1] = (uint8_t)(((v >> 5) & 63) << 2 | ((v >> 9) & 3));
        o[2] = (uint8_t)((v & 31) << 3 | ((v >> 2) & 7));
        o[3] = 255;
        break;
    case GX_RGB8: case GX_RGBX8:
        o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = 255;
        break;
    case GX_RGBA4:
        v = gx_be16(p);
        for (int i = 0; i < 4; i++)
            o[i] = (uint8_t)(((v >> (12 - 4 * i)) & 15) * 17);
        break;
    case GX_RGBA6:
        v = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
        for (int i = 0; i < 4; i++) {
            uint32_t x = (v >> (18 - 6 * i)) & 63;
            o[i] = (uint8_t)(x << 2 | x >> 4);
        }
        break;
    default:
        o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = p[3];
        break;
    }
}

// Normals ignore the VAT frac: 8-bit is 2^6 or 2^7, 16-bit is 2^14 or 2^15.
static float nrm_scale(int fmt)
{
    switch (fmt) {
    case GX_U8: return 1.0f / 128;
    case GX_S8: return 1.0f / 64;
    case GX_U16: return 1.0f / 32768;
    case GX_S16: return 1.0f / 16384;
    default: return 1.0f;
    }
}

static const int arr_of[GX_A_COUNT] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11
};

int gx_vtx_load(gx_ctx *c, int vat, const uint8_t *src, uint32_t count, gx_vertex *out,
                uint32_t *attrs)
{
    const gx_state *st = &c->st;
    const plan *pl = get_plan(st, vat);
    uint32_t ma = st->cp[GX_CP_MATIDX_A], mb = st->cp[GX_CP_MATIDX_B];
    int bad = 0;
    *attrs = 0;
    for (int i = 0; i < pl->n; i++)
        *attrs |= 1u << pl->e[i].attr;
    // Per draw: the scales and array registers do not change inside one draw.
    float sc[GX_A_COUNT];
    uint32_t base[GX_A_COUNT], stride[GX_A_COUNT];
    for (int i = 0; i < pl->n; i++) {
        const plan_ent *e = &pl->e[i];
        sc[i] = e->attr == GX_A_NRM ? nrm_scale(e->fmt) : frac_scale(e->fmt, e->frac, pl->dequant8);
        base[i] = stride[i] = 0;
        if (e->type != GX_DIRECT && arr_of[e->attr] >= 0) {
            base[i] = st->cp[GX_CP_ARRAY_BASE + arr_of[e->attr]];
            stride[i] = st->cp[GX_CP_ARRAY_STRIDE + arr_of[e->attr]];
        }
    }
    gx_vertex tmpl;
    memset(&tmpl, 0, sizeof tmpl);
    tmpl.pnmtx = ma & 0x3F;
    for (int t = 0; t < 8; t++)
        tmpl.texmtx[t] = (uint8_t)(t < 4 ? gx_bits(ma, 6 + 6 * t, 6) : gx_bits(mb, 6 * (t - 4), 6));

    for (uint32_t v = 0; v < count; v++) {
        gx_vertex *o = &out[v];
        memcpy(o, &tmpl, sizeof *o);
        for (int i = 0; i < pl->n; i++) {
            const plan_ent *e = &pl->e[i];
            const uint8_t *d[3] = {src, NULL, NULL};
            if (e->type == GX_DIRECT) {
                src += e->elem;
            } else {
                uint32_t cs = comp_size[e->fmt];
                for (int k = 0; k < e->nidx; k++) {
                    uint32_t ix = e->type == GX_INDEX8 ? src[0] : gx_be16(src);
                    src += e->type == GX_INDEX8 ? 1 : 2;
                    if (e->attr == GX_A_POS && ix == (e->type == GX_INDEX8 ? 0xFFu : 0xFFFFu)) {
                        o->flags |= GX_VF_SKIP;
                        d[0] = NULL;
                        continue;
                    }
                    uint32_t ofs = e->nidx == 3 ? k * 3 * cs : 0;
                    d[k] = gx_mem(c, base[i] + ix * stride[i] + ofs, e->nidx == 3 ? 3 * cs : e->elem);
                    if (!d[k])
                        bad = 1;
                }
                if (!d[0])
                    continue;
            }
            int at = e->attr;
            float s = sc[i];
            int cs = comp_size[e->fmt];
            if (at == GX_A_PNMTXIDX)
                o->pnmtx = d[0][0] & 0x3F;
            else if (at <= 8)
                o->texmtx[at - 1] = d[0][0] & 0x3F;
            else if (at == GX_A_POS)
                comps(o->pos, d[0], e->fmt, e->cnt ? 3 : 2, s);
            else if (at == GX_A_NRM) {
                float *dst[3] = {o->nrm, o->bin, o->tan};
                for (int v3 = 0; v3 < (e->cnt ? 3 : 1); v3++) {
                    const uint8_t *q = e->nidx == 3 ? d[v3] : d[0] + v3 * 3 * cs;
                    if (q)
                        comps(dst[v3], q, e->fmt, 3, s);
                }
            } else if (at <= GX_A_CLR1)
                color(d[0], e->fmt, o->clr[at - GX_A_CLR0]);
            else
                comps(o->uv[at - GX_A_TEX0], d[0], e->fmt, e->cnt ? 2 : 1, s);
        }
    }
    return bad ? -1 : 0;
}

uint32_t gx_prim_indices(uint8_t prim, uint32_t n, uint32_t *out, uint8_t *kind)
{
    uint32_t k = 0;
    switch (prim) {
    case GX_QUADS: case GX_QUADS2:
        *kind = GX_KIND_TRI;
        for (uint32_t i = 0; i + 3 < n; i += 4) {
            out[k++] = i; out[k++] = i + 1; out[k++] = i + 2;
            out[k++] = i; out[k++] = i + 2; out[k++] = i + 3;
        }
        break;
    case GX_TRIANGLES:
        *kind = GX_KIND_TRI;
        for (uint32_t i = 0; i + 2 < n; i += 3) {
            out[k++] = i; out[k++] = i + 1; out[k++] = i + 2;
        }
        break;
    case GX_TRISTRIP:
        *kind = GX_KIND_TRI;
        for (uint32_t i = 2; i < n; i++) {
            int odd = i & 1;
            out[k++] = odd ? i - 1 : i - 2; out[k++] = odd ? i - 2 : i - 1; out[k++] = i;
        }
        break;
    case GX_TRIFAN:
        *kind = GX_KIND_TRI;
        for (uint32_t i = 2; i < n; i++) {
            out[k++] = 0; out[k++] = i - 1; out[k++] = i;
        }
        break;
    case GX_LINES:
        *kind = GX_KIND_LINE;
        for (uint32_t i = 0; i + 1 < n; i += 2) {
            out[k++] = i; out[k++] = i + 1;
        }
        break;
    case GX_LINESTRIP:
        *kind = GX_KIND_LINE;
        for (uint32_t i = 1; i < n; i++) {
            out[k++] = i - 1; out[k++] = i;
        }
        break;
    default:
        *kind = GX_KIND_POINT;
        for (uint32_t i = 0; i < n; i++)
            out[k++] = i;
        break;
    }
    return k;
}

void gx_draw_cmd(gx_ctx *c, uint8_t cmd, const uint8_t *data, uint32_t count)
{
    uint32_t need_i = count * 3 + 3;
    if (count > c->vtx_cap) {
        gx_vertex *v = realloc(c->vtx, count * sizeof *v);
        if (!v) {
            gx_error(c, "out of memory for vertices", count);
            return;
        }
        c->vtx = v;
        c->vtx_cap = count;
    }
    if (need_i > c->idx_cap) {
        uint32_t *ix = realloc(c->idx, need_i * sizeof *ix);
        if (!ix) {
            gx_error(c, "out of memory for indices", need_i);
            return;
        }
        c->idx = ix;
        c->idx_cap = need_i;
    }
    if (!c->ev.draw) {
        c->stats.draws++;
        c->stats.verts += count;
        return;
    }
    gx_draw d;
    memset(&d, 0, sizeof d);
    d.prim = cmd & 0xF8;
    d.vat = cmd & 7;
    d.nverts = count;
    d.v = c->vtx;
    d.idx = c->idx;
    gx_vtx_load(c, d.vat, data, count, c->vtx, &d.attrs);
    d.nidx = gx_prim_indices(d.prim, count, c->idx, &d.kind);
    c->stats.draws++;
    c->stats.verts += count;
    c->stats.prims += d.nidx / d.kind;
    if (c->ev.draw)
        c->ev.draw(c->ev.user, &c->st, &d);
}
