// game_prompts.h: button prompts that match the active device, drawn from per-device atlases
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GAME_PROMPTS_H
#define GAME_PROMPTS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// The game's controller atlas (art\ui\wii_controller.tex, 256 x 256 RGBA8): hash_mem of its texel bytes.
#define PROMPTS_WII_HASH 0xCCE8658D44F28AE8ull

// The "Button prompts" setting.
enum { PROMPTS_AUTO, PROMPTS_KEYBOARD, PROMPTS_XBOX, PROMPTS_PS, PROMPTS_WII, PROMPTS_MODES };
// Icon sets. Every atlas has the same slot layout, so a texture swap changes only the pixels.
enum { PSET_KM, PSET_XBOX, PSET_PS, PSET_WII, PSET_COUNT };

int prompts_mode(void);
// The set to draw now: the setting, or in auto mode the device of input_active_device().
int prompts_set(void);
// RGBA8 atlas of (256 * scale)^2 texels; *serial changes each time the pixels change. NULL when it cannot be built.
const uint8_t *prompts_atlas(int set, int scale, uint32_t *serial);

#ifdef __cplusplus
}
#endif
#endif
