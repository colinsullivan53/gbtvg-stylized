// gfx_texpack.c: texture pack loader and dumper, keyed by Dolphin-style names
// SPDX-License-Identifier: GPL-3.0-or-later
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include "gfx_texpack.h"
#include "settings.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../third_party/stb/stb_image_write.h"
#pragma GCC diagnostic pop
// The implementation lives in game_prompts.c (PNG only).
extern unsigned char *stbi_load(const char *filename, int *x, int *y, int *comp, int req_comp);
extern void stbi_image_free(void *p);

#define MAX_SCALE 8

static int state = -1;      // -1 not read yet, 0 off, 1 on
static char pack_dir[300], dump_dir[300];

// Keys already handled in this run: dumped, or looked up and found missing.
static uint64_t *seen;
static size_t seen_cap, seen_n;

static uint64_t key_id(const char *k) { return texpack_fnv(0xCBF29CE484222325ull, (const uint8_t *)k, strlen(k)) | 1; }

static int seen_has(uint64_t id)
{
    if (!seen_cap) return 0;
    for (size_t i = id % seen_cap; seen[i]; i = (i + 1) % seen_cap)
        if (seen[i] == id) return 1;
    return 0;
}

static void seen_add(uint64_t id)
{
    if ((seen_n + 1) * 2 > seen_cap) {
        size_t nc = seen_cap ? seen_cap * 2 : 1024;
        uint64_t *ns = calloc(nc, sizeof *ns);
        if (!ns) return;
        for (size_t i = 0; i < seen_cap; i++)
            if (seen[i]) { size_t j = seen[i] % nc; while (ns[j]) j = (j + 1) % nc; ns[j] = seen[i]; }
        free(seen);
        seen = ns;
        seen_cap = nc;
    }
    size_t j = id % seen_cap;
    while (seen[j]) j = (j + 1) % seen_cap;
    seen[j] = id;
    seen_n++;
}

static void make_dir(const char *path)
{
    char t[320];
    snprintf(t, sizeof t, "%s", path);
    for (char *p = t + 1; ; p++) {
        char c = *p;
        if (c == '/' || c == '\\' || !c) {
            *p = 0;
#ifdef _WIN32
            CreateDirectoryA(t, 0);
#else
            mkdir(t, 0755);
#endif
            if (!c) break;
            *p = c;
        }
    }
}

int gfx_texpack_on(void)
{
    if (state >= 0) return state;
    snprintf(pack_dir, sizeof pack_dir, "%s", settings.texture_pack);
    snprintf(dump_dir, sizeof dump_dir, "%s", settings.texture_dump);
    if (dump_dir[0]) make_dir(dump_dir);
    state = pack_dir[0] || dump_dir[0];
    if (state) printf("texpack: pack '%s', dump '%s'\n", pack_dir, dump_dir);
    return state;
}

// Bilinear resample, RGBA8.
static uint8_t *resize(const uint8_t *s, int sw, int sh, int dw, int dh)
{
    uint8_t *d = malloc((size_t)dw * dh * 4);
    if (!d) return NULL;
    for (int y = 0; y < dh; y++) {
        float fy = (y + 0.5f) * sh / dh - 0.5f;
        int y0 = (int)floorf(fy);
        float ty = fy - y0;
        int ya = y0 < 0 ? 0 : y0, yb = y0 + 1 >= sh ? sh - 1 : y0 + 1;
        for (int x = 0; x < dw; x++) {
            float fx = (x + 0.5f) * sw / dw - 0.5f;
            int x0 = (int)floorf(fx);
            float tx = fx - x0;
            int xa = x0 < 0 ? 0 : x0, xb = x0 + 1 >= sw ? sw - 1 : x0 + 1;
            for (int c = 0; c < 4; c++) {
                float v = (s[((size_t)ya * sw + xa) * 4 + c] * (1 - tx) + s[((size_t)ya * sw + xb) * 4 + c] * tx) * (1 - ty) +
                          (s[((size_t)yb * sw + xa) * 4 + c] * (1 - tx) + s[((size_t)yb * sw + xb) * 4 + c] * tx) * ty;
                d[((size_t)y * dw + x) * 4 + c] = (uint8_t)(v + 0.5f);
            }
        }
    }
    return d;
}

