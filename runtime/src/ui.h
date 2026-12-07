// ui.h: the PC Settings screen and the overlays (Dear ImGui on the GL render thread)
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef UI_H
#define UI_H
#ifdef __cplusplus
extern "C" {
#endif

// State that input.c sets on the guest thread and the render thread reads.
extern volatile int ui_settings_open;   // the settings screen is up: the game gets no input
extern volatile int ui_pause_open;      // the game's pause menu (cPauseScreen) is on a screen stack
extern volatile int ui_pause_button;    // draw the fallback "PC Settings" button: pause menu up, no native line
extern volatile int ui_button_hover;    // the game pointer is on the "PC Settings" button
extern volatile int ui_capture_action;  // -1, or the bindings action that waits for a key
extern volatile int ui_capture_slot;
extern volatile int ui_tab;             // UI_TAB_*
extern volatile float ui_ptr_x, ui_ptr_y;  // game pointer, 0..1 of the screen
extern volatile int ui_close_request;   // the screen's Back button; input.c closes it on the next poll
extern volatile int ui_nav_busy;        // a popup or an edit has Esc and pad B: they must not close the screen

enum { UI_TAB_GRAPHICS, UI_TAB_CONTROLS, UI_TAB_AUDIO, UI_TAB_GAME, UI_TAB_TWEAKS, UI_TAB_EXTRAS, UI_TAB_DEBUG, UI_TAB_COUNT };

// "PC Settings" button over the pause menu, 0..1 of the screen.
#define UI_BTN_X0 0.38f
#define UI_BTN_X1 0.62f
#define UI_BTN_Y0 0.875f
#define UI_BTN_Y1 0.945f

// Host input for the screen, from any thread. Positions are 0..1 of the window.
void ui_event_mouse_pos(float x, float y);
void ui_event_mouse_button(int button, int down);
void ui_event_wheel(float dy);
void ui_event_pad(int key, int down);   // an IK_PAD_* code, for gamepad navigation of the screen
// Text fields and keyboard navigation: editing keys from the window thread, the others from input.c.
enum { UI_KEY_BACKSPACE, UI_KEY_DELETE, UI_KEY_ENTER, UI_KEY_ESCAPE, UI_KEY_LEFT, UI_KEY_RIGHT, UI_KEY_HOME, UI_KEY_END,
       UI_KEY_UP, UI_KEY_DOWN, UI_KEY_TAB, UI_KEY_SPACE, UI_KEY_PGUP, UI_KEY_PGDN, UI_KEY_COUNT };
void ui_event_key(int ui_key, int down);
void ui_event_char(unsigned c);
extern volatile int ui_text_active;     // a text field has the keyboard (render thread sets it)

// Render thread, GL context current, target framebuffer bound.
int ui_overlay_wanted(void);
void ui_render(int fb_w, int fb_h);
void ui_set_renderer(const char *name);

// Window thread hooks (Windows): set by platform_win32.c.
extern void (*ui_win_fullscreen)(int on);
extern void (*ui_win_cursor)(int free);
extern int (*ui_win_monitors)(char (*names)[64], int max);   // monitor names, 1-based in settings.monitor

#ifdef __cplusplus
}

// The shared look of the ImGui screens, set up in ui_imgui.cpp.
struct ImFont;
struct ImVec4;
extern ImFont *ui_font_body, *ui_font_head, *ui_font_bold, *ui_font_big, *ui_font_title;
extern const ImVec4 ui_col_accent, ui_col_accent_hi, ui_col_on_accent, ui_col_good, ui_col_busy, ui_col_warn, ui_col_muted;
void ui_title(const char *t, float px, unsigned col);   // a line in the game's menu font
#endif
#endif
