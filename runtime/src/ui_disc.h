// ui_disc.h: menu assets read from the user's disc at run time
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef UI_DISC_H
#define UI_DISC_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct { unsigned cp; int x, y, w, h, top; } disc_glyph;

// One file of a POD archive in dvd_root, unpacked; malloc'd, NULL when missing.
uint8_t *disc_pod_read(const char *pod, const char *name, size_t *len);
// Top mip of a Wii .tex as RGBA8; malloc'd.
uint8_t *disc_tex_rgba(const uint8_t *tex, size_t n, int *w, int *h);
int disc_fnt_parse(const uint8_t *fnt, size_t n, disc_glyph *g, int max, int *line_h);

#ifdef __cplusplus
}
#endif
#endif
