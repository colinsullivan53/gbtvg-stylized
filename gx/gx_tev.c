// gx_tev.c: TEV state (BP regs) to GLSL 330 fragment shader text, integer math as on hardware.
// SPDX-License-Identifier: GPL-3.0-or-later
// Input tables, lerp rounding and final masking follow Dolphin Source/Core/VideoCommon/PixelShaderGen.cpp.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"

typedef struct {
    char *p;
    size_t len, cap;
    int oom;
} sbuf;

static void out(sbuf *b, const char *fmt, ...)
{
    va_list ap;
    for (;;) {
        size_t room = b->cap - b->len;
        va_start(ap, fmt);
        int n = vsnprintf(b->p ? b->p + b->len : NULL, b->p ? room : 0, fmt, ap);
        va_end(ap);
        if (n < 0) {
            b->oom = 1;
            return;
        }
        if ((size_t)n < room) {
            b->len += (size_t)n;
            return;
        }
        size_t cap = b->cap ? b->cap * 2 : 4096;
        while (cap < b->len + (size_t)n + 1)
            cap *= 2;
        char *q = realloc(b->p, cap);
        if (!q) {
            b->oom = 1;
            return;
        }
        b->p = q;
        b->cap = cap;
    }
}

uint64_t gx_fnv1a(uint64_t h, const void *p, size_t n)
{
    const uint8_t *s = p;
    for (size_t i = 0; i < n; i++)
        h = (h ^ s[i]) * 0x100000001b3ull;
    return h;
}

static const char *cin[16] = {
    "r[0].rgb", "r[0].aaa", "r[1].rgb", "r[1].aaa", "r[2].rgb", "r[2].aaa", "r[3].rgb",
    "r[3].aaa", "tex.rgb", "tex.aaa", "ras.rgb", "ras.aaa", "ivec3(255)", "ivec3(128)",
    "kon.rgb", "ivec3(0)"
};
static const char *ain[8] = {"r[0].a", "r[1].a", "r[2].a", "r[3].a", "tex.a", "ras.a", "kon.a", "0"};
static const int kfrac[8] = {255, 223, 191, 159, 128, 96, 64, 32};
static const char *cmpop[8] = {"false", "<", "==", "<=", ">", "!=", ">=", "true"};

static void konst(sbuf *b, uint32_t kc, uint32_t ka)
{
    static const char *ch = "rgba";
    if (kc < 8)
        out(b, "    kon.rgb = ivec3(%d);\n", kfrac[kc]);
    else if (kc < 12)
        out(b, "    kon.rgb = ivec3(0);\n");
    else if (kc < 16)
        out(b, "    kon.rgb = u_konst[%u].rgb;\n", kc - 12);
    else
        out(b, "    kon.rgb = ivec3(u_konst[%u].%c);\n", kc & 3, ch[(kc - 16) >> 2]);
    if (ka < 8)
        out(b, "    kon.a = %d;\n", kfrac[ka]);
    else if (ka < 16)
        out(b, "    kon.a = 0;\n");
    else
        out(b, "    kon.a = u_konst[%u].%c;\n", ka & 3, ch[(ka - 16) >> 2]);
}

static void swizzle(const gx_state *st, int table, char sw[5])
{
    static const char *ch = "rgba";
    uint32_t lo = st->bp[GX_BP_TEV_KSEL + 2 * table], hi = st->bp[GX_BP_TEV_KSEL + 2 * table + 1];
    sw[0] = ch[lo & 3];
    sw[1] = ch[(lo >> 2) & 3];
    sw[2] = ch[hi & 3];
    sw[3] = ch[(hi >> 2) & 3];
    sw[4] = 0;
}

