// lskin.c: dark theme for gblaunch: palette, DPI-scaled fonts, anti-aliased shapes (GDI+ flat API)
// SPDX-License-Identifier: GPL-3.0-or-later
#include "lskin.h"
#include <wchar.h>

// mingw ships the GDI+ import library but only C++ headers, so the flat calls are declared here.
typedef struct { UINT32 version; void *debug_cb; BOOL no_thread; BOOL no_codecs; } gp_start;
typedef struct { float x, y; } gp_pt;
typedef void gp;
int WINAPI GdiplusStartup(ULONG_PTR *tok, const gp_start *in, void *out);
int WINAPI GdipCreateFromHDC(HDC dc, gp **g);
int WINAPI GdipDeleteGraphics(gp *g);
int WINAPI GdipSetSmoothingMode(gp *g, int mode);
int WINAPI GdipSetPixelOffsetMode(gp *g, int mode);
int WINAPI GdipCreateSolidFill(DWORD argb, gp **b);
int WINAPI GdipCreateLineBrush(const gp_pt *a, const gp_pt *b, DWORD ca, DWORD cb, int wrap, gp **br);
int WINAPI GdipDeleteBrush(gp *b);
int WINAPI GdipCreatePen1(DWORD argb, float w, int unit, gp **p);
int WINAPI GdipDeletePen(gp *p);
int WINAPI GdipCreatePath(int fill, gp **p);
int WINAPI GdipDeletePath(gp *p);
int WINAPI GdipAddPathArc(gp *p, float x, float y, float w, float h, float start, float sweep);
int WINAPI GdipAddPathPolygon(gp *p, const gp_pt *pts, int n);
int WINAPI GdipClosePathFigure(gp *p);
int WINAPI GdipFillPath(gp *g, gp *b, gp *p);
int WINAPI GdipDrawPath(gp *g, gp *pen, gp *p);
int WINAPI GdipFillEllipse(gp *g, gp *b, float x, float y, float w, float h);
int WINAPI GdipFillRectangle(gp *g, gp *b, float x, float y, float w, float h);
int WINAPI GdipDrawLines(gp *g, gp *pen, const gp_pt *pts, int n);
int WINAPI GdipSetPenLineJoin(gp *pen, int join);
int WINAPI GdipSetPenStartCap(gp *pen, int cap);
int WINAPI GdipSetPenEndCap(gp *pen, int cap);

static int g_ok, g_dpi = 96;
static HFONT g_fonts[SKF_N];
static wchar_t g_face[LF_FACESIZE] = L"Segoe UI", g_face_big[LF_FACESIZE] = L"Segoe UI";

static int CALLBACK font_found(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM lp)
{
    (void)lf; (void)tm; (void)type;
    *(int *)lp = 1;
    return 0;
}

static int has_face(const wchar_t *face)
{
    LOGFONTW lf = {0};
    int found = 0;
    HDC dc = GetDC(NULL);
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(lf.lfFaceName, face, LF_FACESIZE - 1);
    EnumFontFamiliesExW(dc, &lf, font_found, (LPARAM)&found, 0);
    ReleaseDC(NULL, dc);
    return found;
}

void sk_start(void)
{
    ULONG_PTR tok;
    gp_start in = { 1, NULL, FALSE, FALSE };
    g_ok = GdiplusStartup(&tok, &in, NULL) == 0;
    // Windows 11 has the Variable faces. Windows 10 falls back to Segoe UI.
    if (has_face(L"Segoe UI Variable Text"))
        wcscpy(g_face, L"Segoe UI Variable Text");
    if (has_face(L"Segoe UI Variable Display"))
        wcscpy(g_face_big, L"Segoe UI Variable Display");
}

int sk_px(int v) { return MulDiv(v, g_dpi, 96); }

HFONT sk_font(int f) { return g_fonts[f]; }

