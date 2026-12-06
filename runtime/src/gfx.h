// gfx.h: entry points of the renderers that mmio.c feeds with decoded GX events
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GFX_H
#define GFX_H
#include <stddef.h>
#include <stdint.h>
#include "../../gx/gx_state.h"

extern unsigned gfx_dump_every, gfx_dump_max;
extern int gfx_cull;
extern int gfx_draw_every_frame;   // draw and present every XFB copy; PNGs still follow --dump-frames
extern uint64_t gfx_ns;            // host time spent in draws and EFB copies
extern uint64_t gfx_draws, gfx_tris, gfx_pixels, gfx_xfb_copies, gfx_tex_copies, gfx_dumped, gfx_skipped_prims;

enum { GFX_SOFT, GFX_GL, GFX_BOTH };   // both: soft and GL draw the same stream, for frame compares
extern int gfx_backend, gfx_scale;
extern uint64_t gfx_gl_ns, gfx_gl_wait_ns;   // render thread busy time, guest time blocked on it

void gfx_draw(const gx_state *st, const gx_draw *d);
void gfx_bp(const gx_state *st, uint8_t reg, uint32_t val);

// Starts the GL render thread on a window (Windows) or an EGL surfaceless context; 0 on success.
int gfx_gl_start(void *hwnd);
// ", gpu: ..." part of the perf line (GL timer queries); empty when GL does not run.
void gfx_gl_perf_text(char *b, size_t n);

// Picture rectangle {x, y, w, h} in a ww x wh window: 16:9 when wide, else 4:3, centred with bars.
// The rectangle is symmetric, so it holds for y down (input) and y up (GL).
void gfx_fit_rect(int ww, int wh, int wide, int r[4]);

// GX worker (mmio.c): 1 on the worker thread. gx_frame_mark runs once per game frame on the guest thread.
int gx_on_worker(void);
void gx_frame_mark(void);
void gx_lay_mark(int on);    // guest thread: gfx_lay_menu(on) at this point of the GX stream
int gx_guest_side(void);
void gx_guest_write_begin(void);    // worker: call before it writes guest memory
void gx_present_call(void (*fn)(void));
void gfx_lay_menu(int on);   // gfx_layout.c: 1 while a menu screen draws

#endif