// (d + bias + lerp(a, b, c)) * scale, or the compare form when bias == 3.
static void combiner(sbuf *b, uint32_t env, int alpha, const char *dst, const char *ty)
{
    uint32_t bias = gx_bits(env, 16, 2), sub = gx_bits(env, 18, 1), clampf = gx_bits(env, 19, 1);
    uint32_t scale = gx_bits(env, 20, 2);
    const char *lo = clampf ? "0" : "-1024", *hi = clampf ? "255" : "1023";
    const char *a = alpha ? "aa" : "ca", *bb = alpha ? "ab" : "cb", *c = alpha ? "ac" : "cc";
    const char *d = alpha ? "ad" : "cd";
    if (bias == 3) {
        const char *op = sub ? "==" : ">";
        char cond[160] = "";
        if (scale == 0)
            snprintf(cond, sizeof cond, "(ca.r %s cb.r)", op);
        else if (scale == 1)
            snprintf(cond, sizeof cond, "(ca.r + ca.g * 256 %s cb.r + cb.g * 256)", op);
        else if (scale == 2)
            snprintf(cond, sizeof cond, "(ca.r + ca.g * 256 + ca.b * 65536 %s cb.r + cb.g * 256 + cb.b * 65536)", op);
        if (scale < 3)
            out(b, "    %s = clamp(%s + (%s ? %s : %s(0)), %s(%s), %s(%s));\n", dst, d, cond, c, ty,
                ty, lo, ty, hi);
        else if (alpha)
            out(b, "    %s = clamp(%s + ((aa %s ab) ? ac : 0), %s, %s);\n", dst, d, op, lo, hi);
        else
            out(b, "    %s = clamp(%s + ivec3(%s(ca, cb)) * cc, ivec3(%s), ivec3(%s));\n", dst, d,
                sub ? "equal" : "greaterThan", lo, hi);
        return;
    }
    const char *bs = bias == 1 ? " + 128" : bias == 2 ? " - 128" : "";
    char lerp[200];
    snprintf(lerp, sizeof lerp, "((%s << 8) + (%s - %s) * (%s + (%s >> 7)))", a, bb, a, c, c);
    if (scale == 3)
        out(b, "    %s = clamp(((%s%s) %c (%s >> 8)) >> 1, %s(%s), %s(%s));\n", dst, d, bs,
            sub ? '-' : '+', lerp, ty, lo, ty, hi);
    else
        out(b, "    %s = clamp(((%s%s) << %u) %c (((%s << %u) + %d) >> 8), %s(%s), %s(%s));\n", dst, d,
            bs, scale, sub ? '-' : '+', lerp, scale, sub ? 127 : 128, ty, lo, ty, hi);
}

