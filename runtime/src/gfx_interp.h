// gfx_interp.h: frame interpolation: the GL render thread draws the last guest frame again with blended matrices
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GFX_INTERP_H
#define GFX_INTERP_H
#include <stddef.h>
#include <stdint.h>

// The XF block of a raw draw, as gfx_gl.c sends it: 184 rows of XF memory, 24 rows of XF registers, one info row.
#define GI_XM_ROWS 184
#define GI_XR_ROWS 24
#define GI_XUBO_BYTES ((GI_XM_ROWS + GI_XR_ROWS + 1) * 16)

typedef struct {
    uint64_t key;       // same object in two frames: position array base or vertex bytes, counts, layout
    int raw;            // GPU-transformed vertices with an XF block
    int pn;             // position matrix row of all vertices, -1 when each vertex has its own
    const void *x;      // the XF block that the draw uses (raw only)
} gi_drawinfo;

// Settings side (any thread). On: [graphics] interpolation or GBWII_INTERP.
int gi_wanted(void);
// The guest frame rate that the game patch sets: 30 while interpolation is on outside deterministic mode.
int gi_guest_cap(int cap);

// Render thread only.
void gi_reset(void);
void gi_record(uint32_t type, const void *hdr, size_t hlen, const void *data, size_t dlen, const gi_drawinfo *di);
// End of a guest frame at host time now. 1 when a pair of frames is ready to replay.
int gi_frame_end(uint64_t now, int frame_ok);
int gi_ready(void);
// 1 when a replay is due; else *wait_ns is the time to the next one (0 when none is planned).
int gi_due(uint64_t now, uint64_t *wait_ns);
float gi_phase(uint64_t now);
uint64_t gi_period(void);
double gi_frame_ns(void);      // guest frame time, smoothed
// The replay frame, entry by entry. draw is the draw index or -1.
int gi_count(void);
uint32_t gi_entry(int i, const void **hdr, size_t *hlen, const void **data, size_t *dlen, int *draw);
// XF block for draw i of the replay at t: cur is its own block; returns cur or out (blended).
const void *gi_draw_x(int i, const void *cur, float t, void *out);
void gi_presented(uint64_t now, uint64_t cpu_ns, int forced);
void gi_gpu_ns(uint64_t ns);
// Frames to dump (GBWII_INTERP_DUMP=FROM,TO[,STEP]): 1 when guest frame n is one of them.
int gi_dump_frame(uint64_t n);

// The interp: line after each perf: line.
void gi_perf_text(char *b, size_t n);

#endif
