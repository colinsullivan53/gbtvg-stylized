// input_win32.c: Win32 raw input backend (WM_INPUT mouse + keyboard, cursor capture)
// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef _WIN32
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <windowsx.h>
#include "input_host.h"
#include "ui.h"
#include "mp_session.h"

static CRITICAL_SECTION lock;
static input_host_state live;   // written by the window thread, copied by poll()
static int wheel_up, wheel_down; // polls left for a wheel step
static int captured;
static HWND win;

static int map_vkey(USHORT vk, USHORT make, USHORT flags)
{
    int e0 = (flags & RI_KEY_E0) != 0;
    if (vk >= 'A' && vk <= 'Z') return IK_A + (vk - 'A');
    if (vk >= '0' && vk <= '9') return IK_0 + (vk - '0');
    if (vk >= VK_F1 && vk <= VK_F12) return IK_F1 + (vk - VK_F1);
    switch (vk) {
    case VK_SPACE: return IK_SPACE;
    case VK_RETURN: return IK_ENTER;
    case VK_ESCAPE: return IK_ESCAPE;
    case VK_TAB: return IK_TAB;
    case VK_BACK: return IK_BACKSPACE;
    // raw input reports VK_SHIFT. The make code tells left (0x2A) from right (0x36)
    case VK_SHIFT: return make == 0x36 ? IK_RSHIFT : IK_LSHIFT;
    case VK_CONTROL: return e0 ? IK_RCTRL : IK_LCTRL;
    case VK_MENU: return e0 ? IK_RALT : IK_LALT;
    case VK_UP: return IK_UP;
    case VK_DOWN: return IK_DOWN;
    case VK_LEFT: return IK_LEFT;
    case VK_RIGHT: return IK_RIGHT;
    case VK_OEM_3: return IK_GRAVE;
    case VK_OEM_MINUS: return IK_MINUS;
    case VK_OEM_PLUS: return IK_EQUALS;
    case VK_OEM_4: return IK_LBRACKET;
    case VK_OEM_6: return IK_RBRACKET;
    case VK_OEM_1: return IK_SEMICOLON;
    case VK_OEM_7: return IK_APOSTROPHE;
    case VK_OEM_COMMA: return IK_COMMA;
    case VK_OEM_PERIOD: return IK_PERIOD;
    case VK_OEM_2: return IK_SLASH;
    case VK_OEM_5: return IK_BACKSLASH;
    case VK_CAPITAL: return IK_CAPSLOCK;
    case VK_INSERT: return IK_INSERT;
    case VK_DELETE: return IK_DELETE;
    case VK_HOME: return IK_HOME;
    case VK_END: return IK_END;
    case VK_PRIOR: return IK_PGUP;
    case VK_NEXT: return IK_PGDN;
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return IK_KP0 + (vk - VK_NUMPAD0);
    return IK_NONE;
}

static void set_capture(int on)
{
    if (on == captured || !win) return;
    captured = on;
    if (on) {
        RECT r;
        GetClientRect(win, &r);
        MapWindowPoints(win, NULL, (POINT *)&r, 2);
        ClipCursor(&r);
        while (ShowCursor(FALSE) >= 0) {}
    } else {
        ClipCursor(NULL);
        while (ShowCursor(TRUE) < 0) {}
    }
}

// Call from the window thread only: ShowCursor counts per thread.
void input_win32_capture(int on) { set_capture(on); }

int input_win32_attach(HWND hwnd)
{
    RAWINPUTDEVICE rid[2] = {
        { 0x01, 0x02, 0, hwnd },  // generic desktop, mouse
        { 0x01, 0x06, 0, hwnd },  // generic desktop, keyboard
    };
    InitializeCriticalSection(&lock);
    win = hwnd;
    RECT r;
    GetClientRect(hwnd, &r);
    live.win_w = r.right - r.left;
    live.win_h = r.bottom - r.top;
    return RegisterRawInputDevices(rid, 2, sizeof rid[0]) ? 0 : -1;
}

static void on_raw(HRAWINPUT h)
{
    RAWINPUT ri;
    UINT size = sizeof ri;
    if (GetRawInputData(h, RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) == (UINT)-1) return;
    EnterCriticalSection(&lock);
    if (ri.header.dwType == RIM_TYPEMOUSE) {
        RAWMOUSE *m = &ri.data.mouse;
        USHORT f = m->usButtonFlags;
        if (!(m->usFlags & MOUSE_MOVE_ABSOLUTE) && captured) { live.mouse_dx += m->lLastX; live.mouse_dy += m->lLastY; }
        if (f & RI_MOUSE_LEFT_BUTTON_DOWN) live.key[IK_MOUSE_LEFT] = 1;
        if (f & RI_MOUSE_LEFT_BUTTON_UP) live.key[IK_MOUSE_LEFT] = 0;
        if (f & RI_MOUSE_RIGHT_BUTTON_DOWN) live.key[IK_MOUSE_RIGHT] = 1;
        if (f & RI_MOUSE_RIGHT_BUTTON_UP) live.key[IK_MOUSE_RIGHT] = 0;
        if (f & RI_MOUSE_MIDDLE_BUTTON_DOWN) live.key[IK_MOUSE_MIDDLE] = 1;
        if (f & RI_MOUSE_MIDDLE_BUTTON_UP) live.key[IK_MOUSE_MIDDLE] = 0;
        if (f & RI_MOUSE_BUTTON_4_DOWN) live.key[IK_MOUSE_X1] = 1;
        if (f & RI_MOUSE_BUTTON_4_UP) live.key[IK_MOUSE_X1] = 0;
        if (f & RI_MOUSE_BUTTON_5_DOWN) live.key[IK_MOUSE_X2] = 1;
        if (f & RI_MOUSE_BUTTON_5_UP) live.key[IK_MOUSE_X2] = 0;
        if (f & RI_MOUSE_WHEEL) {
            if ((SHORT)m->usButtonData > 0) wheel_up = 3;
            else wheel_down = 3;
        }
        if (ui_settings_open || mp_session_lobby_open()) {
            static const USHORT dn[3] = {RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_DOWN};
            static const USHORT up[3] = {RI_MOUSE_LEFT_BUTTON_UP, RI_MOUSE_RIGHT_BUTTON_UP, RI_MOUSE_MIDDLE_BUTTON_UP};
            for (int b = 0; b < 3; b++) {
                if (f & dn[b]) ui_event_mouse_button(b, 1);
                if (f & up[b]) ui_event_mouse_button(b, 0);
            }
            if (f & RI_MOUSE_WHEEL) ui_event_wheel((SHORT)m->usButtonData / 120.0f);
        }
    } else if (ri.header.dwType == RIM_TYPEKEYBOARD) {
        RAWKEYBOARD *k = &ri.data.keyboard;
        int ik = map_vkey(k->VKey, k->MakeCode, k->Flags);
        // Alt+Enter is the fullscreen key: that Enter never reaches the game
        if (ik == IK_ENTER && !(k->Flags & RI_KEY_BREAK) && (live.key[IK_LALT] || live.key[IK_RALT])) ik = IK_NONE;
        if (ik) live.key[ik] = !(k->Flags & RI_KEY_BREAK);
    }
    LeaveCriticalSection(&lock);
}

// Call from the window procedure first. *handled = 1 means the message is consumed.
LRESULT input_win32_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, int *handled)
{
    *handled = 0;
    switch (msg) {
    case WM_INPUT:
        on_raw((HRAWINPUT)lp);
        break;
    case WM_MOUSEMOVE:
        EnterCriticalSection(&lock);
        live.mouse_x = GET_X_LPARAM(lp);
        live.mouse_y = GET_Y_LPARAM(lp);
        live.mouse_abs = 1;
        if ((ui_settings_open || mp_session_lobby_open()) && live.win_w > 0 && live.win_h > 0)
            ui_event_mouse_pos((float)live.mouse_x / live.win_w, (float)live.mouse_y / live.win_h);
        LeaveCriticalSection(&lock);
        break;
    case WM_LBUTTONDOWN:
        if (!ui_settings_open && !mp_session_lobby_open()) set_capture(1);
        break;
    case WM_KEYDOWN:
    case WM_KEYUP:
        // F12 gives the cursor back. A click in the window takes it again
        if (wp == VK_F12 && msg == WM_KEYDOWN) { set_capture(0); *handled = 1; }
        if (ui_settings_open || mp_session_lobby_open()) {
            static const WPARAM vk[8] = {VK_BACK, VK_DELETE, VK_RETURN, VK_ESCAPE, VK_LEFT, VK_RIGHT, VK_HOME, VK_END};
            for (int i = 0; i < 8; i++)
                if (wp == vk[i]) ui_event_key(i, msg == WM_KEYDOWN);
        }
        break;
    case WM_CHAR:
        if ((ui_settings_open || mp_session_lobby_open()) && wp >= 32 && wp != 127) ui_event_char((unsigned)wp);
        break;
    case WM_CLOSE:
        // the window exits with _exit: the other player hears the bye here
        mp_session_quit();
        break;
    case WM_SIZE:
        EnterCriticalSection(&lock);
        live.win_w = LOWORD(lp);
        live.win_h = HIWORD(lp);
        LeaveCriticalSection(&lock);
        if (captured) { set_capture(0); set_capture(1); }
        break;
    case WM_KILLFOCUS:
        EnterCriticalSection(&lock);
        memset(live.key, 0, sizeof live.key);
        LeaveCriticalSection(&lock);
        set_capture(0);
        break;
    }
    (void)hwnd; (void)wp;
    return 0;
}

