// game_coop4.c: third and fourth hero at each level start, each with its own rookie
// SPDX-License-Identifier: GPL-3.0-or-later
// The orig_ copies must count entries like the lifted bodies, or the guest clock shifts.
#define PPC_POLL 1
#pragma GCC diagnostic ignored "-Wunused-label"
#include <string.h>
#include "rt.h"
#include "funcs.h"
#include "mp_input.h"
#include "settings.h"

#define LEVEL_START_COOP_LR 0x8019AB24u // 0x8019a974 spawns P2 with enterCoOpMode
#define LEVEL_START_ROW_LR 0x8019AB44u  // then it puts P2 in row 1, which packs the rows first
#define GAME_PTR 0x80768638u            // r13-0x4768
#define HERO_COUNT 0x807679E4u          // r13-0x53bc, heroes in players[] (0x805AC3D8, 4 rows of 0x48)
#define PROFILE_OFF 0x1F8BCu            // profile; +8 = gender, 0 = male
#define CIT_MALE 0x804978D9u
#define CIT_FEMALE 0x804978E8u
#define NUM_HEROS_THUNK_LR 0x80196464u // the script native; its one caller is global.dante CheckForCoop
#define SCRIPT_WARP_LR 0x800CE378u     // the script native that warps an actor to a waypoint
#define SCRIPT_WARPTO_LR 0x8014C790u   // the script native that warps an actor to a position
#define PLAYERS 0x805AC3DCu             // players[i].character at +0x48 i
#define GAME_SET_HERO 0xD4u             // game vf 0x800da134 (game, character, row): players[row] = character

static void orig_80297e74(ppc_ctx *ctx, uint8_t *mem);
static void orig_800da134(ppc_ctx *ctx, uint8_t *mem);
static void orig_80197c40(ppc_ctx *ctx, uint8_t *mem);
static void orig_80150430(ppc_ctx *ctx, uint8_t *mem);
static void orig_80150418(ppc_ctx *ctx, uint8_t *mem);
static void orig_801c1a38(ppc_ctx *ctx, uint8_t *mem);
static void orig_801c1868(ppc_ctx *ctx, uint8_t *mem);
static void orig_801c19c4(ppc_ctx *ctx, uint8_t *mem);
static void orig_801c18d0(ppc_ctx *ctx, uint8_t *mem);
static void orig_801c1834(ppc_ctx *ctx, uint8_t *mem);
static void orig_801cf344(ppc_ctx *ctx, uint8_t *mem);
static void orig_801ceddc(ppc_ctx *ctx, uint8_t *mem);
static void orig_801cee84(ppc_ctx *ctx, uint8_t *mem);
static void orig_8014c6c8(ppc_ctx *ctx, uint8_t *mem);
static void orig_80184b10(ppc_ctx *ctx, uint8_t *mem);
static void orig_80216b38(ppc_ctx *ctx, uint8_t *mem);

static uint32_t pend_mgr, pend_wp;

int coop4_heroes(void)
{
    int n = settings.coop_players;
    if (!mp_two_players || n < 2) return 1;
    return n > MP_CHANNELS ? MP_CHANNELS : n;
}

// Auto gives P3 the rookie of P1 and P4 the rookie of P2, as game_hub_coop.c picks them.
static uint32_t slot_cit(int i)
{
    int c1 = settings.coop_char[0], c2 = settings.coop_char[1], c = settings.coop_char[i];
    int m1 = c1 ? c1 == COOP_CHAR_MALE : rd32(rd32(rd32(GAME_PTR) + PROFILE_OFF) + 8) == 0;
    int m2 = c2 ? c2 == COOP_CHAR_MALE : !m1;
    int male = c ? c == COOP_CHAR_MALE : i == 2 ? m1 : m2;
    return male ? CIT_MALE : CIT_FEMALE;
}

// enterCoOpMode asserts one hero. Its add-hero step counts players[] again, so a count of 1 at entry is safe.
static uint32_t spawn(ppc_ctx *ctx, uint32_t mgr, uint32_t cit, uint32_t wp, int row)
{
    uint32_t sp = (ctx->r[1] - 0x400) & ~0xFu;
    wr32(sp, ctx->r[1]);
    ctx->r[1] = sp;
    wr32(HERO_COUNT, 1);
    ctx->r[3] = mgr, ctx->r[4] = cit, ctx->r[5] = wp;
    ctx->lr = 0;
    orig_80297e74(ctx, gmem);
    uint32_t ch = ctx->r[3], game = rd32(GAME_PTR);
    ctx->r[1] = sp;
    ctx->r[3] = game, ctx->r[4] = ch, ctx->r[5] = (uint32_t)row;
    ctx->lr = 0;
    ppc_call(ctx, gmem, rd32(rd32(game) + GAME_SET_HERO));
    return ch;
}

