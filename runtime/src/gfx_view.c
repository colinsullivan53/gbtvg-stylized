// gfx_view.c: per-player view: split views drawn at full-frame aspect, and aim to match, when gfx_view_sim() is on
// SPDX-License-Identifier: GPL-3.0-or-later
// The orig_ copies must count entries like the lifted bodies, or the interrupt timing shifts.
#define PPC_POLL 1
#include "rt.h"
#include "funcs.h"
#include "gfx_layout.h"

#define VIEW_COUNT 0x80768650u      // r13-0x4750
#define VP_RECT 0x80767480u         // r13-0x5920: stored viewport x0, y0, x1, y1 (floats)
#define FRAME_W 0x80765364u         // r13-0x7A3C
#define FRAME_H 0x80765368u         // r13-0x7A38
#define RT_FLAGS 0x807675A0u        // r13-0x5800 .. -0x57F4: render-to-texture flags

static float ldf(uint8_t *mem, uint32_t a) { return ppc_u2f(ppc_ld32(mem, a)); }

// The viewport is one half of a 2-view split, and no render target is bound.
static int split_half(uint8_t *mem)
{
    if (ppc_ld32(mem, VIEW_COUNT) != 2) return 0;
    for (uint32_t i = 0; i < 4; i++)
        if (ppc_ld32(mem, RT_FLAGS + 4 * i)) return 0;
    float x0 = ldf(mem, VP_RECT), y0 = ldf(mem, VP_RECT + 4), x1 = ldf(mem, VP_RECT + 8), y1 = ldf(mem, VP_RECT + 12);
    float w = (float)(int32_t)ppc_ld32(mem, FRAME_W), h = (float)(int32_t)ppc_ld32(mem, FRAME_H);
    return x0 == 0 && x1 == w && (y1 - y0) * 2 == h;
}

// BEGIN ORIG 80071afc 801b0c68
// END ORIG

// Effective projection aspect 0x80071AFC: a half gets the full-frame aspect, so it holds the whole view squashed 2:1.
void fn_80071afc(ppc_ctx *ctx, uint8_t *mem)
{
    orig_80071afc(ctx, mem);
    if (gfx_view_sim() && split_half(mem)) PS0(1) = PS1(1) = PS0(1) * 0.5;
}

// Aim FOV 0x801B0C68 doubles the aspect when viewCount is 2 (0x801B0D14). Its callees do not read viewCount,
// so it runs with 1 there; the write is the same on all peers.
void fn_801b0c68(ppc_ctx *ctx, uint8_t *mem)
{
    uint32_t vc = ppc_ld32(mem, VIEW_COUNT);
    if (!gfx_view_sim() || vc != 2) { orig_801b0c68(ctx, mem); return; }
    ppc_st32(mem, VIEW_COUNT, 1);
    orig_801b0c68(ctx, mem);
    ppc_st32(mem, VIEW_COUNT, vc);
}