static void poll(input_host_state *s, uint32_t frame)
{
    (void)frame;
    EnterCriticalSection(&lock);
    *s = live;
    live.mouse_dx = live.mouse_dy = 0;
    s->key[IK_WHEEL_UP] = wheel_up > 0;
    s->key[IK_WHEEL_DOWN] = wheel_down > 0;
    if (wheel_up > 0) wheel_up--;
    if (wheel_down > 0) wheel_down--;
    LeaveCriticalSection(&lock);
    // GBWII_INPUT_DEVICE=pad|km: one device only, so two windows on one PC can each have a player
    static int only = -1;
    if (only < 0) { const char *e = getenv("GBWII_INPUT_DEVICE"); only = !e ? 0 : !strcmp(e, "pad") ? 2 : !strcmp(e, "km") ? 1 : 0; }
    if (only == 2) {
        memset(s->key, 0, IK_PAD_FIRST);
        s->mouse_dx = s->mouse_dy = s->mouse_abs = 0;
    }
    // SDL reads the pad in the background too: the game takes it only while its window is in front
    input_sdl_poll(s);
    if (only == 1 || (only == 0 && GetForegroundWindow() != win)) {
        memset(&s->key[IK_PAD_FIRST], 0, IK_COUNT - IK_PAD_FIRST);
        memset(s->pad_axis, 0, sizeof s->pad_axis);
    }
}

const input_backend input_win32_backend = { "win32 raw input + SDL3 gamepad", poll };

int input_win32_foreground(void) { return GetForegroundWindow() == win; }
#else
typedef int input_win32_only_on_windows;
#endif
