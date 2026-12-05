// gx_tex.c: GX texture decode (tiled formats, TLUT, CMPR) to linear RGBA8.
// SPDX-License-Identifier: GPL-3.0-or-later
// CMPR blend and RGB5A3/IA pixel rules from Dolphin Source/Core/VideoCommon/TextureDecoder_Generic.cpp and TextureDecoder_Util.h.
#include <string.h>

#include "gx_internal.h"

static uint8_t x3(uint32_t v) { return (uint8_t)(v << 5 | v << 2 | v >> 1); }
static uint8_t x4(uint32_t v) { return (uint8_t)(v * 17); }
static uint8_t x5(uint32_t v) { return (uint8_t)(v << 3 | v >> 2); }
static uint8_t x6(uint32_t v) { return (uint8_t)(v << 2 | v >> 4); }

static void put(uint8_t *o, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    o[0] = r; o[1] = g; o[2] = b; o[3] = a;
}

static void rgb565(uint32_t v, uint8_t *o) { put(o, x5(v >> 11), x6((v >> 5) & 63), x5(v & 31), 255); }

static void rgb5a3(uint32_t v, uint8_t *o)
{
    if (v & 0x8000)
        put(o, x5((v >> 10) & 31), x5((v >> 5) & 31), x5(v & 31), 255);
    else
        put(o, x4((v >> 8) & 15), x4((v >> 4) & 15), x4(v & 15), x3((v >> 12) & 7));
}

// A TLUT must hold every index the format can name: 16, 256 or 16384 entries.
// IA8 keeps alpha in the first byte, intensity in the second.
static void ia8(const uint8_t *p, uint8_t *o) { put(o, p[1], p[1], p[1], p[0]); }

static void tlut_px(const uint8_t *tlut, uint32_t i, uint32_t fmt, uint8_t *o)
{
    const uint8_t *e = tlut + 2 * i;
    if (fmt == GX_TL_IA8)
        ia8(e, o);
    else if (fmt == GX_TL_RGB565)
        rgb565(gx_be16(e), o);
    else
        rgb5a3(gx_be16(e), o);
}

static int blend38(int a, int b) { return (a * 3 + b * 5) >> 3; }

static void cmpr_block(const uint8_t *s, uint8_t *dst, uint32_t w, uint32_t h, uint32_t x0,
                       uint32_t y0, unsigned flags)
{
    uint32_t c0 = gx_be16(s), c1 = gx_be16(s + 2), bits = gx_be32(s + 4);
    uint8_t pal[4][4];
    rgb565(c0, pal[0]);
    rgb565(c1, pal[1]);
    for (int k = 0; k < 3; k++) {
        int a = pal[0][k], b = pal[1][k];
        if (c0 > c1) {
            if (flags & GX_TEXF_CMPR_THIRDS) {
                pal[2][k] = (uint8_t)((2 * a + b) / 3);
                pal[3][k] = (uint8_t)((a + 2 * b) / 3);
            } else {
                pal[2][k] = (uint8_t)blend38(b, a);
                pal[3][k] = (uint8_t)blend38(a, b);
            }
        } else if (flags & GX_TEXF_CMPR_THIRDS) {
            pal[2][k] = (uint8_t)((a + b) / 2);
            pal[3][k] = 0;
        } else {
            // std::midpoint: rounds toward the first colour.
            pal[2][k] = pal[3][k] = (uint8_t)(a + (b - a) / 2);
        }
    }
    pal[2][3] = 255;
    pal[3][3] = c0 > c1 ? 255 : 0;
    for (int i = 0; i < 16; i++) {
        uint32_t x = x0 + (i & 3), y = y0 + (i >> 2);
        if (x < w && y < h)
            memcpy(dst + 4 * (y * w + x), pal[(bits >> (30 - 2 * i)) & 3], 4);
    }
}

// Tile size in pixels and bits per pixel for each format; 0 bpp = unsupported.
static void tile_of(uint32_t fmt, uint32_t *bw, uint32_t *bh, uint32_t *bpp)
{
    switch (fmt) {
    case GX_TF_I4: case GX_TF_C4: case GX_TF_CMPR: *bw = 8; *bh = 8; *bpp = 4; break;
    case GX_TF_I8: case GX_TF_IA4: case GX_TF_C8: *bw = 8; *bh = 4; *bpp = 8; break;
    case GX_TF_IA8: case GX_TF_RGB565: case GX_TF_RGB5A3: case GX_TF_C14X2:
        *bw = 4; *bh = 4; *bpp = 16; break;
    case GX_TF_RGBA8: *bw = 4; *bh = 4; *bpp = 32; break;
    default: *bw = *bh = 1; *bpp = 0; break;
    }
}