static HFONT make_font(const wchar_t *face, int px, int weight)
{
    return CreateFontW(-sk_px(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

void sk_set_dpi(int dpi)
{
    g_dpi = dpi > 0 ? dpi : 96;
    for (int i = 0; i < SKF_N; i++)
        if (g_fonts[i])
            DeleteObject(g_fonts[i]);
    g_fonts[SKF_BODY] = make_font(g_face, 13, FW_NORMAL);
    g_fonts[SKF_SEMI] = make_font(g_face, 13, FW_SEMIBOLD);
    g_fonts[SKF_HEAD] = make_font(g_face_big, 16, FW_SEMIBOLD);
    g_fonts[SKF_TITLE] = make_font(g_face_big, 26, FW_BOLD);
    g_fonts[SKF_PLAY] = make_font(g_face_big, 20, FW_BOLD);
    g_fonts[SKF_SMALL] = make_font(g_face, 12, FW_NORMAL);
}

static DWORD argb(COLORREF c, int a)
{
    return (DWORD)a << 24 | (DWORD)GetRValue(c) << 16 | (DWORD)GetGValue(c) << 8 | GetBValue(c);
}

COLORREF sk_blend(COLORREF a, COLORREF b, int t)
{
    return RGB(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * t / 256, GetGValue(a) + (GetGValue(b) - GetGValue(a)) * t / 256,
               GetBValue(a) + (GetBValue(b) - GetBValue(a)) * t / 256);
}

static gp *graphics(HDC dc)
{
    gp *g = NULL;
    if (!g_ok || GdipCreateFromHDC(dc, &g))
        return NULL;
    GdipSetSmoothingMode(g, 4);     // anti-alias
    GdipSetPixelOffsetMode(g, 4);   // half: pixel edges land on whole coordinates
    return g;
}

static gp *round_path(const RECT *r, float rad, float inset)
{
    gp *p = NULL;
    float x = r->left + inset, y = r->top + inset, w = r->right - r->left - 2 * inset, h = r->bottom - r->top - 2 * inset;
    float d = 2 * rad;
    if (d > w) d = w;
    if (d > h) d = h;
    GdipCreatePath(0, &p);
    if (d < 1) {
        gp_pt q[4] = { { x, y }, { x + w, y }, { x + w, y + h }, { x, y + h } };
        GdipAddPathPolygon(p, q, 4);
    } else {
        GdipAddPathArc(p, x, y, d, d, 180, 90);
        GdipAddPathArc(p, x + w - d, y, d, d, 270, 90);
        GdipAddPathArc(p, x + w - d, y + h - d, d, d, 0, 90);
        GdipAddPathArc(p, x, y + h - d, d, d, 90, 90);
    }
    GdipClosePathFigure(p);
    return p;
}

void sk_fill(HDC dc, const RECT *r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, r, b);
    DeleteObject(b);
}

void sk_round(HDC dc, const RECT *r, float rad, COLORREF fill, COLORREF line, float lw)
{
    gp *g = graphics(dc), *b = NULL, *p;
    if (!g) {
        sk_fill(dc, r, fill);
        return;
    }
    p = round_path(r, rad, 0);
    GdipCreateSolidFill(argb(fill, 255), &b);
    GdipFillPath(g, b, p);
    GdipDeleteBrush(b);
    GdipDeletePath(p);
    GdipDeleteGraphics(g);
    if (line != CLR_INVALID)
        sk_outline(dc, r, rad, line, lw);
}

void sk_outline(HDC dc, const RECT *r, float rad, COLORREF line, float lw)
{
    gp *g = graphics(dc), *pen = NULL, *p;
    if (!g)
        return;
    p = round_path(r, rad - lw / 2, lw / 2);
    GdipCreatePen1(argb(line, 255), lw, 2, &pen);
    GdipDrawPath(g, pen, p);
    GdipDeletePen(pen);
    GdipDeletePath(p);
    GdipDeleteGraphics(g);
}

void sk_grad(HDC dc, const RECT *r, COLORREF a, int aa, COLORREF b, int ab, int vertical)
{
    gp *g = graphics(dc), *br = NULL;
    if (!g) {
        sk_fill(dc, r, a);
        return;
    }
    // GDI+ wraps a gradient that ends exactly on the edge, so the points sit one pixel outside.
    gp_pt p0 = { r->left - 1.f, r->top - 1.f }, p1 = { vertical ? r->left - 1.f : r->right + 1.f,
                                                       vertical ? r->bottom + 1.f : r->top - 1.f };
    GdipCreateLineBrush(&p0, &p1, argb(a, aa), argb(b, ab), 0, &br);
    GdipFillRectangle(g, br, r->left, r->top, r->right - r->left, r->bottom - r->top);
    GdipDeleteBrush(br);
    GdipDeleteGraphics(g);
}

void sk_ellipse(HDC dc, float x, float y, float w, float h, COLORREF fill)
{
    gp *g = graphics(dc), *b = NULL;
    if (!g)
        return;
    GdipCreateSolidFill(argb(fill, 255), &b);
    GdipFillEllipse(g, b, x, y, w, h);
    GdipDeleteBrush(b);
    GdipDeleteGraphics(g);
}

void sk_triangle(HDC dc, float x, float y, float w, float h, COLORREF fill)
{
    gp *g = graphics(dc), *b = NULL, *p = NULL;
    if (!g)
        return;
    gp_pt q[3] = { { x, y }, { x + w, y + h / 2 }, { x, y + h } };
    GdipCreatePath(0, &p);
    GdipAddPathPolygon(p, q, 3);
    GdipCreateSolidFill(argb(fill, 255), &b);
    GdipFillPath(g, b, p);
    GdipDeleteBrush(b);
    GdipDeletePath(p);
    GdipDeleteGraphics(g);
}

void sk_chevron(HDC dc, float cx, float cy, float w, COLORREF c, float lw)
{
    gp *g = graphics(dc), *pen = NULL;
    if (!g)
        return;
    gp_pt q[3] = { { cx - w / 2, cy - w / 4 }, { cx, cy + w / 4 }, { cx + w / 2, cy - w / 4 } };
    GdipCreatePen1(argb(c, 255), lw, 2, &pen);
    GdipSetPenLineJoin(pen, 2);   // round
    GdipSetPenStartCap(pen, 2);
    GdipSetPenEndCap(pen, 2);
    GdipDrawLines(g, pen, q, 3);
    GdipDeletePen(pen);
    GdipDeleteGraphics(g);
}

void sk_text(HDC dc, int font, const wchar_t *s, RECT *r, COLORREF c, UINT fmt)
{
    HGDIOBJ old = SelectObject(dc, g_fonts[font]);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, s, -1, r, fmt | DT_NOPREFIX);
    SelectObject(dc, old);
}
