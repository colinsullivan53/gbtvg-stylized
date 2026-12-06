// gfx_int.h: draw state and CPU vertex code that gfx_soft.c shares with the GL backend in gfx_gl.c
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GFX_INT_H
#define GFX_INT_H
#include "gfx.h"

#define EFB_W 640
#define EFB_H 528
#define MAXLEV 11

struct tex_ent;

// Per-draw decoded state.
typedef struct {
    int nstages, ntexgen, ncol;
    uint32_t cenv[16], aenv[16];
    int tmap[16], tcoord[16], ten[16], rsel[16], kc[16], ka[16];
    uint8_t rswap[16][4], tswap[16][4];
    const struct tex_ent *tex[8];
    int used[8];                    // map read by a stage or an indirect lookup
    uint32_t nlev[8];
    int wrap_s[8], wrap_t[8], magl[8], minl[8], mip[8], mipl[8];
    float lbias[8], lmin[8], lmax[8];
    int needlod[8];                 // texcoord needs screen derivatives for mip selection
    int reg[4][4], kon[4][4];
    int ac0, ac1, alogic, aref0, aref1;
    int zen, zfunc, zupd, zearly, efmt;
    int blend, bsrc, bdst, bsub, cupd, aupd, logic, lop, kalpha;
    int fsel, fproj, fbmag, fbsh, fcol[3];
    float fa, fc;
    int sx0, sy0, sx1, sy1;
    float cscale[8][2];             // SU texcoord scale: texels per normalized unit
    uint32_t indcmd[16];
    int nind, iref_map[4], iref_coord[4], ind_ss[4][2];
    float imtx[3][2][3];            // indirect matrices with the scale exponent folded in
} drawst;

// Screen vertex: colours and texcoords are premultiplied by iw for perspective-correct interpolation.
typedef struct { float sx, sy, sz, iw; float c[2][4]; float t[8][3]; } sv;
typedef void (*gfx_tri_fn)(void *u, const sv *a, const sv *b, const sv *c);

// EFB copy parameters from BP 0x49..0x54 and the copy command.
typedef struct {
    int x0, y0, w, h, cw, ch, fmt, half, efmt, depth, inten, filt, ctop, cbot, tap[3];
    int bw, bh, bpp, tiles_x, tiles_y;
    uint32_t dst, stride, tbytes;
} gfx_copyinfo;

void gfx_setup(const gx_state *st, drawst *ds, int load_tex);
void gfx_geom(const gx_state *st, const gx_draw *d, gfx_tri_fn tri, void *u);
int gfx_frame_active(void);
int gfx_frame_dumped(void);
const char *gfx_frame_dir(void);
int gfx_png_write(const char *path, const uint8_t *rgb, int w, int h);
int gfx_copy_parse(const gx_state *st, uint32_t v, gfx_copyinfo *c);
void gfx_copy_encode(int fmt, uint8_t *tile, int i, const int px[4]);

// gfx_gl.c, called by gfx_soft.c when the backend is gl or both
void gl_draw(const gx_state *st, const gx_draw *d);
void gl_copy(const gx_state *st, uint32_t v);
void gl_xfb(int x0, int y0, int w, int h, int dumped, int show);
void gl_clear(const gx_state *st);
void gl_tex_flush(void);
uint64_t gfx_hash_mem(const uint8_t *p, size_t n);   // the texture cache hash; finds the controller atlas

#endif