// enterCoOpMode. At a level start P3 and P4 come after P2 has its row, or packing the rows drops one.
HLE(80297e74)
{
    uint32_t lr = ctx->lr, mgr = ctx->r[3], wp = ctx->r[5];
    orig_80297e74(ctx, mem);
    if (lr == LEVEL_START_COOP_LR && coop4_heroes() > 2) pend_mgr = mgr, pend_wp = wp;
}

// Game vf 0xD4, set hero row
HLE(800da134)
{
    uint32_t lr = ctx->lr;
    orig_800da134(ctx, mem);
    if (lr != LEVEL_START_ROW_LR || !pend_mgr) return;
    ppc_ctx save;
    memcpy(&save, ctx, sizeof save);
    for (int i = 2; i < coop4_heroes(); i++) {
        uint32_t ch = spawn(ctx, pend_mgr, slot_cit(i), pend_wp, i);
        printf("coop4: P%d spawns, character %08x, heroes %u (retrace %u)\n", i + 1, ch, rd32(HERO_COUNT), vi_retrace_count);
    }
    pend_mgr = 0;
    memcpy(ctx, &save, sizeof save);
}

// getNumHeros. CheckForCoop wants exactly 2, so the script reads 2 and keeps hero2 and the split screen.
HLE(80197c40)
{
    uint32_t lr = ctx->lr;
    orig_80197c40(ctx, mem);
    if (lr == NUM_HEROS_THUNK_LR && (int32_t)ctx->r[3] > 2) ctx->r[3] = 2;
}

int hubcoop_in_hub(void);

// Runs the same warp again for hero rows first..n-1, with the args r4 and r5 of the script's call.
static void warp_rest(ppc_ctx *ctx, uint8_t *mem, void (*fn)(ppc_ctx *, uint8_t *), int first, uint32_t r4, uint32_t r5)
{
    ppc_ctx save;
    memcpy(&save, ctx, sizeof save);
    for (int i = first; i < coop4_heroes(); i++) {
        uint32_t h = rd32(PLAYERS + 0x48u * (uint32_t)i);
        if (!h) continue;
        ctx->r[1] = (save.r[1] - 0x400) & ~0xFu;
        wr32(ctx->r[1], save.r[1]);
        ctx->r[3] = h, ctx->r[4] = r4, ctx->r[5] = r5, ctx->lr = 0;
        fn(ctx, mem);
    }
    memcpy(ctx, &save, sizeof save);
}

// CActorBase::warpToActor. When a script moves hero2, P3 and P4 go to the same place.
// In the Firehouse the script moves only hero, so all the other heroes go with it.
HLE(80150430)
{
    uint32_t lr = ctx->lr, a = ctx->r[3], to = ctx->r[4], r5 = ctx->r[5];
    orig_80150430(ctx, mem);
    if (lr != SCRIPT_WARP_LR) return;
    if (coop4_heroes() > 2 && a == rd32(PLAYERS + 0x48)) warp_rest(ctx, mem, orig_80150430, 2, to, r5);
    else if (a == rd32(PLAYERS) && hubcoop_in_hub()) warp_rest(ctx, mem, orig_80150430, 1, to, r5);
}

// CActorBase::warpTo(actor, position, orientation). The Firehouse script moves hero with this too.
HLE(80150418)
{
    uint32_t lr = ctx->lr, a = ctx->r[3], pos = ctx->r[4], dir = ctx->r[5];
    orig_80150418(ctx, mem);
    if (lr == SCRIPT_WARPTO_LR && a == rd32(PLAYERS) && hubcoop_in_hub()) warp_rest(ctx, mem, orig_80150418, 1, pos, dir);
}

// ---- The scripts know only hero and hero2. P3 and P4 act as part of hero2. ----

typedef void (*native_fn)(ppc_ctx *ctx, uint8_t *mem);

static int is_hero2(uint32_t a) { return coop4_heroes() > 2 && a && a == rd32(PLAYERS + 0x48); }

