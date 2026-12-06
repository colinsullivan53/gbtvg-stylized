// game_pausemenu.c: fifth pause menu button "PC Settings", built and handled like the game's own four
// SPDX-License-Identifier: GPL-3.0-or-later
// The orig_ copies must count entries like the lifted bodies, or the interrupt timing shifts.
#define PPC_POLL 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "funcs.h"
#include "game_pausemenu.h"

// cPauseScreen layout: runtime/PAUSEMENU.md.
#define PAUSE_VTABLE 0x804D7D40u
#define SCR_WIDGETS 0x2Cu          // vector {data, size, capacity} of widget pointers
#define SCR_STATE 0x578u           // 3 = menu up and taking input
#define SCR_HELP 0x420u
#define SCR_OPTIONS 0x188u
#define SCR_TSG 0x2D4u
#define BTN_BYTES 0x14Cu
#define W_X 0x08u
#define W_Y 0x0Cu
#define W_ID 0x10u
#define BTN_TEXT 0x28u
#define BTN_W 0x128u
#define BTN_H 0x12Cu
#define VT_SET_STATE 0x30u
#define VT_SET_POS 0x34u
#define EV_RELEASE_VTABLE 0x804D3884u  // posted 0.15 s after the click, when the button pops back up
#define EV_ID 0x0Cu

#define OP_NEW 0x8013FBE0u
#define NAME_HASH 0x80009D74u
#define BUTTON_INIT 0x8017E29Cu
#define BUTTON_DTOR 0x8017E558u
#define BUTTON_SET_SIZE 0x8017EF68u
#define TEXT_SET_RAW 0x80184B10u
#define VEC_PUSH 0x8000AAF8u
#define COLOR_A 0x8000AB5Cu
#define COLOR_B 0x8000AB88u
#define COLOR_C 0x8020217Cu
#define TOP_SCREEN 0x80181C5Cu
#define ART_NAME 0x804ACAA5u       // "button_pause_option", the art of the four buttons
#define R2 0x80771060u
#define R13 0x8076CDA0u
#define BTN_SIZE_X (R2 - 0x4A04u)  // the 128 x 64 the constructor passes
#define BTN_SIZE_Y (R2 - 0x49ECu)
#define GAME_PTR (R13 - 0x4768u)
#define SCREEN_MGR_OFF 0x1F884u
#define PAUSE_TYPE (R13 - 0x4BD0u)
#define LANGUAGE (R13 - 0x5BB0u)   // game language: 1 English, 2 French, 5 Spanish (0x8000F5D4)

#define BUTTON_NAME "cPauseScreen::m_PCSettingsButton"
#define TEXT_ID "UI_PauseScreen_Button_PCSettings"
#define MAX_SCREENS 4

static void orig_80228fd4(ppc_ctx *ctx, uint8_t *mem);
static void orig_80229c18(ppc_ctx *ctx, uint8_t *mem);
static void orig_8022a37c(ppc_ctx *ctx, uint8_t *mem);
static void orig_8022ad54(ppc_ctx *ctx, uint8_t *mem);
static void orig_8022b584(ppc_ctx *ctx, uint8_t *mem);

volatile int pausemenu_req_settings;
int pausemenu_native_ok;

static struct { uint32_t screen, button; } extra[MAX_SCREENS];

typedef struct {
    uint32_t r[8];      // r3..r10
    double f[6];        // f1..f6
    uint32_t stk[9];    // caller parameter words at sp+8
    int nr, nf, nstk;
} gargs;

static float rdf(uint32_t a) { uint32_t v = rd32(a); float f; memcpy(&f, &v, 4); return f; }

// Guest call on a fresh frame below the scratch strings; every caller register survives.
static uint32_t gcall(ppc_ctx *ctx, ppc_func fn, uint32_t addr, const gargs *a)
{
    ppc_ctx save;
    memcpy(&save, ctx, sizeof save);
    uint32_t sp = (ctx->r[1] - 0x400u) & ~0xFu;
    wr32(sp, ctx->r[1]);
    for (int i = 0; i < a->nstk; i++) wr32(sp + 8 + 4 * (uint32_t)i, a->stk[i]);
    ctx->r[1] = sp;
    for (int i = 0; i < a->nr; i++) ctx->r[3 + i] = a->r[i];
    for (int i = 0; i < a->nf; i++) ctx->f[1 + i].ps0 = ctx->f[1 + i].ps1 = a->f[i];
    ctx->lr = 0;
    if (fn) fn(ctx, gmem);
    else ppc_call(ctx, gmem, addr);
    uint32_t r3 = ctx->r[3];
    memcpy(ctx, &save, sizeof save);
    return r3;
}

