// game_hub_coop.c: P2 in the Firehouse, no Solo/Co-op screen, male or female rookie per player
// SPDX-License-Identifier: GPL-3.0-or-later
// The orig_ copies must count entries like the lifted bodies, or the guest clock shifts.
#define PPC_POLL 1
#pragma GCC diagnostic ignored "-Wunused-label"
#include <string.h>
#include "rt.h"
#include "funcs.h"
#include "mp_input.h"
#include "settings.h"

#define LEVEL_START_HUB_LR 0x8019AAE4u  // 0x8019a974 asks "is this the Firehouse" before it spawns P2
#define NPS_STATE 0x2B8u                // cNumPlayerSelectionScreen page: 2 = buttons, 3 = no-tutorials warning
#define NPS_CHOICE 0x2F4u               // 1 = Solo; any other value confirms as two players
#define NPS_HANDLE_EVENT 0x80223880u    // vtable +0x28 (screen, player, event, arg)
#define EV_CONFIRM 0x12u
#define GAME_PTR 0x80768638u            // r13-0x4768
#define PROFILE_OFF 0x1F8BCu            // profile; +8 = gender, 0 gives hero 0 the first CIT
#define CIT_FIRST 0x80765554u           // r13-0x784c: char * "RookieMale.cit"
#define CIT_SECOND 0x80765558u          // r13-0x7848: char * "Rookie_Female.cit"
#define CIT_MALE 0x804978D9u
#define CIT_FEMALE 0x804978E8u

static void orig_80289250(ppc_ctx *ctx, uint8_t *mem);
static void orig_80222b34(ppc_ctx *ctx, uint8_t *mem);
static void orig_80223694(ppc_ctx *ctx, uint8_t *mem);
static void orig_8019a974(ppc_ctx *ctx, uint8_t *mem);

static int armed, in_hub;

static int hub_coop_on(void) { return mp_two_players && settings.hub_coop && settings.coop_players >= 2; }

static void call4(ppc_ctx *ctx, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    ppc_ctx save;
    memcpy(&save, ctx, sizeof save);
    uint32_t sp = (ctx->r[1] - 0x400) & ~0xFu;
    wr32(sp, ctx->r[1]);
    ctx->r[1] = sp;
    ctx->r[3] = a0, ctx->r[4] = a1, ctx->r[5] = a2, ctx->r[6] = a3;
    ctx->lr = 0;
    ppc_call(ctx, gmem, fn);
    memcpy(ctx, &save, sizeof save);
}

// GBLevelStateManager vf 0x78. Only the level-start spawn test sees "not the Firehouse".
HLE(80289250)
{
    uint32_t lr = ctx->lr;
    orig_80289250(ctx, mem);
    if (lr == LEVEL_START_HUB_LR) in_hub = ctx->r[3] != 0;
    if (lr == LEVEL_START_HUB_LR && ctx->r[3] && hub_coop_on()) {
        printf("hubcoop: P2 spawns in the Firehouse (retrace %u)\n", vi_retrace_count);
        ctx->r[3] = 0;
    }
}

// The Firehouse has no start point for P2, so game_coop4.c moves the other heroes with hero 0.
int hubcoop_in_hub(void) { return in_hub && hub_coop_on(); }

// cNumPlayerSelectionScreen activate (r4 = 1) or deactivate
HLE(80223694)
{
    armed = ctx->r[4] && hub_coop_on();
    orig_80223694(ctx, mem);
}

// Update. The first update after activate confirms "two players" with the screen's own confirm code.
HLE(80222b34)
{
    uint32_t scr = ctx->r[3];
    orig_80222b34(ctx, mem);
    if (!armed || !hub_coop_on()) return;
    armed = 0;
    printf("hubcoop: Solo/Co-op screen skipped, two players (page %u, retrace %u)\n", rd32(scr + NPS_STATE), vi_retrace_count);
    if (rd32(scr + NPS_STATE) != 3 && rd32(scr + NPS_CHOICE) <= 1) wr32(scr + NPS_CHOICE, 2);
    call4(ctx, NPS_HANDLE_EVENT, scr, 0, EV_CONFIRM, 1);
}

// Level start. The game gives hero 0 the profile's rookie and P2 the other one. A set slot picks its own.
HLE(8019a974)
{
    int c1 = settings.coop_char[0], c2 = settings.coop_char[1];
    uint32_t first = rd32(CIT_FIRST), second = rd32(CIT_SECOND);
    if (c1 || c2) {
        uint32_t g = rd32(rd32(rd32(GAME_PTR) + PROFILE_OFF) + 8);
        int m1 = c1 ? c1 == COOP_CHAR_MALE : g == 0;
        int m2 = c2 ? c2 == COOP_CHAR_MALE : !m1;
        uint32_t h0 = m1 ? CIT_MALE : CIT_FEMALE, h2 = m2 ? CIT_MALE : CIT_FEMALE;
        wr32(CIT_FIRST, g == 0 ? h0 : h2);
        wr32(CIT_SECOND, g == 0 ? h2 : h0);
    }
    orig_8019a974(ctx, mem);
    if (c1 || c2) wr32(CIT_FIRST, first), wr32(CIT_SECOND, second);
}

// BEGIN ORIG 80289250 80223694 80222b34 8019a974
// END ORIG