int gx_tev_gen(const gx_state *st, gx_shader *res)
{
    sbuf b = {0};
    uint32_t gen = st->bp[GX_BP_GENMODE];
    uint32_t nstages = gx_bits(gen, 10, 4) + 1, ntexgen = gx_bits(gen, 0, 4);
    uint32_t nind = gx_bits(gen, 16, 3);
    uint32_t used_coord = 0, used_map = 0;
    int unsupported = nind ? 1 : 0;

    for (uint32_t s = 0; s < nstages; s++) {
        uint32_t t = st->bp[GX_BP_TREF + s / 2] >> (s & 1 ? 12 : 0);
        if (gx_bits(t, 6, 1)) {
            used_map |= 1u << (t & 7);
            used_coord |= 1u << gx_bits(t, 3, 3);
        }
        if (st->bp[GX_BP_IND_CMD + s])
            unsupported++;
    }

    out(&b, "#version 330 core\n// gx tev: %u stages, %u texgens\n", nstages, ntexgen);
    out(&b, "in vec4 v_col0;\nin vec4 v_col1;\n");
    for (int i = 0; i < 8; i++)
        if (used_coord >> i & 1)
            out(&b, "in vec3 v_tex%d;\n", i);
    for (int i = 0; i < 8; i++)
        if (used_map >> i & 1)
            out(&b, "uniform sampler2D u_samp%d;\n", i);
    out(&b, "uniform ivec4 u_reg[4];\nuniform ivec4 u_konst[4];\nuniform ivec2 u_alpharef;\n");
    uint32_t f3 = st->bp[GX_BP_FOG_PARAM3], fsel = gx_bits(f3, 21, 3);
    if (fsel)
        out(&b, "uniform vec3 u_fog_abc;\nuniform vec3 u_fog_color;\n");
    out(&b, "out vec4 o_color;\n\nvoid main()\n{\n");
    out(&b, "    ivec4 r[4] = ivec4[4](u_reg[0], u_reg[1], u_reg[2], u_reg[3]);\n");
    out(&b, "    ivec4 tex = ivec4(0), ras = ivec4(0), kon = ivec4(0);\n");
    out(&b, "    ivec3 ca, cb, cc, cd;\n    int aa, ab, ac, ad;\n");
    if (unsupported)
        out(&b, "    // indirect texturing is not modelled\n");

    for (uint32_t s = 0; s < nstages; s++) {
        uint32_t t = st->bp[GX_BP_TREF + s / 2] >> (s & 1 ? 12 : 0);
        uint32_t cenv = st->bp[GX_BP_TEV_COLOR_ENV + 2 * s], aenv = st->bp[GX_BP_TEV_ALPHA_ENV + 2 * s];
        uint32_t ks = st->bp[GX_BP_TEV_KSEL + s / 2] >> (s & 1 ? 10 : 0);
        char rsw[5], tsw[5];
        swizzle(st, (int)gx_bits(aenv, 0, 2), rsw);
        swizzle(st, (int)gx_bits(aenv, 2, 2), tsw);
        out(&b, "    // stage %u\n", s);
        if (gx_bits(t, 6, 1)) {
            uint32_t tc = gx_bits(t, 3, 3);
            out(&b, "    tex = ivec4(round(textureProj(u_samp%u, v_tex%u) * 255.0)).%s;\n", t & 7, tc, tsw);
        } else
            out(&b, "    tex = ivec4(%d);\n", ntexgen ? 255 : 0);
        switch (gx_bits(t, 7, 3)) {
        case 0: out(&b, "    ras = ivec4(round(v_col0 * 255.0)).%s;\n", rsw); break;
        case 1: out(&b, "    ras = ivec4(round(v_col1 * 255.0)).%s;\n", rsw); break;
        case 5: case 6: out(&b, "    ras = ivec4(0); // alpha bump needs indirect\n"); break;
        default: out(&b, "    ras = ivec4(0);\n"); break;
        }
        konst(&b, gx_bits(ks, 4, 5), gx_bits(ks, 9, 5));
        out(&b, "    ca = (%s) & 255; cb = (%s) & 255; cc = (%s) & 255; cd = %s;\n",
            cin[gx_bits(cenv, 12, 4)], cin[gx_bits(cenv, 8, 4)], cin[gx_bits(cenv, 4, 4)],
            cin[gx_bits(cenv, 0, 4)]);
        out(&b, "    aa = (%s) & 255; ab = (%s) & 255; ac = (%s) & 255; ad = %s;\n",
            ain[gx_bits(aenv, 13, 3)], ain[gx_bits(aenv, 10, 3)], ain[gx_bits(aenv, 7, 3)],
            ain[gx_bits(aenv, 4, 3)]);
        char cd[16], ad[16];
        snprintf(cd, sizeof cd, "r[%u].rgb", gx_bits(cenv, 22, 2));
        snprintf(ad, sizeof ad, "r[%u].a", gx_bits(aenv, 22, 2));
        combiner(&b, cenv, 0, cd, "ivec3");
        combiner(&b, aenv, 1, ad, "int");
    }
    out(&b, "    ivec4 prev = r[0] & 255;\n");

    uint32_t ac = st->bp[GX_BP_ALPHACOMPARE];
    uint32_t c0 = gx_bits(ac, 16, 3), c1 = gx_bits(ac, 19, 3), logic = gx_bits(ac, 22, 2);
    static const char *lop[4] = {"&&", "||", "!=", "=="};
    if (!(c0 == 7 && c1 == 7 && logic != 2)) {
        char e0[64], e1[64];
        if (c0 == 0 || c0 == 7)
            snprintf(e0, sizeof e0, "%s", cmpop[c0]);
        else
            snprintf(e0, sizeof e0, "(prev.a %s u_alpharef.x)", cmpop[c0]);
        if (c1 == 0 || c1 == 7)
            snprintf(e1, sizeof e1, "%s", cmpop[c1]);
        else
            snprintf(e1, sizeof e1, "(prev.a %s u_alpharef.y)", cmpop[c1]);
        out(&b, "    if (!(%s %s %s))\n        discard;\n", e0, lop[logic], e1);
    }
    out(&b, "    vec4 col = vec4(prev) / 255.0;\n");
    if (fsel) {
        if (gx_bits(f3, 20, 1))
            out(&b, "    float ze = u_fog_abc.x * gl_FragCoord.z;\n");
        else
            out(&b, "    float ze = u_fog_abc.x / (u_fog_abc.y - gl_FragCoord.z);\n");
        out(&b, "    float f = clamp(ze - u_fog_abc.z, 0.0, 1.0);\n");
        switch (fsel) {
        case 4: out(&b, "    f = 1.0 - exp2(-8.0 * f);\n"); break;
        case 5: out(&b, "    f = 1.0 - exp2(-8.0 * f * f);\n"); break;
        case 6: out(&b, "    f = exp2(-8.0 * (1.0 - f));\n"); break;
        case 7: out(&b, "    f = exp2(-8.0 * (1.0 - f) * (1.0 - f));\n"); break;
        default: break;
        }
        out(&b, "    col.rgb = mix(col.rgb, u_fog_color, f);\n");
    }
    out(&b, "    o_color = col;\n}\n");
    if (b.oom) {
        free(b.p);
        return -1;
    }
    res->text = b.p;
    res->len = b.len;
    res->hash = gx_fnv1a(GX_FNV_INIT, b.p, b.len);
    res->unsupported = unsupported;
    return 0;
}

void gx_shader_free(gx_shader *s)
{
    free(s->text);
    s->text = NULL;
    s->len = 0;
}