// Calls a native thunk for hero row i with the args block [w0, w1]. Returns the new w0 (the result slot of a getter).
static uint32_t call_native(ppc_ctx *ctx, native_fn fn, uint32_t w0, uint32_t w1)
{
    ppc_ctx save;
    memcpy(&save, ctx, sizeof save);
    uint32_t sp = (save.r[1] - 0x400) & ~0xFu, a = sp + 0x100;
    wr32(sp, save.r[1]);
    wr32(a, w0), wr32(a + 4, w1);
    ctx->r[1] = sp, ctx->r[3] = a, ctx->lr = 0;
    fn(ctx, gmem);
    uint32_t r = rd32(a);
    memcpy(ctx, &save, sizeof save);
    return r;
}

// A setter on hero2 ([this, value]) is done again on P3 and P4.
static void mirror(ppc_ctx *ctx, native_fn fn, uint32_t self, uint32_t v)
{
    if (!is_hero2(self)) return;
    for (int i = 2; i < coop4_heroes(); i++) {
        uint32_t h = rd32(PLAYERS + 0x48u * (uint32_t)i);
        if (h) call_native(ctx, fn, h, v);
    }
}

#define MIRROR(addr) HLE(addr) { uint32_t s = rd32(ctx->r[3]), v = rd32(ctx->r[3] + 4); orig_##addr(ctx, mem); mirror(ctx, orig_##addr, s, v); }
MIRROR(801c1a38) // setDeathEvent: CP_hero_onDeath then runs for P3 and P4 too
MIRROR(801c18d0) // setHitPoints
MIRROR(801c1834) // setInvulnerableFlag
MIRROR(801cf344) // setFaction
MIRROR(801ceddc) // resurrect
MIRROR(801cee84) // warpCamera
MIRROR(8014c6c8) // setDamageFilterEvent

// getHitPoints ([result, this]): a downed hero2 reads the best HP of P2..P4, so the checkpoint waits for all of them.
HLE(801c1868)
{
    uint32_t a = ctx->r[3], self = rd32(a + 4);
    orig_801c1868(ctx, mem);
    if (!is_hero2(self)) return;
    uint32_t best = rd32(a);
    float b, f;
    memcpy(&b, &best, 4);
    for (int i = 2; i < coop4_heroes(); i++) {
        uint32_t h = rd32(PLAYERS + 0x48u * (uint32_t)i), w = h ? rd32(h + 0x199C) : 0;
        memcpy(&f, &w, 4);
        if (h && f > b) b = f, best = w;
    }
    wr32(a, best);
}

// isDead ([result, this]): hero2 is dead only when P2, P3 and P4 are all dead.
HLE(801c19c4)
{
    uint32_t a = ctx->r[3], self = rd32(a + 4);
    orig_801c19c4(ctx, mem);
    if (!is_hero2(self) || !rd32(a)) return;
    int dead = 1;
    for (int i = 2; i < coop4_heroes() && dead; i++) {
        uint32_t h = rd32(PLAYERS + 0x48u * (uint32_t)i);
        if (h && !call_native(ctx, orig_801c19c4, 0, h)) dead = 0;
    }
    wr32(a, (uint32_t)dead);
}

// ---- Pause and end screens: the P1 damage line also shows P3, the P2 line also shows P4. ----

#define PAUSE_P1_LR 0x8022AAD8u // cPauseScreen sets the P1 and P2 damage texts; this = r31, currency chars at +0x804
#define PAUSE_P2_LR 0x8022AB4Cu
#define PAUSE_LABEL1 0xD64u     // "Player 1:" and "Player 2:" text objects of the pause screen
#define PAUSE_LABEL2 0xEECu
#define END_P1_LR 0x80207BDCu   // cEndLevelScreen, currency chars at +0xE99
#define END_P2_LR 0x80207C14u
#define LSM_DAMAGE 0x6Cu        // lsm+0x6C: property damage of each player row, 4 floats
#define MONEY_FMT 0x80213A28u   // (buf, size, f1 value, 0, three currency chars)

// Formats the damage of hero row i into guest buffer buf with the screen's currency chars.
static void money(ppc_ctx *ctx, uint32_t sp, uint32_t buf, uint32_t cur, int i)
{
    uint32_t lsm = rd32(rd32(GAME_PTR) + 0x224), dmg = rd32(lsm + LSM_DAMAGE + 4u * (uint32_t)i);
    float fd;
    memcpy(&fd, &dmg, 4);
    ctx->r[1] = sp, ctx->r[3] = buf, ctx->r[4] = 0x100, ctx->r[5] = 0, ctx->lr = 0;
    for (int k = 0; k < 3; k++) ctx->r[6 + k] = (uint32_t)(int32_t)(int8_t)rd8(cur + (uint32_t)k);
    ctx->f[1].ps0 = ctx->f[1].ps1 = fd;
    ppc_call(ctx, gmem, MONEY_FMT);
}

