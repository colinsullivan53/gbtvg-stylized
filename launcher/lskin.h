// lskin.h: dark theme for gblaunch: palette, DPI-scaled fonts, anti-aliased shapes (GDI+ flat API)
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef LSKIN_H
#define LSKIN_H
#include <windows.h>

#define SK_BG         RGB(0x13, 0x14, 0x17)
#define SK_HEAD_TOP   RGB(0x22, 0x1C, 0x18)
#define SK_LINE       RGB(0x2A, 0x2D, 0x32)
#define SK_TEXT       RGB(0xEE, 0xEB, 0xE7)
#define SK_MUTED      RGB(0x9B, 0x9E, 0xA4)
#define SK_DIM        RGB(0x5E, 0x62, 0x68)
#define SK_ACCENT     RGB(0x7C, 0xD1, 0x2E)
#define SK_ACCENT_HI  RGB(0x96, 0xE8, 0x4A)
#define SK_ACCENT_LO  RGB(0x5E, 0xA8, 0x1C)
#define SK_ON_ACCENT  RGB(0x0C, 0x1A, 0x04)
#define SK_GOOD       RGB(0x8E, 0xD6, 0x5A)
#define SK_BUSY       RGB(0xF2, 0x7A, 0x2C)
#define SK_BTN        RGB(0x23, 0x26, 0x2B)
#define SK_BTN_HI     RGB(0x2D, 0x31, 0x37)
#define SK_BTN_LO     RGB(0x1A, 0x1C, 0x20)
#define SK_BTN_LINE   RGB(0x35, 0x39, 0x40)
#define SK_INPUT      RGB(0x1A, 0x1C, 0x20)
#define SK_RED        RGB(0xEF, 0x5B, 0x5B)

enum { SKF_BODY, SKF_SEMI, SKF_HEAD, SKF_TITLE, SKF_PLAY, SKF_SMALL, SKF_N };

void sk_start(void);
void sk_set_dpi(int dpi);           // remakes the fonts
int sk_px(int logical);             // logical 96 dpi pixels to device pixels
HFONT sk_font(int f);
// Shapes take device pixels. line == CLR_INVALID draws no outline.
void sk_round(HDC dc, const RECT *r, float rad, COLORREF fill, COLORREF line, float line_w);
void sk_outline(HDC dc, const RECT *r, float rad, COLORREF line, float line_w);
void sk_grad(HDC dc, const RECT *r, COLORREF a, int alpha_a, COLORREF b, int alpha_b, int vertical);
void sk_ellipse(HDC dc, float x, float y, float w, float h, COLORREF fill);
void sk_triangle(HDC dc, float x, float y, float w, float h, COLORREF fill);
void sk_chevron(HDC dc, float cx, float cy, float w, COLORREF c, float line_w);
void sk_fill(HDC dc, const RECT *r, COLORREF c);
void sk_text(HDC dc, int font, const wchar_t *s, RECT *r, COLORREF c, UINT fmt);
COLORREF sk_blend(COLORREF a, COLORREF b, int t256);

#endif
