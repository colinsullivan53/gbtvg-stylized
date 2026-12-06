// game_aspect.c: Hor+ projection when the picture is wider than 16:9 ([graphics] aspect = window)
// SPDX-License-Identifier: GPL-3.0-or-later
// The orig_ copies must count entries like the lifted bodies, or the interrupt timing shifts.
#define PPC_POLL 1
#include <stdlib.h>
#include "rt.h"
#include "funcs.h"
#include "gfx_layout.h"

#define VP_RECT 0x80767480u         // r13-0x5920: stored viewport x0, y0, x1, y1 (floats)
#define FRAME_W 0x80765364u         // r13-0x7A3C
#define RT_FLAGS 0x807675A0u        // r13-0x5800 .. -0x57F4: render-to-texture flags
#define NEAR_FAR 0x80767520u        // r13-0x5880: near, far of the current projection

static int in_persp;

// A view of the full frame width, not a render-to-texture pass.
static int main_view(uint8_t *mem)
{
    for (uint32_t i = 0; i < 4; i++)
        if (ppc_ld32(mem, RT_FLAGS + 4 * i)) return 0;
    float x0 = ppc_u2f(ppc_ld32(mem, VP_RECT)), x1 = ppc_u2f(ppc_ld32(mem, VP_RECT + 8));
    return x0 == 0 && x1 == (float)(int32_t)ppc_ld32(mem, FRAME_W);
}

// BEGIN ORIG 8007124c 800712e0
// END ORIG

// Perspective from a lens 0x8007124C gives its scales to 0x800712E0. A restore of saved scales calls 0x800712E0 alone.
void fn_8007124c(ppc_ctx *ctx, uint8_t *mem)
{
    in_persp++;
    orig_8007124c(ctx, mem);
    in_persp--;
}

// Projection scales 0x800712E0: f1 x, f2 y, as cot of the half angles. A wider picture than 16:9 gets more width,
// a narrower one more height, so the 16:9 view is always inside.
void fn_800712e0(ppc_ctx *ctx, uint8_t *mem)
{
    static int log = -1;
    static unsigned nlog;
    double a = in_persp ? gfx_aspect_fill() : 0, n = 16.0 / 9.0;
    int mv = in_persp && main_view(mem);
    if (a > 0 && mv) {
        if (a > n) PS0(1) = PS1(1) = PS0(1) * (n / a);
        else PS0(2) = PS1(2) = PS0(2) * (a / n);
    }
    if (log < 0) log = getenv("GBWII_ASPECT_LOG") != 0;
    if (log && mv && nlog++ % 300 == 0)
        printf("aspect: fill %.3f scale x %.4f y %.4f near %g far %g\n", a, PS0(1), PS0(2),
               (double)ppc_u2f(ppc_ld32(mem, NEAR_FAR)), (double)ppc_u2f(ppc_ld32(mem, NEAR_FAR + 4)));
    orig_800712e0(ctx, mem);
}
