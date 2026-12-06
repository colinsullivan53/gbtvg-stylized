// ui_disc.c: reads the menu font and textures from the user's disc (POD5 archive, zlib, Wii .tex, .fnt)
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "ui_disc.h"

extern const char *dvd_root;

// ---- inflate (RFC 1951), canonical Huffman decode as in zlib's puff.c ----

typedef struct { const uint8_t *in, *end; uint32_t bitbuf; int nbits, err; uint8_t *out; size_t n, cap; } inf;
typedef struct { uint16_t count[16], sym[320]; } huff;

static unsigned getbits(inf *s, int n)
{
    while (s->nbits < n) {
        if (s->in >= s->end) { s->err = 1; return 0; }
        s->bitbuf |= (uint32_t)*s->in++ << s->nbits;
        s->nbits += 8;
    }
    unsigned v = s->bitbuf & ((1u << n) - 1);
    s->bitbuf >>= n;
    s->nbits -= n;
    return v;
}

static void build(huff *h, const uint8_t *len, int n)
{
    uint16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++)
        if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
}

static int decode(inf *s, const huff *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= (int)getbits(s, 1);
        int count = h->count[len];
        if (code - count < first) return h->sym[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    s->err = 1;
    return -1;
}

static void put(inf *s, uint8_t b)
{
    if (s->n >= s->cap) { s->err = 1; return; }
    s->out[s->n++] = b;
}

static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                                   4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static void codes(inf *s, const huff *lit, const huff *dist)
{
    for (;;) {
        int sym = decode(s, lit);
        if (s->err) return;
        if (sym < 256) { put(s, (uint8_t)sym); continue; }
        if (sym == 256) return;
        sym -= 257;
        if (sym >= 29) { s->err = 1; return; }
        unsigned len = lbase[sym] + getbits(s, lext[sym]);
        int d = decode(s, dist);
        if (d < 0 || d >= 30) { s->err = 1; return; }
        size_t back = dbase[d] + getbits(s, dext[d]);
        if (back > s->n) { s->err = 1; return; }
        while (len-- && !s->err) put(s, s->out[s->n - back]);
        if (s->err) return;
    }
}

static int inflate_raw(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
    inf s = {in, in + inlen, 0, 0, 0, out, 0, outlen};
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    int last;
    do {
        last = (int)getbits(&s, 1);
        int type = (int)getbits(&s, 2);
        huff lit, dist;
        uint8_t len[320];
        if (type == 0) {
            s.bitbuf = 0;
            s.nbits = 0;
            if (s.end - s.in < 4) return -1;
            unsigned n = s.in[0] | s.in[1] << 8;
            s.in += 4;
            if ((size_t)(s.end - s.in) < n) return -1;
            while (n--) put(&s, *s.in++);
        } else if (type == 1) {
            int i = 0;
            for (; i < 144; i++) len[i] = 8;
            for (; i < 256; i++) len[i] = 9;
            for (; i < 280; i++) len[i] = 7;
            for (; i < 288; i++) len[i] = 8;
            build(&lit, len, 288);
            for (i = 0; i < 30; i++) len[i] = 5;
            build(&dist, len, 30);
            codes(&s, &lit, &dist);
        } else if (type == 2) {
            int nlen = (int)getbits(&s, 5) + 257, ndist = (int)getbits(&s, 5) + 1, ncode = (int)getbits(&s, 4) + 4;
            memset(len, 0, 19);
            for (int i = 0; i < ncode; i++) len[order[i]] = (uint8_t)getbits(&s, 3);
            huff cl;
            build(&cl, len, 19);
            for (int i = 0; i < nlen + ndist && !s.err;) {
                int sym = decode(&s, &cl), rep = 0;
                uint8_t v = 0;
                if (sym < 0) return -1;
                if (sym < 16) { len[i++] = (uint8_t)sym; continue; }
                if (sym == 16) { if (!i) return -1; v = len[i - 1]; rep = 3 + (int)getbits(&s, 2); }
                else if (sym == 17) rep = 3 + (int)getbits(&s, 3);
                else rep = 11 + (int)getbits(&s, 7);
                if (i + rep > nlen + ndist) return -1;
                while (rep--) len[i++] = v;
            }
            build(&lit, len, nlen);
            build(&dist, len + nlen, ndist);
            codes(&s, &lit, &dist);
        } else return -1;
        if (s.err) return -1;
    } while (!last);
    return s.n == outlen ? 0 : -1;
}

// ---- POD5 ----

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint8_t *disc_pod_read(const char *pod, const char *name, size_t *len)
{
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", dvd_root ? dvd_root : ".", pod);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    uint8_t h[0x170], *idx = 0, *names = 0, *out = 0;
    if (fread(h, 1, sizeof h, f) != sizeof h || memcmp(h, "POD5", 4)) goto done;
    uint32_t count = le32(h + 0x58), ioff = le32(h + 0x108), nsize = le32(h + 0x110);
    if (count > 100000 || nsize > (64u << 20)) goto done;
    idx = malloc((size_t)count * 28);
    names = malloc(nsize + 1);
    if (!idx || !names || fseek(f, (long)ioff, SEEK_SET) || fread(idx, 28, count, f) != count || fread(names, 1, nsize, f) != nsize) goto done;
    names[nsize] = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = idx + 28 * i;
        uint32_t no = le32(e), csize = le32(e + 4), off = le32(e + 8), usize = le32(e + 12), level = le32(e + 16);
        if (no >= nsize || strcasecmp((const char *)names + no, name)) continue;
        uint8_t *raw = malloc(csize);
        out = malloc(usize ? usize : 1);
        if (!raw || !out || fseek(f, (long)off, SEEK_SET) || fread(raw, 1, csize, f) != csize) { free(raw); free(out); out = 0; break; }
        if (!level || csize == usize) memcpy(out, raw, usize);
        else if (csize < 2 || (raw[0] & 15) != 8 || inflate_raw(raw + 2, csize - 2, out, usize)) { free(out); out = 0; }
        free(raw);
        if (out) *len = usize;
        break;
    }
done:
    free(idx);
    free(names);
    fclose(f);
    return out;
}

