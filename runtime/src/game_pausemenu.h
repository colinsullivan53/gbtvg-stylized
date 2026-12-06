// game_pausemenu.h: native "PC Settings" line in the game's pause menu (cPauseScreen)
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GAME_PAUSEMENU_H
#define GAME_PAUSEMENU_H
#ifdef __cplusplus
extern "C" {
#endif

// Set to 1 when the player selects the line. The settings screen clears it when it opens.
extern volatile int pausemenu_req_settings;
// 1 when the last pause screen got its native line, so the overlay button is not needed.
extern int pausemenu_native_ok;

#ifdef __cplusplus
}
#endif
#endif