uint32_t gx_tex_size(uint32_t fmt, uint32_t w, uint32_t h)
{
    uint32_t bw, bh, bpp;
    tile_of(fmt, &bw, &bh, &bpp);
    return ((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bw * bh * bpp / 8;
}

int gx_tex_decode(uint8_t *dst, const uint8_t *src, uint32_t fmt, uint32_t w, uint32_t h,
                  const uint8_t *tlut, uint32_t tlut_fmt, unsigned flags)
{
    uint32_t bw, bh, bpp;
    tile_of(fmt, &bw, &bh, &bpp);
    if (!bpp || ((fmt == GX_TF_C4 || fmt == GX_TF_C8 || fmt == GX_TF_C14X2) && !tlut))
        return -1;
    const uint8_t *s = src;
    for (uint32_t ty = 0; ty < h; ty += bh)
        for (uint32_t tx = 0; tx < w; tx += bw) {
            if (fmt == GX_TF_CMPR) {
                for (int b = 0; b < 4; b++, s += 8)
                    cmpr_block(s, dst, w, h, tx + (b & 1) * 4, ty + (b >> 1) * 4, flags);
                continue;
            }
            if (fmt == GX_TF_RGBA8) {
                // 64-byte tile: 16 AR pairs, then 16 GB pairs.
                for (int i = 0; i < 16; i++) {
                    uint32_t x = tx + (i & 3), y = ty + (i >> 2);
                    if (x < w && y < h)
                        put(dst + 4 * (y * w + x), s[2 * i + 1], s[32 + 2 * i], s[33 + 2 * i], s[2 * i]);
                }
                s += 64;
                continue;
            }
            for (uint32_t i = 0; i < bw * bh; i++) {
                uint32_t x = tx + i % bw, y = ty + i / bw;
                uint8_t px[4];
                switch (fmt) {
                case GX_TF_I4: {
                    uint8_t v = x4((s[i / 2] >> (i & 1 ? 0 : 4)) & 15);
                    put(px, v, v, v, v);
                    break;
                }
                case GX_TF_I8: put(px, s[i], s[i], s[i], s[i]); break;
                case GX_TF_IA4: {
                    uint8_t l = x4(s[i] & 15);
                    put(px, l, l, l, x4(s[i] >> 4));
                    break;
                }
                case GX_TF_IA8: ia8(s + 2 * i, px); break;
                case GX_TF_RGB565: rgb565(gx_be16(s + 2 * i), px); break;
                case GX_TF_RGB5A3: rgb5a3(gx_be16(s + 2 * i), px); break;
                case GX_TF_C4: tlut_px(tlut, (s[i / 2] >> (i & 1 ? 0 : 4)) & 15, tlut_fmt, px); break;
                case GX_TF_C8: tlut_px(tlut, s[i], tlut_fmt, px); break;
                default: tlut_px(tlut, gx_be16(s + 2 * i) & 0x3FFF, tlut_fmt, px); break;
                }
                if (x < w && y < h)
                    memcpy(dst + 4 * (y * w + x), px, 4);
            }
            s += bw * bh * bpp / 8;
        }
    return 0;
}

void gx_tex_info(const gx_state *st, int unit, gx_texinfo *out)
{
    int r = unit < 4 ? unit : 0x20 + unit - 4;
    uint32_t i0 = st->bp[GX_BP_TX_IMAGE0 + r], i3 = st->bp[GX_BP_TX_IMAGE3 + r];
    uint32_t tl = st->bp[GX_BP_TX_TLUT + r];
    out->width = (i0 & 0x3FF) + 1;
    out->height = gx_bits(i0, 10, 10) + 1;
    out->format = gx_bits(i0, 20, 4);
    out->addr = (i3 & 0xFFFFFF) << 5;
    out->tlut_tmem = (tl & 0x3FF) << 9;
    out->tlut_format = gx_bits(tl, 10, 2);
}
