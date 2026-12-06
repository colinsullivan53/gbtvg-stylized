// platform_win32.c: the Win32 window, its message thread and the GDI present of each XFB copy (soft renderer)
// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef _WIN32
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "input_host.h"
#include "present.h"
#include "settings.h"
#include "ui.h"

#define WM_GB_CURSOR (WM_APP + 1)
#define WM_GB_FULLSCREEN (WM_APP + 2)

extern int gfx_draw_every_frame;

// The window thread owns the window. Guest threads only copy into buf under lock and invalidate.
static CRITICAL_SECTION lock;
static uint32_t buf[640 * 528];
static int fw, fh;
static volatile LONG frames;
static HWND win;
static HANDLE ready;
static int attached;
static volatile LONG gl_on;
static WINDOWPLACEMENT placement = { sizeof placement };
static int is_full;

struct mon_list { int n; HMONITOR h[16]; char name[16][64]; };

static BOOL CALLBACK mon_cb(HMONITOR h, HDC dc, LPRECT r, LPARAM lp)
{
    struct mon_list *m = (struct mon_list *)lp;
    MONITORINFOEXA mi;
    (void)dc; (void)r;
    mi.cbSize = sizeof mi;
    if (m->n >= 16 || !GetMonitorInfoA(h, (MONITORINFO *)&mi)) return TRUE;
    m->h[m->n] = h;
    snprintf(m->name[m->n], 64, "%d: %ldx%ld%s", m->n + 1, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
             mi.dwFlags & MONITORINFOF_PRIMARY ? " (primary)" : "");
    m->n++;
    return TRUE;
}

// Names for the settings screen, in EnumDisplayMonitors order. Any thread.
static int list_monitors(char (*names)[64], int max)
{
    struct mon_list m = { 0 };
    EnumDisplayMonitors(NULL, NULL, mon_cb, (LPARAM)&m);
    for (int i = 0; i < m.n && i < max; i++) memcpy(names[i], m.name[i], 64);
    return m.n < max ? m.n : max;
}

// settings.monitor 1.. picks a monitor; 0 or a missing one means the monitor that holds the window.
static HMONITOR pick_monitor(void)
{
    struct mon_list m = { 0 };
    EnumDisplayMonitors(NULL, NULL, mon_cb, (LPARAM)&m);
    if (settings.monitor >= 1 && settings.monitor <= m.n) return m.h[settings.monitor - 1];
    return MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST);
}

