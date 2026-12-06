// game_camera.h: native PC camera (centre crosshair, direct mouse turn) with the Wii camera as a setting
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GAME_CAMERA_H
#define GAME_CAMERA_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// Turn per mouse count at sensitivity 1. A stick feeds counts too: rate * dt / CAMERA_DEG_PER_COUNT.
#define CAMERA_DEG_PER_COUNT 0.1f
// Wrangle cursor travel per count, in KPAD pointer units (-1..1 across the screen).
#define CAMERA_CURSOR_PER_COUNT 0.003f

enum { CAMERA_WRANGLE_CURSOR, CAMERA_WRANGLE_CENTER };
enum { CAMERA_ASSIST_AUTO, CAMERA_ASSIST_OFF, CAMERA_ASSIST_ON };

// delta() returns the counts since its last call, +x right, +y down; the camera calls it once per game tick.
void camera_set_input(void (*delta)(float *dx, float *dy));
// The last device that moved the camera. Aim assist AUTO is on for a gamepad.
void camera_set_gamepad(int on);
void camera_set_wrangle(int mode);
void camera_set_aim_assist(int mode);
// 1 while the mouse turns the camera. 0 means the mouse drives the Wii pointer (menus, script cameras).
int camera_pointer_pinned(void);
// Start of each game frame: a beam step that waited for a camera that did not run.
struct ppc_ctx;
void camera_frame_start(struct ppc_ctx *ctx, uint8_t *mem);

#ifdef __cplusplus
}
#endif
#endif
