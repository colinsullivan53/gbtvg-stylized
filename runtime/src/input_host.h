// input_host.h: host input state that a backend (script, Win32) fills for the pad HLE
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef INPUT_HOST_H
#define INPUT_HOST_H
#include <stdint.h>

// Host keys. Mouse buttons and wheel steps are keys too, so one binding table covers all.
enum {
    IK_NONE,
    IK_A, IK_B, IK_C, IK_D, IK_E, IK_F, IK_G, IK_H, IK_I, IK_J, IK_K, IK_L, IK_M,
    IK_N, IK_O, IK_P, IK_Q, IK_R, IK_S, IK_T, IK_U, IK_V, IK_W, IK_X, IK_Y, IK_Z,
    IK_0, IK_1, IK_2, IK_3, IK_4, IK_5, IK_6, IK_7, IK_8, IK_9,
    IK_F1, IK_F2, IK_F3, IK_F4, IK_F5, IK_F6, IK_F7, IK_F8, IK_F9, IK_F10, IK_F11, IK_F12,
    IK_SPACE, IK_ENTER, IK_ESCAPE, IK_TAB, IK_BACKSPACE,
    IK_LSHIFT, IK_RSHIFT, IK_LCTRL, IK_RCTRL, IK_LALT, IK_RALT,
    IK_UP, IK_DOWN, IK_LEFT, IK_RIGHT,
    IK_MOUSE_LEFT, IK_MOUSE_RIGHT, IK_MOUSE_MIDDLE, IK_MOUSE_X1, IK_MOUSE_X2,
    IK_WHEEL_UP, IK_WHEEL_DOWN,
    IK_GRAVE, IK_MINUS, IK_EQUALS, IK_LBRACKET, IK_RBRACKET, IK_SEMICOLON, IK_APOSTROPHE,
    IK_COMMA, IK_PERIOD, IK_SLASH, IK_BACKSLASH, IK_CAPSLOCK,
    IK_INSERT, IK_DELETE, IK_HOME, IK_END, IK_PGUP, IK_PGDN,
    IK_KP0, IK_KP1, IK_KP2, IK_KP3, IK_KP4, IK_KP5, IK_KP6, IK_KP7, IK_KP8, IK_KP9,
    // Gamepad buttons in SDL_GamepadButton order, named by position on an Xbox pad
    IK_PAD_A, IK_PAD_B, IK_PAD_X, IK_PAD_Y, IK_PAD_BACK, IK_PAD_GUIDE, IK_PAD_START, IK_PAD_LS, IK_PAD_RS,
    IK_PAD_LB, IK_PAD_RB, IK_PAD_UP, IK_PAD_DOWN, IK_PAD_LEFT, IK_PAD_RIGHT,
    IK_PAD_MISC1, IK_PAD_RP1, IK_PAD_LP1, IK_PAD_RP2, IK_PAD_LP2, IK_PAD_TOUCHPAD,
    // Analog codes: input.c makes them from pad_axis, a value 0..1 each
    IK_PAD_LT, IK_PAD_RT,
    IK_PAD_LSTICK_UP, IK_PAD_LSTICK_DOWN, IK_PAD_LSTICK_LEFT, IK_PAD_LSTICK_RIGHT,
    IK_PAD_RSTICK_UP, IK_PAD_RSTICK_DOWN, IK_PAD_RSTICK_LEFT, IK_PAD_RSTICK_RIGHT,
    IK_COUNT
};
#define IK_PAD_FIRST IK_PAD_A
#define IK_PAD_BUTTONS (IK_PAD_TOUCHPAD - IK_PAD_A + 1)

// Devices for input_active_device(); a pad reports its SDL gamepad type as one of the PAD values.
enum { INPUT_DEV_KM, INPUT_DEV_PAD_XBOX, INPUT_DEV_PAD_PS, INPUT_DEV_PAD_OTHER };
enum { PAD_LX, PAD_LY, PAD_RX, PAD_RY, PAD_LT, PAD_RT, PAD_AXES };

typedef struct {
    uint8_t key[IK_COUNT];  // 1 while held; a wheel step holds its key for a few polls
    int mouse_dx, mouse_dy; // raw counts since the last poll
    int mouse_x, mouse_y;   // cursor in client pixels, valid when mouse_abs is set
    int mouse_abs;
    int win_w, win_h;       // client size, 0 when there is no window
    int pad_connected;      // a gamepad is open; key[IK_PAD_*] buttons and pad_axis are valid
    int pad_type;           // INPUT_DEV_PAD_*
    float pad_axis[PAD_AXES];  // sticks -1..1 (+y down), triggers 0..1, no dead zone applied
    int dump;               // print the game's control table once
    int ui_cmd, ui_arg, ui_arg2;  // script only: a UI_CMD_* for the settings screen
    char ui_str[64];        // script only: the profile name of a UI_CMD_PROFILE_*
} input_host_state;

enum {
    UI_CMD_NONE, UI_CMD_OPEN, UI_CMD_CLOSE, UI_CMD_TAB, UI_CMD_CAPTURE,
    UI_CMD_PROFILE_SAVE, UI_CMD_PROFILE_SWITCH, UI_CMD_PROFILE_LOAD, UI_CMD_PROFILE_RESET,
    UI_CMD_PIN, UI_CMD_CAMLOG,
};

// A backend. poll() fills *s and is called once per KPADRead of channel 0.
typedef struct {
    const char *name;
    void (*poll)(input_host_state *s, uint32_t frame);
} input_backend;

#ifdef __cplusplus
extern "C" {
#endif
const char *input_key_name(int k);
int input_key_from_name(const char *name);
#ifdef __cplusplus
}
#endif

// input_script.c
int input_script_load(const char *path);
int input_script_pad(int slot, input_host_state *s);   // scripted gamepads 2..4 (slot 1..3)
extern const input_backend input_script_backend;

// input_sdl.c: SDL3 gamepads on their own thread (builds with GBWII_SDL3 only)
void input_sdl_start(void);
void input_sdl_poll(input_host_state *s);
void input_sdl_rumble(int strength);   // 0 stops, 1..100
// One pad by slot (local co-op): -1 when SDL does not run, else the slot's state (pad_connected 0 when empty).
#ifdef __cplusplus
extern "C" {
#endif
int input_sdl_pad(int slot, input_host_state *s);
int input_sdl_pad_name(int slot, char *out, int n);
void input_sdl_rumble_pad(int slot, int strength);
#ifdef __cplusplus
}
#endif

// input_win32.c (Windows builds only)
#ifdef _WIN32
#include <windows.h>
int input_win32_attach(HWND hwnd);
void input_win32_capture(int on);
LRESULT input_win32_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, int *handled);
extern const input_backend input_win32_backend;
int input_win32_foreground(void);
#endif

#endif