// ---- textures ----

static void rgb565(uint16_t c, uint8_t *o)
{
    int r = c >> 11, g = c >> 5 & 63, b = c & 31;
    o[0] = (uint8_t)(r << 3 | r >> 2); o[1] = (uint8_t)(g << 2 | g >> 4); o[2] = (uint8_t)(b << 3 | b >> 2); o[3] = 255;
}

// Top level of a Wii .tex: 0x34-byte header, format 17 (GX RGBA8) or 11 (GX CMPR).
uint8_t *disc_tex_rgba(const uint8_t *t, size_t n, int *pw, int *ph)
{
    if (n < 0x34) return 0;
    uint32_t fmt = le32(t + 0x18), w = le32(t + 0x1C), h = le32(t + 0x20);
    if (!w || !h || w > 4096 || h > 4096) return 0;
    size_t need = fmt == 17 ? (size_t)((w + 3) & ~3u) * ((h + 3) & ~3u) * 4 : fmt == 11 ? (size_t)((w + 7) & ~7u) * ((h + 7) & ~7u) / 2 : 0;
    if (!need || n < 0x34 + need) return 0;
    uint8_t *px = calloc((size_t)w * h, 4);
    if (!px) return 0;
    const uint8_t *d = t + 0x34;
    if (fmt == 17) {
        for (uint32_t ty = 0; ty < h; ty += 4)
            for (uint32_t tx = 0; tx < w; tx += 4, d += 64)
                for (int i = 0; i < 16; i++) {
                    uint32_t x = tx + (i & 3), y = ty + (i >> 2);
                    if (x >= w || y >= h) continue;
                    uint8_t *o = px + 4 * ((size_t)y * w + x);
                    o[0] = d[2 * i + 1]; o[1] = d[32 + 2 * i]; o[2] = d[33 + 2 * i]; o[3] = d[2 * i];
                }
    } else {
        for (uint32_t ty = 0; ty < h; ty += 8)
            for (uint32_t tx = 0; tx < w; tx += 8)
                for (int sub = 0; sub < 4; sub++, d += 8) {
                    uint16_t c0 = (uint16_t)(d[0] << 8 | d[1]), c1 = (uint16_t)(d[2] << 8 | d[3]);
                    uint32_t bits = (uint32_t)d[4] << 24 | d[5] << 16 | d[6] << 8 | d[7];
                    uint8_t pal[4][4];
                    rgb565(c0, pal[0]);
                    rgb565(c1, pal[1]);
                    for (int k = 0; k < 3; k++) {
                        if (c0 > c1) {
                            pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k]) / 3);
                            pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k]) / 3);
                        } else {
                            pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2);
                            pal[3][k] = 0;
                        }
                    }
                    pal[2][3] = 255;
                    pal[3][3] = c0 > c1 ? 255 : 0;
                    for (int i = 0; i < 16; i++) {
                        uint32_t x = tx + (sub & 1) * 4 + (i & 3), y = ty + (sub >> 1) * 4 + (i >> 2);
                        if (x < w && y < h) memcpy(px + 4 * ((size_t)y * w + x), pal[bits >> (30 - 2 * i) & 3], 4);
                    }
                }
    }
    *pw = (int)w;
    *ph = (int)h;
    return px;
}

// ---- .fnt v3: one line per glyph "b0,b1,b2,b3, 0, x,y, w,h, top" (UTF-8 bytes in hex) ----

int disc_fnt_parse(const uint8_t *t, size_t n, disc_glyph *g, int max, int *line_h)
{
    char *s = malloc(n + 1);
    if (!s) return 0;
    memcpy(s, t, n);
    s[n] = 0;
    int count = 0, hdr = 0;
    *line_h = 0;
    for (char *l = strtok(s, "\r\n"); l; l = strtok(0, "\r\n")) {
        if (l[0] == '/' || !l[0]) continue;
        unsigned b[4];
        int v[6];
        if (hdr < 3) {
            // version, then the metrics line, then the glyph count
            int sp, lh;
            if (hdr == 1 && sscanf(l, "%d,%d", &sp, &lh) == 2) *line_h = lh;
            hdr++;
            continue;
        }
        if (count >= max || sscanf(l, "%x,%x,%x,%x, %d, %d,%d, %d,%d, %d", &b[0], &b[1], &b[2], &b[3], &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 10)
            continue;
        unsigned cp;
        if (b[0] < 0x80) cp = b[0];
        else if ((b[0] & 0xE0) == 0xC0) cp = (b[0] & 31) << 6 | (b[1] & 63);
        else if ((b[0] & 0xF0) == 0xE0) cp = (b[0] & 15) << 12 | (b[1] & 63) << 6 | (b[2] & 63);
        else continue;
        g[count++] = (disc_glyph){cp, v[1], v[2], v[3], v[4], v[5]};
    }
    free(s);
    return count;
}
