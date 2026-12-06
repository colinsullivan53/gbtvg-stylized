// game_menu.c: tells the widescreen 2D layout when a menu screen draws, in the order of the GX stream
// SPDX-License-Identifier: GPL-3.0-or-later
// The orig_ copy must count entries like the lifted body, or the interrupt timing shifts.
#define PPC_POLL 1
#pragma GCC diagnostic ignored "-Wunused-label"
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "funcs.h"
#include "gfx.h"
#include "settings.h"

#define GAME_PTR 0x80768638u        // r13-0x4768
#define UI_MGR 0x1F884u             // game + this: the screen manager
#define GAMEPLAY_VT 0x804D7578u     // cGameplayScreen

static int ptr(uint32_t a) { return a >> 28 == 8 || a >> 28 == 9; }

extern uint32_t vi_retrace_count;

static uint32_t menu_vt;    // vtable of the top screen, as GBWII_MENU_LOG prints it

// Per-screen choice of the 4:3 side bars, by top screen vtable. Empty: [graphics] menu_bars applies to every screen.
static const struct { uint32_t vt; int bars; } bar_rules[] = { {0, 0} };

static int want_bars(uint32_t vt)
{
    static char env[256];
    static int env_read;
    for (unsigned i = 0; i < sizeof bar_rules / sizeof bar_rules[0]; i++)
        if (bar_rules[i].vt && bar_rules[i].vt == vt) return bar_rules[i].bars;
    if (!env_read) {
        const char *e = getenv("GBWII_MENU_BARS_VT");   // test hook: hex vtables that get bars
        snprintf(env, sizeof env, "%s", e ? e : "");
        env_read = 1;
    }
    for (const char *p = env; *p;) {
        char *q;
        unsigned long v = strtoul(p, &q, 16);
        if (q == p) break;
        if (v == vt) return 1;
        p = *q ? q + 1 : q;
    }
    return settings.menu_bars == MENU_BARS_BLACK;
}

// The top of the screen stack is not the gameplay screen, or a popup layer holds a screen.
static int menu_up(void)
{
    static int log = -1;
    static uint32_t last[6];
    uint32_t game = rd32(GAME_PTR), mgr = game ? rd32(game + UI_MGR) : 0;
    if (!ptr(mgr)) return 0;
    uint32_t n = rd32(mgr + 0x1C), node = n ? rd32(mgr + 0x20) : 0, top = ptr(node) ? rd32(node + 8) : 0;
    uint32_t vt = ptr(top) ? rd32(top) : 0, pop = 0;
    for (uint32_t i = 0; i < 4; i++) pop |= (rd32(mgr + 0x4C + 0x30 * i) != 0) << i;
    int on = pop || (vt && vt != GAMEPLAY_VT);
    menu_vt = vt;
    if (log < 0) log = getenv("GBWII_MENU_LOG") != 0;
    uint32_t cur[6] = {n, vt, pop, (uint32_t)on, 0, 0};
    if (log && memcmp(cur, last, sizeof cur)) {
        memcpy(last, cur, sizeof cur);
        printf("menu: retrace %u screens %u top vt %08x popups %x -> %d\n", vi_retrace_count, n, vt, pop, on);
    }
    return on;
}

static void orig_801824b4(ppc_ctx *ctx, uint8_t *mem);

// Screen manager draw 0x801824B4. The mark holds to the XFB copy, so the renderer's 2D flush after it counts too.
void fn_801824b4(ppc_ctx *ctx, uint8_t *mem)
{
    // a popup over gameplay (a hint box) gets the 4:3 mapping but no bars
    int on = menu_up(), screen = menu_vt && menu_vt != GAMEPLAY_VT;
    gx_lay_mark(on ? 1 | (screen && want_bars(menu_vt)) << 1 : 0);
    orig_801824b4(ctx, mem);
}

// BEGIN ORIG 801824b4
// END ORIG
