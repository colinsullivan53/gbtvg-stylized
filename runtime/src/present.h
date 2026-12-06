// present.h: hands each finished XFB frame to the host window, when one is open
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PRESENT_H
#define PRESENT_H
#include <stddef.h>
#include <stdint.h>

// rgba is the EFB (4 bytes per pixel, stride in pixels); x0..h is the XFB copy rectangle.
typedef void (*gfx_present_fn)(const uint8_t *rgba, int stride, int x0, int y0, int w, int h);
extern gfx_present_fn gfx_present_hook;
void gfx_present_frame(const uint8_t *rgba, int stride, int x0, int y0, int w, int h);

#ifdef _WIN32
int plat_win32_start(void);
void *plat_win32_hwnd(void);
void plat_win32_gl(void);       // the GL render thread presents from now on; WM_PAINT stops drawing
void plat_win32_frame(void);    // counts one presented frame for the title bar
#endif

#endif
