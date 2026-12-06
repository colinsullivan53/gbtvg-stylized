// gfx_layout.h: screen layout of each draw for the widescreen 2D fix and the per-player view of a split screen
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GFX_LAYOUT_H
#define GFX_LAYOUT_H
#include "gfx_int.h"

int gfx_ws_hud(void);         // setting: 2D keeps its shape when the game is in 16:9
int gfx_view_player(void);    // the half that fills the frame in a 2-view split: 0 top, 1 bottom, -1 both halves
int gfx_view_sim(void);       // the guest draws split views at full-frame aspect; equal on all peers of a session

// Picture shape. gfx_fit_rect gives the window size; the guest projection and the 2D mapping read the result.
int gfx_aspect_window(int w, int h);   // 0: not the picture's window (headless script input)
double gfx_aspect_fill(void);   // window shape with [graphics] aspect = window, else 0 (stock 16:9)
double gfx_aspect(void);        // display aspect of the 640x480 picture
void gfx_lay_bars(uint8_t *soft_efb, int gl);   // at the XFB copy: black bars beside a 4:3 menu
void gl_fill_black(int x, int y, int w, int h); // gfx_gl.c: EFB rectangle to black

// The renderers call these on the guest thread. gfx_lay_begin runs once per draw, before both renderers.
void gfx_lay_begin(const gx_state *st, const gx_draw *d);
int gfx_lay_skip(void);
int gfx_lay_cpu(void);                    // the draw needs CPU vertices: each 2D element has its own mapping
int gfx_lay_affine(float m[4]);           // whole draw: x' = m0 x + m1, y' = m2 y + m3; 0 when unchanged
void gfx_lay_scissor(drawst *ds);
void gfx_lay_geom(const gx_state *st, const gx_draw *d, gfx_tri_fn tri, void *u);   // gfx_geom with the mapping
void gfx_lay_frame_end(void);             // at each XFB copy
void gfx_lay_copy(uint32_t dst, int w, int h);   // at each EFB copy to a texture

// GL: a planned 2D draw is held back and mapped by the groups of the current frame, see gfx_lay_regroup
int gfx_lay_planned(void);
int gfx_lay_ncomp(void);
void gfx_lay_comp_box(int i, float b[4]);
int gfx_lay_comp_of(const sv *a, const sv *b, const sv *c);
int gfx_lay_scissor_small(const drawst *ds);
void gfx_lay_map_sc(const float m[4], int sc[4]);
void gfx_lay_regroup(int n, const float (*box)[4], float (*m)[4]);

#endif