static uint32_t call0(ppc_ctx *ctx, uint32_t addr) { gargs a = { .nr = 0 }; return gcall(ctx, 0, addr, &a); }
static uint32_t call2(ppc_ctx *ctx, uint32_t addr, uint32_t r3, uint32_t r4)
{
    gargs a = { .r = { r3, r4 }, .nr = 2 };
    return gcall(ctx, 0, addr, &a);
}
static void call_xy(ppc_ctx *ctx, uint32_t addr, uint32_t obj, float x, float y)
{
    gargs a = { .r = { obj }, .nr = 1, .f = { x, y }, .nf = 2 };
    gcall(ctx, 0, addr, &a);
}
static uint32_t vslot(uint32_t obj, uint32_t off) { return rd32(rd32(obj) + off); }

static int find(uint32_t screen)
{
    for (int i = 0; i < MAX_SCREENS; i++)
        if (screen && extra[i].screen == screen) return i;
    return -1;
}

// Scratch strings sit between the caller frame and the gcall frame.
static uint32_t put_str(uint32_t *at, const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1, a = *at;
    memcpy(gptr(a), s, n);
    *at = (a + n + 3) & ~3u;
    return a;
}

static const char *label(void)
{
    switch (rd32(LANGUAGE)) {
    case 2: return "Options PC";
    case 5: return "Opciones PC";
    default: return "PC Settings";
    }
}

// Raw text, so no string table entry is needed. Set again at each show, as the language may be set late.
static void set_label(ppc_ctx *ctx, uint32_t btn)
{
    uint32_t at = ctx->r[1] - 0x380u;
    call2(ctx, TEXT_SET_RAW, btn + BTN_TEXT, put_str(&at, label()));
}

static void add_button(ppc_ctx *ctx, uint32_t screen)
{
    int slot = -1;
    for (int i = 0; slot < 0 && i < MAX_SCREENS; i++) if (!extra[i].screen) slot = i;
    if (slot < 0) { printf("pausemenu: more than %d pause screens, no PC Settings line\n", MAX_SCREENS); return; }
    uint32_t btn = call2(ctx, OP_NEW, BTN_BYTES, 0);
    if (!btn) { printf("pausemenu: no guest memory for the button\n"); pausemenu_native_ok = 0; return; }

    uint32_t at = ctx->r[1] - 0x300u, hash = at, zero = at + 4;
    at += 8;
    wr32(zero, 0);
    uint32_t name = put_str(&at, BUTTON_NAME), text_id = put_str(&at, TEXT_ID);
    call2(ctx, NAME_HASH, hash, name);
    // the same colour and font calls in the same order as the constructor
    uint32_t c1 = call0(ctx, COLOR_C), c2 = call0(ctx, COLOR_A), c3 = call0(ctx, COLOR_B), c4 = call0(ctx, COLOR_A);
    gargs b = {
        .r = { btn, hash, hash, ART_NAME, text_id, 10, 3, c4 }, .nr = 8,
        .f = { rdf(BTN_SIZE_X), rdf(BTN_SIZE_Y), 0, 0, 0, 0 }, .nf = 6,
        .stk = { c3, c2, c1, 0, 0, 3, 3, 0, 0 }, .nstk = 9,
    };
    gcall(ctx, 0, BUTTON_INIT, &b);
    set_label(ctx, btn);
    wr32(hash, btn);
    gargs p = { .r = { screen + SCR_WIDGETS, hash, zero }, .nr = 3 };
    gcall(ctx, 0, VEC_PUSH, &p);

    extra[slot].screen = screen;
    extra[slot].button = btn;
    pausemenu_native_ok = 1;
    printf("pausemenu: screen %08x button %08x id %08x \"%s\" (language %u)\n", screen, btn, rd32(btn + W_ID), label(), rd32(LANGUAGE));
}

