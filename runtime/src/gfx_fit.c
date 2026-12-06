// gfx_fit.c: the picture rectangle inside a window of any shape, at 4:3, 16:9 or the window shape
// SPDX-License-Identifier: GPL-3.0-or-later
#include "gfx.h"
#include "gfx_layout.h"

void gfx_fit_rect(int ww, int wh, int wide, int r[4])
{
    r[0] = r[1] = 0;
    r[2] = ww;
    r[3] = wh;
    if (ww <= 0 || wh <= 0) return;
    // [graphics] aspect = window: the picture takes the window shape, within 4:3 to 4:1
    double fa = wide && gfx_aspect_window(ww, wh) ? gfx_aspect_fill() : 0, a = (double)ww / wh;
    if (fa > 0 && a > fa) {
        r[2] = (int)(wh * fa + 0.5);
        r[0] = (ww - r[2]) / 2;
    } else if (fa > 0 && a < fa) {
        r[3] = (int)(ww / fa + 0.5);
        r[1] = (wh - r[3]) / 2;
    }
    if (fa > 0) return;
    int an = wide ? 16 : 4, ad = wide ? 9 : 3;
    long long d = (long long)ww * ad - (long long)wh * an;
    // within 1 % of the shape (1366x768 for 16:9) the picture fills the window: no 1-pixel bars
    if (d * 100 <= (long long)wh * an && -d * 100 <= (long long)wh * an) return;
    if (d > 0) {
        r[2] = (int)(((long long)wh * an * 2 + ad) / (2 * ad));
        r[0] = (ww - r[2]) / 2;
    } else {
        r[3] = (int)(((long long)ww * ad * 2 + an) / (2 * an));
        r[1] = (wh - r[3]) / 2;
    }
}
