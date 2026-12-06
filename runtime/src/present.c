// present.c: the frame hook that gfx_soft.c calls at each XFB copy; null in headless builds and in GL mode
// SPDX-License-Identifier: GPL-3.0-or-later
#include "present.h"

gfx_present_fn gfx_present_hook;

void gfx_present_frame(const uint8_t *rgba, int stride, int x0, int y0, int w, int h)
{
    if (gfx_present_hook) gfx_present_hook(rgba, stride, x0, y0, w, h);
}
