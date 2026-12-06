// gfx_texpack.h: texture pack loader and dumper, keyed by Dolphin-style names
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GFX_TEXPACK_H
#define GFX_TEXPACK_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif

// Key hash: FNV-1a 64 of the base level bytes, then of the TLUT bytes for palette formats.
static inline uint64_t texpack_fnv(uint64_t h, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

// Writes "tex1_<W>x<H>_<hash>_<fmt>" (no extension). fmt is the GX texture format number.
static inline void texpack_key(char *out, size_t cap, uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *raw,
                               size_t raw_len, const uint8_t *tlut, size_t tlut_len)
{
    uint64_t k = texpack_fnv(0xCBF29CE484222325ull, raw, raw_len);
    if (tlut_len) k = texpack_fnv(k, tlut, tlut_len);
    snprintf(out, cap, "tex1_%ux%u_%016llx_%u", w, h, (unsigned long long)k, fmt);
}

// 1 when texture_pack or texture_dump is set. Reads the settings on first call.
int gfx_texpack_on(void);
// RGBA8 chain of nlev levels at an integer scale, or NULL. Caller frees. raw is the base level.
uint8_t *gfx_texpack_replace(const uint8_t *raw, size_t raw_len, uint32_t fmt, uint32_t w, uint32_t h, uint32_t nlev,
                             const uint8_t *tlut, size_t tlut_len, int *scale, size_t *npx);
// Writes the decoded base level as <texture_dump>/<key>.png once per key.
void gfx_texpack_dump(const uint8_t *rgba, const uint8_t *raw, size_t raw_len, uint32_t fmt, uint32_t w, uint32_t h,
                      const uint8_t *tlut, size_t tlut_len);

#ifdef __cplusplus
}
#endif
#endif