// Borderless fullscreen. on = 1 when already fullscreen moves to the chosen monitor. Window thread only.
static void set_fullscreen(int on)
{
    if (!win || (!on && !is_full)) return;
    if (on) {
        MONITORINFO mi = { sizeof mi };
        if (!is_full) GetWindowPlacement(win, &placement);
        is_full = 1;
        GetMonitorInfoA(pick_monitor(), &mi);
        SetWindowLongA(win, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(win, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        is_full = 0;
        SetWindowLongA(win, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPlacement(win, &placement);
        SetWindowPos(win, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER);
    }
}

// Frame limiter: sleeps the presenting thread to settings.frame_limit. Waitable timer, then a short spin.
static void limit_frame(void)
{
    static LARGE_INTEGER freq, next;
    static HANDLE timer;
    int fps = settings.frame_limit;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (fps <= 0) { next.QuadPart = 0; return; }
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
        // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION (Windows 10 1803); older systems get the plain timer
        timer = CreateWaitableTimerExW(NULL, NULL, 0x2, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    }
    LONGLONG period = freq.QuadPart / fps;
    // a late frame starts a new schedule instead of a burst of short frames
    if (!next.QuadPart || now.QuadPart - next.QuadPart > period) next.QuadPart = now.QuadPart;
    next.QuadPart += period;
    LONGLONG left = next.QuadPart - now.QuadPart;
    LONGLONG spin = freq.QuadPart / 1000;
    if (timer && left > spin) {
        LARGE_INTEGER due;
        due.QuadPart = -((left - spin) * 10000000 / freq.QuadPart);
        if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, 100);
    }
    do QueryPerformanceCounter(&now);
    while (now.QuadPart < next.QuadPart);
}

static void post_fullscreen(int on) { PostMessageA(win, WM_GB_FULLSCREEN, (WPARAM)on, 0); }
static void post_cursor(int free) { PostMessageA(win, WM_GB_CURSOR, (WPARAM)free, 0); }

static void present(const uint8_t *rgba, int stride, int x0, int y0, int w, int h)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x0 + w > stride) w = stride - x0;
    if (w > 640) w = 640;
    if (y0 + h > 528) h = 528 - y0;
    if (w <= 0 || h <= 0) return;
    EnterCriticalSection(&lock);
    for (int y = 0; y < h; y++) {
        const uint8_t *s = rgba + 4 * ((size_t)(y0 + y) * stride + x0);
        uint32_t *d = buf + (size_t)y * w;
        for (int x = 0; x < w; x++, s += 4) d[x] = (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
    }
    fw = w;
    fh = h;
    LeaveCriticalSection(&lock);
    InterlockedIncrement(&frames);
    InvalidateRect(win, NULL, FALSE);
    limit_frame();
}

static void paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    if (gl_on) { EndPaint(hwnd, &ps); return; }
    RECT r;
    GetClientRect(hwnd, &r);
    EnterCriticalSection(&lock);
    if (fw && fh) {
        BITMAPINFO bi = { 0 };
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = fw;
        bi.bmiHeader.biHeight = -fh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchDIBits(dc, 0, 0, r.right, r.bottom, 0, 0, fw, fh, buf, &bi, DIB_RGB_COLORS, SRCCOPY);
    } else FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    LeaveCriticalSection(&lock);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (attached) {
        int handled;
        LRESULT r = input_win32_wndproc(hwnd, msg, wp, lp, &handled);
        if (handled) return r;
    }
    switch (msg) {
    case WM_PAINT: paint(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_ACTIVATE:
        // a click activation is left alone so the title bar can still be dragged
        if (attached && LOWORD(wp) == WA_ACTIVE && !HIWORD(wp) && !ui_settings_open) input_win32_capture(1);
        break;
    case WM_GB_CURSOR: input_win32_capture(!wp); return 0;
    case WM_GB_FULLSCREEN: set_fullscreen((int)wp); return 0;
    case WM_TIMER: {
        char t[64];
        snprintf(t, sizeof t, "gbwii  %ld fps  (F10 settings, F12 frees the mouse)", InterlockedExchange(&frames, 0));
        SetWindowTextA(hwnd, t);
        return 0;
    }
    // Alt and F10 would open the system menu and stall the keys; Alt+F4 still closes
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN && (lp & (1 << 29)) && !(lp & (1 << 30))) {
            settings.fullscreen = !is_full;
            settings_commit(&settings.fullscreen);
            set_fullscreen(settings.fullscreen);
            return 0;
        }
        if (wp == VK_F4) break;
        return 0;
    case WM_SYSKEYUP:
        if (wp == VK_F4) break;
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_KEYMENU) return 0;
        break;
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY:
        fflush(stdout);
        fflush(stderr);
        _exit(0);
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static DWORD WINAPI window_thread(LPVOID arg)
{
    (void)arg;
    HINSTANCE hi = GetModuleHandleA(NULL);
    WNDCLASSA wc = { 0 };
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wc.lpszClassName = "gbwii";
    if (!RegisterClassA(&wc)) { SetEvent(ready); return 1; }
    RECT r = { 0, 0, 640, 480 };
    DWORD style = WS_OVERLAPPEDWINDOW;
    AdjustWindowRect(&r, style, FALSE);
    win = CreateWindowA("gbwii", "gbwii", style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                        NULL, NULL, hi, NULL);
    if (!win) { SetEvent(ready); return 1; }
    if (input_win32_attach(win)) fprintf(stderr, "window: raw input registration failed\n");
    attached = 1;
    ShowWindow(win, SW_SHOWNORMAL);
    if (settings.fullscreen) set_fullscreen(1);
    SetForegroundWindow(win);
    input_win32_capture(1);
    SetTimer(win, 1, 1000, NULL);
    SetEvent(ready);
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return 0;
}

// Opens the window on its own thread and returns when raw input is attached.
int plat_win32_start(void)
{
    InitializeCriticalSection(&lock);
    timeBeginPeriod(1);
    SetProcessDPIAware();
    ready = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE t = CreateThread(NULL, 0, window_thread, NULL, 0, NULL);
    if (!t) return -1;
    WaitForSingleObject(ready, INFINITE);
    if (!win || !attached) return -1;
    gfx_present_hook = present;
    gfx_draw_every_frame = 1;
    ui_win_fullscreen = post_fullscreen;
    ui_win_cursor = post_cursor;
    ui_win_monitors = list_monitors;
    printf("window: 640x480 client, mouse captured (F12 frees it)\n");
    return 0;
}

void *plat_win32_hwnd(void) { return win; }

// Render thread, right after SwapBuffers.
void plat_win32_frame(void)
{
    InterlockedIncrement(&frames);
    limit_frame();
}

void plat_win32_gl(void)
{
    gl_on = 1;
    gfx_present_hook = 0;
    printf("window: GL present\n");
}

#else
typedef int platform_win32_only_on_windows;
#endif
