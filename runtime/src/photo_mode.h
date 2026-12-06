// photo_mode.h: free camera with the game held, HUD hidden and PNG screenshots
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PHOTO_MODE_H
#define PHOTO_MODE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// 1 while photo mode holds the game. The input layer then keeps every key from the game.
int photo_active(void);
// Once per game input tick, with the host keys. Takes the mouse counts and sets the hotkey requests.
void photo_poll(const uint8_t *down, const uint8_t *prev, const float *val, int *mouse_dx, int *mouse_dy);
// Start of each game frame (guest thread): holds the camera at the free place.
void photo_frame(void);
// 1 when the HUD and every other 2D draw must be left out of this frame.
int photo_hide_2d(void);
// At each XFB copy: 1 once when a screenshot was asked for. The PNG path goes to out.
int photo_shot_take(char *out, size_t n);

#ifdef __cplusplus
}
#endif
#endif