// cPauseScreen constructor
HLE(80228fd4)
{
    HLE_ENTER(80228fd4);
    orig_80228fd4(ctx, mem);
    if (find(ctx->r[3]) < 0) add_button(ctx, ctx->r[3]);
}

// destructor: the button leaves the widget vector before the screen frees it
HLE(80229c18)
{
    HLE_ENTER(80229c18);
    int i = find(ctx->r[3]);
    if (i >= 0) {
        uint32_t s = extra[i].screen, b = extra[i].button, v = rd32(s + SCR_WIDGETS), n = rd32(s + SCR_WIDGETS + 4);
        for (uint32_t k = 0; k < n; k++) {
            if (rd32(v + 4 * k) != b) continue;
            for (; k + 1 < n; k++) wr32(v + 4 * k, rd32(v + 4 * k + 4));
            wr32(s + SCR_WIDGETS + 4, n - 1);
            break;
        }
        call2(ctx, BUTTON_DTOR, b, 1);
        extra[i].screen = extra[i].button = 0;
        printf("pausemenu: screen %08x freed, button %08x freed\n", s, b);
    }
    orig_80229c18(ctx, mem);
}

// show: the game lays out its 2x2 grid; the grid moves up half a row and the new line sits centred below it
HLE(8022a37c)
{
    HLE_ENTER(8022a37c);
    uint32_t s = ctx->r[3], show = ctx->r[4];
    orig_8022a37c(ctx, mem);
    int i = find(s);
    if (!show || i < 0) return;
    uint32_t b = extra[i].button, h = s + SCR_HELP, o = s + SCR_OPTIONS, t = s + SCR_TSG;
    float row = rdf(o + W_Y) - rdf(h + W_Y), up = row * 0.5f;
    static const uint32_t grid[] = { 0x3Cu, SCR_OPTIONS, SCR_TSG, SCR_HELP };
    for (int k = 0; k < 4; k++) {
        uint32_t g = s + grid[k];
        call_xy(ctx, vslot(g, VT_SET_POS), g, rdf(g + W_X), rdf(g + W_Y) - up);
    }
    set_label(ctx, b);
    call2(ctx, vslot(b, VT_SET_STATE), b, 0);
    call_xy(ctx, BUTTON_SET_SIZE, b, rdf(h + BTN_W), rdf(h + BTN_H));
    call_xy(ctx, vslot(b, VT_SET_POS), b, (rdf(h + W_X) + rdf(t + W_X)) * 0.5f, rdf(o + W_Y) + row);
}

// press callback of the screen (a member function pointer the constructor registers)
HLE(8022ad54)
{
    HLE_ENTER(8022ad54);
    uint32_t s = ctx->r[3], ev = ctx->r[4];
    int i = find(s);
    if (getenv("GBWII_PAUSEMENU_LOG"))
        printf("pausemenu: event %08x: %08x %08x %08x %08x %08x\n", ev, rd32(ev), rd32(ev + 4), rd32(ev + 8), rd32(ev + 12), rd32(ev + 16));
    if (i < 0 || rd32(ev) != EV_RELEASE_VTABLE || rd32(ev + EV_ID) != rd32(extra[i].button + W_ID)) {
        orig_8022ad54(ctx, mem);
        return;
    }
    uint32_t mgr = rd32(rd32(GAME_PTR) + SCREEN_MGR_OFF), top = call2(ctx, TOP_SCREEN, mgr, 0xFFFFFFFFu);
    if (rd32(PAUSE_TYPE) == rd32(top) && rd32(s + SCR_STATE) == 3) {
        pausemenu_req_settings = 1;
        printf("pausemenu: PC Settings selected (retrace %u)\n", vi_retrace_count);
    }
    ctx->r[3] = 0;
}

// per-button fade of the draw: the new button takes the same alpha as Help
HLE(8022b584)
{
    HLE_ENTER(8022b584);
    uint32_t alpha = ctx->r[3], btn = ctx->r[4];
    orig_8022b584(ctx, mem);
    for (int i = 0; i < MAX_SCREENS; i++) {
        if (!extra[i].screen || btn != extra[i].screen + SCR_HELP) continue;
        gargs a = { .r = { alpha, extra[i].button }, .nr = 2 };
        gcall(ctx, orig_8022b584, 0, &a);
    }
}

// BEGIN ORIG 80228fd4 80229c18 8022a37c 8022ad54 8022b584
// END ORIG
