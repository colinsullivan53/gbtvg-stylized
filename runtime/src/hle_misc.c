// hle_misc.c: first stubs for system config and the Home menu
// SPDX-License-Identifier: GPL-3.0-or-later
#include <string.h>
#include "rt.h"
#include "game_patch.h"

// Input (KPAD, WPAD, PAD) lives in input.c.

// ---- system config ----
NOP(8038a28c, "SCInit")
// 1 = 16:9. The game reads it once at video init (0x8001E4C0).
HLE(8038bbf0) { HLE_ENTER(8038bbf0); ctx->r[3] = game_aspect(); }
// The game keeps the first answer for the whole run, so a change applies at the next start.
HLE(8038bcc4)
{
    HLE_ENTER(8038bcc4);
    static int logged;
    ctx->r[3] = (uint32_t)game_language();
    if (!logged++) printf("sc: SCGetLanguage %u\n", ctx->r[3]);
}

// Audio (AX, AI) lives in audio_ax.c.

// ---- Home menu ----
NOP(803531d0, "HBMInit")
STUB(80353200, "HBMCalc", 0)
