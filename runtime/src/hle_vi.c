// hle_vi.c: VI HLE: a 60 Hz host retrace drives the SDK retrace count, callbacks and wait queue
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include "rt.h"
#include "sched.h"
#include "gfx.h"
#include "mp_det.h"
#include "gfx_interp.h"

#define R13 0x8076CDA0u
#define VI_QUEUE (R13 - 0x3F00)
#define VI_COUNT (R13 - 0x3EDC)
#define VI_PRECB (R13 - 0x3F08)
#define VI_POSTCB (R13 - 0x3F0C)
#define TICKS_PER_FIELD (60750000ull / 60)

uint32_t vi_retrace_count, vi_xfb;
extern uint32_t gx_drawdone_count, gx_bp_count;
static uint64_t next_retrace;
static uint64_t frame_bytes_hist[8];

HLE(8038fc74)
{
    HLE_ENTER(8038fc74);
    wr32(R13 - 0x3F88, 1);
    wr32(VI_QUEUE, 0); wr32(VI_QUEUE + 4, 0);
    wr32(VI_COUNT, 0);
    wr32(VI_PRECB, 0); wr32(VI_POSTCB, 0);
    next_retrace = rt_ticks() + TICKS_PER_FIELD;
    printf("vi: VIInit\n");
}

NOP(8039073c, "VIConfigure")
NOP(80391174, "VIFlush")
NOP(803912f4, "VISetBlack")

HLE(80391288)
{
    HLE_ENTER(80391288);
    if (ctx->r[3] && !vi_xfb) printf("vi: first VISetNextFrameBuffer %08x\n", ctx->r[3]);
    vi_xfb = ctx->r[3];
}

// Host time per 60 fields: frames shown, renderer, idle wait. The rest is guest code.
// With GL, render is the guest-side part including wait, the time blocked on the render thread.
extern uint64_t gfx_gl_phase_ns[6];

static void perf_report(void)
{
    static uint64_t t0, g0, i0, x0, c0, l0, w0, p0[6], s0;
    uint64_t t = rt_host_ns(), p[6];
    char gpu[200];
    for (int i = 0; i < 6; i++) { p[i] = (gfx_gl_phase_ns[i] - p0[i]) / 1000000; p0[i] = gfx_gl_phase_ns[i]; }
    gfx_gl_perf_text(gpu, sizeof gpu);
    if (t0)
        printf("perf: %llu frames in %llu ms, render %llu ms, idle %llu ms, %llu guest calls, gl %llu ms, wait %llu ms"
               " (gl: stage %llu submit %llu tex %llu efb %llu read %llu xfb %llu%s)\n",
               (unsigned long long)(gfx_xfb_copies - x0), (unsigned long long)((t - t0) / 1000000),
               (unsigned long long)((gfx_ns - g0) / 1000000), (unsigned long long)((sched_idle_ns - i0) / 1000000),
               (unsigned long long)(rt_calls - c0), (unsigned long long)((gfx_gl_ns - l0) / 1000000),
               (unsigned long long)((gfx_gl_wait_ns - w0) / 1000000), (unsigned long long)p[0], (unsigned long long)p[1],
               (unsigned long long)p[2], (unsigned long long)p[3], (unsigned long long)p[4], (unsigned long long)p[5], gpu);
    if (t0) printf("cpu: %llu guest thread switches\n", (unsigned long long)(sched_switches - s0));
    if (t0 && gi_wanted()) { char it[300]; gi_perf_text(it, sizeof it); printf("%s\n", it); }
    s0 = sched_switches;
    t0 = t; g0 = gfx_ns; i0 = sched_idle_ns; x0 = gfx_xfb_copies; c0 = rt_calls; l0 = gfx_gl_ns; w0 = gfx_gl_wait_ns;
}

uint64_t vi_next_event(void) { return next_retrace; }
// Save state load (savestate.c).
void vi_set_next_event(uint64_t t) { next_retrace = t; }

void vi_tick(ppc_ctx *ctx, uint64_t now)
{
    if (!next_retrace || now < next_retrace) return;
    next_retrace += TICKS_PER_FIELD;
    if (next_retrace < now) next_retrace = now + TICKS_PER_FIELD;
    vi_retrace_count++;
    wr32(VI_COUNT, vi_retrace_count);
    mp_det_retrace(vi_retrace_count);
    frame_bytes_hist[vi_retrace_count & 7] = gx_fifo_frame_bytes;
    if (vi_retrace_count <= 5 || vi_retrace_count % 60 == 0)
        printf("vi: retrace %u, gx fifo %llu bytes this field, %llu total, draw-done %u, bp %u, %llu calls\n", vi_retrace_count,
               (unsigned long long)gx_fifo_frame_bytes, (unsigned long long)gx_fifo_bytes, gx_drawdone_count, gx_bp_count,
               (unsigned long long)rt_calls);
    gx_fifo_frame_bytes = 0;
    if (vi_retrace_count % 60 == 0) perf_report();
    uint32_t pre = rd32(VI_PRECB), post = rd32(VI_POSTCB);
    if (pre) guest_call(ctx, pre, vi_retrace_count, 0);
    if (post) guest_call(ctx, post, vi_retrace_count, 0);
    thread_wake(VI_QUEUE);
}