uint8_t *gfx_texpack_replace(const uint8_t *raw, size_t raw_len, uint32_t fmt, uint32_t w, uint32_t h, uint32_t nlev,
                             const uint8_t *tlut, size_t tlut_len, int *scale, size_t *npx)
{
    if (!gfx_texpack_on() || !pack_dir[0] || !w || !h) return NULL;
    char key[64], path[400];
    texpack_key(key, sizeof key, fmt, w, h, raw, raw_len, tlut, tlut_len);
    uint64_t id = key_id(key);
    if (seen_has(id)) return NULL;
    snprintf(path, sizeof path, "%s/%s.png", pack_dir, key);
    int iw, ih, comp;
    uint8_t *img = stbi_load(path, &iw, &ih, &comp, 4);
    if (!img) { seen_add(id); return NULL; }
    int s = (int)lroundf((float)iw / (float)w);
    s = s < 1 ? 1 : s > MAX_SCALE ? MAX_SCALE : s;
    if (llabs((long long)iw * h - (long long)ih * w) * 50 > (long long)iw * h) {
        printf("texpack: %s ignored, aspect %dx%d differs from %ux%u\n", key, iw, ih, w, h);
        stbi_image_free(img);
        seen_add(id);
        return NULL;
    }
    int bw = (int)w * s, bh = (int)h * s;
    uint8_t *base = img;
    if (iw != bw || ih != bh) base = resize(img, iw, ih, bw, bh);
    if (img != base) stbi_image_free(img);
    if (!base) return NULL;
    size_t total = 0;
    for (uint32_t l = 0; l < nlev; l++) total += (size_t)((bw >> l) ? (bw >> l) : 1) * ((bh >> l) ? (bh >> l) : 1);
    uint8_t *out = malloc(total * 4);
    if (!out) { if (base == img) stbi_image_free(base); else free(base); return NULL; }
    memcpy(out, base, (size_t)bw * bh * 4);
    if (base == img) stbi_image_free(base); else free(base);
    // box-filtered mip chain at the scaled size, as the shader indexes it
    const uint8_t *prev = out;
    uint8_t *cur = out + (size_t)bw * bh * 4;
    int pw = bw, ph = bh;
    for (uint32_t l = 1; l < nlev; l++) {
        int cw = (bw >> l) ? (bw >> l) : 1, ch = (bh >> l) ? (bh >> l) : 1;
        for (int y = 0; y < ch; y++)
            for (int x = 0; x < cw; x++) {
                int x0 = x * 2 < pw ? x * 2 : pw - 1, x1 = x * 2 + 1 < pw ? x * 2 + 1 : pw - 1;
                int y0 = y * 2 < ph ? y * 2 : ph - 1, y1 = y * 2 + 1 < ph ? y * 2 + 1 : ph - 1;
                for (int c = 0; c < 4; c++)
                    cur[((size_t)y * cw + x) * 4 + c] = (uint8_t)((prev[((size_t)y0 * pw + x0) * 4 + c] + prev[((size_t)y0 * pw + x1) * 4 + c] +
                                                                  prev[((size_t)y1 * pw + x0) * 4 + c] + prev[((size_t)y1 * pw + x1) * 4 + c] + 2) >> 2);
            }
        prev = cur;
        cur += (size_t)cw * ch * 4;
        pw = cw;
        ph = ch;
    }
    printf("texpack: %s replaced, %dx%d (x%d)\n", key, iw, ih, s);
    *scale = s;
    *npx = total;
    return out;
}

void gfx_texpack_dump(const uint8_t *rgba, const uint8_t *raw, size_t raw_len, uint32_t fmt, uint32_t w, uint32_t h,
                      const uint8_t *tlut, size_t tlut_len)
{
    if (!gfx_texpack_on() || !dump_dir[0]) return;
    char key[64], path[400];
    texpack_key(key, sizeof key, fmt, w, h, raw, raw_len, tlut, tlut_len);
    // the dump set and the replace set share the table, so the dump key gets a different id
    uint64_t id = key_id(key) ^ 2;
    if (seen_has(id)) return;
    seen_add(id);
    snprintf(path, sizeof path, "%s/%s.png", dump_dir, key);
    FILE *f = fopen(path, "rb");
    if (f) { fclose(f); return; }
    if (!stbi_write_png(path, (int)w, (int)h, 4, rgba, (int)w * 4)) printf("texpack: cannot write %s\n", path);
}
