// game_patch.h: game-side settings for widescreen, frame-rate cap, logo skip, field of view and language
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GAME_PATCH_H
#define GAME_PATCH_H
#ifdef __cplusplus
extern "C" {
#endif

// From gbwii.ini (GBWII_WIDESCREEN, GBWII_FPS, GBWII_SKIPLOGOS override it). Each game frame follows the ini.
extern int gw_widescreen;   // 1: the game renders 16:9 (anamorphic in the 640x480 EFB), 0: 4:3
extern int gw_fps_cap;      // 30, 60, 120, or 0 for no cap
extern int gw_skip_logos;   // 1: the boot goes to the title without the logo videos

void game_cfg_load(void);
int game_aspect(void);      // SCGetAspectRatio value
int game_language(void);    // SCGetLanguage value: 1 English, 3 French, 4 Spanish (GBWII_LANG=0..2 overrides)
int game_language_running(void);   // LANG_* that the game got at boot, -1 before it asked
float game_fov_default(void);   // the game's horizontal FOV in degrees at 4:3, 0 before the first frame

#ifdef __cplusplus
}
#endif
#endif