static int gstr(uint32_t a, char *t, int k, int max)
{
    while (k < max && rd8(a)) t[k++] = (char)rd8(a++);
    t[k] = 0;
    return k;
}

// Text object set from a C string. The pause value is right-aligned and would cover its label,
// so with 3 or 4 players the labels go blank and each value line reads "P1 $x   P3 $y".
HLE(80184b10)
{
    uint32_t lr = ctx->lr, cur = 0, label = 0;
    int row = -1, n = coop4_heroes(), pause = lr == PAUSE_P1_LR || lr == PAUSE_P2_LR;
    if (lr == PAUSE_P1_LR || lr == END_P1_LR) row = 0;
    if (lr == PAUSE_P2_LR || lr == END_P2_LR) row = 1;
    if (pause) cur = ctx->r[31] + 0x804, label = ctx->r[31] + (row ? PAUSE_LABEL2 : PAUSE_LABEL1);
    if (lr == END_P1_LR || lr == END_P2_LR) cur = ctx->r[31] + 0xE99;
    if (row < 0 || n <= 2 || (!pause && row + 2 >= n)) { orig_80184b10(ctx, mem); return; }
    ppc_ctx save;
    memcpy(&save, ctx, sizeof save);
    uint32_t sp = (save.r[1] - 0x400) & ~0xFu, num = sp + 0x100, out = sp + 0x200;
    wr32(sp, save.r[1]);
    char t[0x100];
    int k = pause ? snprintf(t, sizeof t, "P%d ", row + 1) : 0;
    k = gstr(save.r[4], t, k, 0x60);
    if (row + 2 < n) {
        money(ctx, sp, num, cur, row + 2);
        k += snprintf(t + k, sizeof t - (size_t)k, "   P%d ", row + 3);
        k = gstr(num, t, k, 0xF0);
    }
    for (int i = 0; i <= k; i++) wr8(out + (uint32_t)i, (uint8_t)t[i]);
    if (pause) {
        wr8(num, 0);
        ctx->r[1] = sp, ctx->r[3] = label, ctx->r[4] = num, ctx->lr = 0;
        orig_80184b10(ctx, mem);
    }
    memcpy(ctx, &save, sizeof save);
    ctx->r[4] = out;
    orig_80184b10(ctx, mem);
}

// ---- HUD: with quarters, the ring and the gauge of P2 to P4 go into their own quarter. ----

#define VIEW_COUNT 0x80768650u // r13-0x4750
#define HUD_ROW 0x88CCu        // cHUDScreen: hero row of this HUD
#define HUD_RING 0x8968u       // pack and health ring widget; +8 and +0xC = top left
#define HUD_GAUGE 0x8EDCu      // the gauge widget under it
#define HERO_VIEW 0x1854u      // view of the hero; +0x20 = left, +0x24 = top

static float rdf(uint32_t a) { uint32_t w = rd32(a); float f; memcpy(&f, &w, 4); return f; }
static void addf(uint32_t a, float d) { float f = rdf(a) + d; uint32_t w; memcpy(&w, &f, 4); wr32(a, w); }

// cHUDScreen update. The stock split puts these two at the left edge and P2 at half height (top and bottom views).
// With 3 or 4 views each HUD takes the P1 layout, moved by the top left of its own view.
HLE(80216b38)
{
    uint32_t hud = ctx->r[3], row = rd32(hud + HUD_ROW);
    uint32_t h = row && row < 4 ? rd32(PLAYERS + 0x48u * row) : 0, view = h ? rd32(h + HERO_VIEW) : 0;
    if (rd32(VIEW_COUNT) < 3 || !view) { orig_80216b38(ctx, mem); return; }
    wr32(hud + HUD_ROW, 0);
    orig_80216b38(ctx, mem);
    wr32(hud + HUD_ROW, row);
    float dx = rdf(view + 0x20), dy = rdf(view + 0x24);
    addf(hud + HUD_RING + 8, dx), addf(hud + HUD_RING + 0xC, dy);
    addf(hud + HUD_GAUGE + 8, dx), addf(hud + HUD_GAUGE + 0xC, dy);
}

// BEGIN ORIG 80297e74 800da134 80197c40 80150430 80150418 801c1a38 801c1868 801c19c4 801c18d0 801c1834 801cf344 801ceddc 801cee84 8014c6c8 80184b10 80216b38
// END ORIG
