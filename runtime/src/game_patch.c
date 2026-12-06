// game_patch.c: widescreen, frame-rate cap, logo skip, FOV and language through guest data writes and three overrides
// SPDX-License-Identifier: GPL-3.0-or-later
#include <math.h>
#include <stdlib.h>
#pragma GCC diagnostic ignored "-Wunused-label"
#include "rt.h"
#include "funcs.h"
#include "game_patch.h"
#include "game_tweaks.h"
#include "game_extras.h"
#include "settings.h"
#include "game_camera.h"
#include "gfx.h"
#include "gfx_interp.h"

#define LOCK30      0x80764F14u     // byte: 1 = 30 Hz limiter target, 0 = 1024 Hz
#define VSYNC       0x80764F10u     // int: the swap 0x8001EB9C waits for one retrace when set
#define WS_FLAG     0x807675B0u     // isWideScreen() value, set once from SCGetAspectRatio
#define G_DT        0x80767B38u     // frame dt in s, before the debug time scale
#define F_THIRTIETH 0x3D088889u
#define F_SIXTIETH  0x3C888889u
#define BONESIM_MIN 0x80769DECu     // bonesim.cpp 0x8009A684 clamps dt to [1/60, 1/30]
// Each 1/30 below is a literal with one reader (dolscan refs), so writing it acts as an instruction patch.
static const uint32_t dt_consts[] = {
    0x8076B3A4u,    // CGame::update 0x8019B8B8 -> CPhysics::step
    0x8076A430u,    // second physics world 0x800ECDC0
    0x8076B014u,    // CWaterActorBase::process 0x8017B098
    0x8076BAECu,    // CRFProtonBeam::process 0x801DE9F8
};

int gw_widescreen = 1, gw_fps_cap = 30, gw_skip_logos;
static int cfg_done, env_ws = -1, env_fps = -1, env_logos = -1;

static int valid_cap(int v) { return v == 60 || v == 120 || v == 0 ? v : 30; }

// gbwii.ini values, followed live. The environment variables stay as test overrides.
void game_cfg_load(void)
{
    const char *s;
    if ((s = getenv("GBWII_WIDESCREEN"))) env_ws = atoi(s) != 0;
    if ((s = getenv("GBWII_FPS"))) env_fps = valid_cap(atoi(s));
    if ((s = getenv("GBWII_SKIPLOGOS"))) env_logos = atoi(s) != 0;
    cfg_done = 1;
    gw_widescreen = env_ws >= 0 ? env_ws : settings.widescreen != 0;
    gw_fps_cap = env_fps >= 0 ? env_fps : gi_guest_cap(valid_cap(settings.fps_cap));
    gw_skip_logos = env_logos >= 0 ? env_logos : settings.skip_logos != 0;
    printf("game: widescreen %d, fps cap %d, skip logos %d\n", gw_widescreen, gw_fps_cap, gw_skip_logos);
}

static void cfg(void)
{
    if (!cfg_done) game_cfg_load();
    if (env_ws < 0) gw_widescreen = settings.widescreen != 0;
    // interpolation keeps the game at 30 and takes fps_cap as the display rate
    if (env_fps < 0) gw_fps_cap = gi_guest_cap(valid_cap(settings.fps_cap));
}

int game_aspect(void) { cfg(); return gw_widescreen != 0; }

// SC language for the disc's three languages; the game maps it at boot (0x8000F5D4) and keeps it.
static int lang_running = -1;

int game_language(void)
{
    static const int sc[3] = {1, 3, 4};
    const char *e = getenv("GBWII_LANG");
    int l = e ? atoi(e) : settings.language;
    if (l < 0 || l > 2) l = 0;
    if (lang_running < 0) lang_running = l;
    return sc[lang_running];
}

int game_language_running(void) { return lang_running; }

// ---- field of view ----

#define CAM_FOV 0x807655ACu     // lens in mm on 36 mm film: every gameplay camera style copies it to view+0x1C
static float fov_lens_game;

static float lens_to_deg(float mm) { return 2.0f * atanf(18.0f / mm) * 57.29578f; }

float game_fov_default(void) { return fov_lens_game > 0 ? lens_to_deg(fov_lens_game) : 0; }

static void fov_frame(void)
{
    if (fov_lens_game <= 0) {
        float l = ppc_u2f(rd32(CAM_FOV));
        if (!(l > 1.0f && l < 500.0f)) return;
        fov_lens_game = l;
        printf("game: camera lens %.1f mm, horizontal fov %.1f degrees\n", (double)l, (double)lens_to_deg(l));
    }
    float deg = settings.fov, lens = fov_lens_game;
    if (deg >= 30.0f && deg <= 140.0f) lens = 18.0f / tanf(deg * 0.5f / 57.29578f);
    if (ppc_u2f(rd32(CAM_FOV)) != lens) wr32(CAM_FOV, ppc_f2u(lens));
}

// Guest sleep to a fixed cadence. A late frame starts a new cadence: no catch-up burst.
static void pace(ppc_ctx *ctx, uint8_t *mem, unsigned hz)
{
    static uint64_t next;
    uint64_t per = 60750000ull / hz, now = rt_ticks(), base = now;
    if (now < next && next - now <= per) {
        uint32_t r3 = R(3), r4 = R(4);
        R(3) = (uint32_t)((next - now) >> 32);
        R(4) = (uint32_t)(next - now);
        fn_8038552c(ctx, mem);
        R(3) = r3;
        R(4) = r4;
        base = next;
    }
    next = base + per;
}

static void frame_pre(ppc_ctx *ctx, uint8_t *mem)
{
    static int last = 30;
    gx_frame_mark();
    cfg();
    int cap = gw_fps_cap;
    wr32(WS_FLAG, gw_widescreen != 0);
    if (cap != 30) {
        // Set every frame: the loading screens save and restore LOCK30 around their own loop.
        wr8(LOCK30, 0);
        wr32(VSYNC, cap == 60);
        if (cap == 120) pace(ctx, mem, 120);
        else if (cap == 0) pace(ctx, mem, 500);   // keeps the whole-ms frame dt above 0
    } else if (last != 30) {
        wr8(LOCK30, 1);
        wr32(VSYNC, 1);
        for (unsigned i = 0; i < sizeof dt_consts / 4; i++) wr32(dt_consts[i], F_THIRTIETH);
        wr32(BONESIM_MIN, F_SIXTIETH);
    }
    last = cap;
}

static void frame_post(void)
{
    if (gw_fps_cap == 30) return;
    // The shipped step is the most these readers get. A long step makes the proton beam spline NaN,
    // and its length walk 0x8013BD4C then recurses until the main stack runs over .bss.
    static float test_dt = -1;
    if (test_dt < 0) test_dt = getenv("GBWII_TEST_SIM_DT_MS") ? (float)atof(getenv("GBWII_TEST_SIM_DT_MS")) / 1000 : 0;
    float f = test_dt > 0 ? test_dt : ppc_u2f(rd32(G_DT));
    if (!(f <= 1.0f / 30)) f = 1.0f / 30;
    uint32_t dt = ppc_f2u(f);
    for (unsigned i = 0; i < sizeof dt_consts / 4; i++) wr32(dt_consts[i], dt);
    // Above 60 fps the lower clamp would run the bone springs fast.
    wr32(BONESIM_MIN, ppc_f2u(f > 1.0f / 60 ? 1.0f / 60 : f < 0.001f ? 0.001f : f));
}

static void orig_8019c440(ppc_ctx *ctx, uint8_t *mem)
{
    uint32_t ea = 0; (void)ea;
    PPC_ENTRY_POLL();
L_8019c440:
    ea = R(1) + 0xFFFFFFC0u;
    ppc_st32(mem, ea, R(1));
    R(1) = ea;
    R(0) = ctx->lr;
    ea = R(1) + 0x44u;
    ppc_st32(mem, ea, R(0));
    ea = R(1) + 0x3Cu;
    ppc_st32(mem, ea, R(31));
    ea = R(1) + 0x38u;
    ppc_st32(mem, ea, R(30));
    R(30) = R(3) | R(3);
    ea = R(13) + 0xFFFF8174u;
    R(0) = ppc_ld8(mem, ea);
    ppc_cmps(ctx, 0, (int32_t)R(0), (int32_t)0);
    if ((ctx->cr[0] & 2)) { goto L_8019c46c; }
    ea = R(2) + 0xFFFFA34Cu;
    PS0(1) = PS1(1) = (double)ppc_u2f(ppc_ld32(mem, ea));
    goto L_8019c470;
L_8019c46c:
    ea = R(2) + 0xFFFFA340u;
    PS0(1) = PS1(1) = (double)ppc_u2f(ppc_ld32(mem, ea));
L_8019c470:
    ctx->lr = 0x8019C474u;
    fn_800d9578(ctx, mem);
    ea = R(13) + 0xFFFFA698u;
    PS0(1) = PS1(1) = (double)ppc_u2f(ppc_ld32(mem, ea));
    ea = R(30) + 0x1A0u;
    PS0(0) = PS1(0) = (double)ppc_u2f(ppc_ld32(mem, ea));
    { double t = ppc_rs(PS0(1) - PS0(0)); PS0(0) = PS1(0) = t; }
    ea = R(13) + 0xFFFFA698u;
    ppc_st32(mem, ea, ppc_f2u((float)PS0(0)));
    ea = R(13) + 0xFFFFB260u;
    R(0) = ppc_ld32(mem, ea);
    ppc_cmps(ctx, 0, (int32_t)R(0), (int32_t)0);
    if ((ctx->cr[0] & 2)) { goto L_8019c4ac; }
    ea = R(2) + 0xFFFFA350u;
    PS0(1) = PS1(1) = (double)ppc_u2f(ppc_ld32(mem, ea));
    ea = R(13) + 0xFFFF87BCu;
    PS0(0) = PS1(0) = (double)ppc_u2f(ppc_ld32(mem, ea));
    { double t = ppc_rs(PS0(1) / PS0(0)); PS0(0) = PS1(0) = t; }
    PS0(0) = ppc_u2d(ppc_fctiw(PS0(0), 1));
    ea = R(1) + 0x8u;
    ppc_st64(mem, ea, ppc_d2u(PS0(0)));
    ea = R(1) + 0xCu;
    R(0) = ppc_ld32(mem, ea);
    ea = R(13) + 0xFFFFAD9Cu;
    ppc_st32(mem, ea, R(0));
L_8019c4ac:
    ea = R(13) + 0xFFFFAD9Cu;
    R(0) = ppc_ld32(mem, ea);
    ea = R(2) + 0xFFFFA310u;
    PS0(1) = ppc_u2d(ppc_ld64(mem, ea));
    R(0) = R(0) ^ 0x80000000u;
    ea = R(1) + 0x14u;
    ppc_st32(mem, ea, R(0));
    R(31) = 0u + 0x43300000u;
    ea = R(1) + 0x10u;
    ppc_st32(mem, ea, R(31));
    ea = R(1) + 0x10u;
    PS0(0) = ppc_u2d(ppc_ld64(mem, ea));
    { double t = ppc_rs(PS0(0) - PS0(1)); PS0(1) = PS1(1) = t; }
    ea = R(2) + 0xFFFFA350u;
    PS0(0) = PS1(0) = (double)ppc_u2f(ppc_ld32(mem, ea));
    { double t = ppc_rs(PS0(1) / PS0(0)); PS0(0) = PS1(0) = t; }
    ea = R(30) + 0x1ACu;
    ppc_st32(mem, ea, ppc_f2u((float)PS0(0)));
    ea = R(13) + 0xFFFFAD98u;
    ppc_st32(mem, ea, ppc_f2u((float)PS0(0)));
    ea = R(13) + 0xFFFF85A0u;
    R(3) = ppc_ld32(mem, ea);
    { double t = ppc_rs(PS0(0)); PS0(1) = PS1(1) = t; }
    ctx->lr = 0x8019C4E8u;
    fn_8011eb14(ctx, mem);
    ea = R(13) + 0xFFFF85A0u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = 0u + 0x5u;
    ctx->lr = 0x8019C4F4u;
    fn_8011ed84(ctx, mem);
    ea = R(13) + 0xFFFFAD9Cu;
    R(0) = ppc_ld32(mem, ea);
    ea = R(2) + 0xFFFFA310u;
    PS0(2) = ppc_u2d(ppc_ld64(mem, ea));
    R(0) = R(0) ^ 0x80000000u;
    ea = R(1) + 0x1Cu;
    ppc_st32(mem, ea, R(0));
    ea = R(1) + 0x18u;
    ppc_st32(mem, ea, R(31));
    ea = R(1) + 0x18u;
    PS0(0) = ppc_u2d(ppc_ld64(mem, ea));
    { double t = ppc_rs(PS0(0) - PS0(2)); PS0(0) = PS1(0) = t; }
    { double t = ppc_muls(PS0(0), PS0(1)); PS0(0) = PS1(0) = t; }
    PS0(0) = ppc_u2d(ppc_fctiw(PS0(0), 1));
    ea = R(1) + 0x20u;
    ppc_st64(mem, ea, ppc_d2u(PS0(0)));
    ea = R(1) + 0x24u;
    R(0) = ppc_ld32(mem, ea);
    ea = R(13) + 0xFFFFAD9Cu;
    ppc_st32(mem, ea, R(0));
    R(0) = R(0) ^ 0x80000000u;
    ea = R(1) + 0x2Cu;
    ppc_st32(mem, ea, R(0));
    ea = R(1) + 0x28u;
    ppc_st32(mem, ea, R(31));
    ea = R(1) + 0x28u;
    PS0(0) = ppc_u2d(ppc_ld64(mem, ea));
    { double t = ppc_rs(PS0(0) - PS0(2)); PS0(1) = PS1(1) = t; }
    ea = R(2) + 0xFFFFA350u;
    PS0(0) = PS1(0) = (double)ppc_u2f(ppc_ld32(mem, ea));
    { double t = ppc_rs(PS0(1) / PS0(0)); PS0(0) = PS1(0) = t; }
    ea = R(30) + 0x1A0u;
    ppc_st32(mem, ea, ppc_f2u((float)PS0(0)));
    ea = R(13) + 0xFFFFA698u;
    PS0(1) = PS1(1) = (double)ppc_u2f(ppc_ld32(mem, ea));
    { double t = ppc_rs(PS0(0)); PS0(0) = PS1(0) = t; }
    { double t = ppc_rs(PS0(1) + PS0(0)); PS0(0) = PS1(0) = t; }
    ea = R(13) + 0xFFFFA698u;
    ppc_st32(mem, ea, ppc_f2u((float)PS0(0)));
    ea = R(1) + 0x3Cu;
    R(31) = ppc_ld32(mem, ea);
    ea = R(1) + 0x38u;
    R(30) = ppc_ld32(mem, ea);
    ea = R(1) + 0x44u;
    R(0) = ppc_ld32(mem, ea);
    ctx->lr = R(0);
    R(1) = R(1) + 0x40u;
    return;
}

// CPhysics frames per second (step rate / 2 = 30). The character motor 0x801D4DD0 turns its
// frame displacement into a velocity with it, so it must follow the frame dt when that drives physics.
HLE(800ed3ac)
{
    HLE_ENTER(800ed3ac);
    float r = ppc_u2f(rd32(R(3) + 0x980)) * 0.5f, dt = ppc_u2f(rd32(dt_consts[0]));
    if (gw_fps_cap != 30 && dt > 0.0f) r = 1.0f / dt;
    PS0(1) = PS1(1) = r;
}

// CGame frame-time update (vtable slot 0x194): the limiter, then the frame dt.
HLE(8019c440)
{
    HLE_ENTER(8019c440);
    camera_frame_start(ctx, mem);
    frame_pre(ctx, mem);
    fov_frame();
    tweaks_tick();
    extras_tick();
    orig_8019c440(ctx, mem);
    frame_post();
}

// Boot: queues the six logo videos, then CGame::loadStateAndRun. Copy of the lifted body.
void fn_8019f084(ppc_ctx *ctx, uint8_t *mem)
{
    uint32_t ea = 0; (void)ea;
    PPC_ENTRY_POLL();
L_8019f084:
    ea = R(1) + 0xFFFFFFF0u;
    ppc_st32(mem, ea, R(1));
    R(1) = ea;
    R(0) = ctx->lr;
    ea = R(1) + 0x14u;
    ppc_st32(mem, ea, R(0));
    ea = R(1) + 0xCu;
    ppc_st32(mem, ea, R(31));
    ctx->lr = 0x8019F098u;
    fn_8019eb1c(ctx, mem);
    tweaks_boot();
    ppc_cmps(ctx, 0, (int32_t)R(3), (int32_t)0);
    if ((ctx->cr[0] & 2)) { goto L_8019f250; }
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    ea = R(3) + 0x224u;
    R(3) = ppc_ld32(mem, ea);
    ea = R(3) + 0x0u;
    R(12) = ppc_ld32(mem, ea);
    ea = R(12) + 0xCu;
    R(12) = ppc_ld32(mem, ea);
    ctx->ctr = R(12);
    ctx->lr = 0x8019F0B8u; ppc_call(ctx, mem, ctx->ctr);
    R(3) = 0u + 0x80490000u;
    R(31) = R(3) + 0x6B88u;
    R(3) = R(31) + 0x147Eu;
    ctx->lr = 0x8019F0C8u;
    fn_80132360(ctx, mem);
    R(4) = R(3) | R(3);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    ea = R(3) + 0x224u;
    R(3) = ppc_ld32(mem, ea);
    ea = R(3) + 0x0u;
    R(12) = ppc_ld32(mem, ea);
    ea = R(12) + 0x2Cu;
    R(12) = ppc_ld32(mem, ea);
    ctx->ctr = R(12);
    ctx->lr = 0x8019F0E4u; ppc_call(ctx, mem, ctx->ctr);
    ea = R(13) + 0xFFFFAC90u;
    R(3) = ppc_ld32(mem, ea);
    ctx->lr = 0x8019F0ECu;
    fn_800f6548(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    ea = R(3) + 0x0u;
    R(12) = ppc_ld32(mem, ea);
    ea = R(12) + 0x18u;
    R(12) = ppc_ld32(mem, ea);
    ctx->ctr = R(12);
    ctx->lr = 0x8019F100u; ppc_call(ctx, mem, ctx->ctr);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    ctx->lr = 0x8019F108u;
    fn_801a8554(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    ctx->lr = 0x8019F110u;
    fn_800db830(ctx, mem);
    ctx->lr = 0x8019F114u;
    fn_80075d48(ctx, mem);
    if ((cfg(), gw_skip_logos)) { printf("game: logo videos skipped\n"); goto L_8019f240; }
    ppc_cmps(ctx, 0, (int32_t)R(3), (int32_t)0);
    if ((ctx->cr[0] & 2)) { goto L_8019f1b0; }
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x1489u;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F134u;
    fn_800db89c(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x1499u;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F14Cu;
    fn_800db89c(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x14A7u;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F164u;
    fn_800db89c(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x14B4u;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F17Cu;
    fn_800db89c(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x14BFu;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F194u;
    fn_800db89c(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x14CCu;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F1ACu;
    fn_800db89c(ctx, mem);
    goto L_8019f240;
L_8019f1b0:
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x14DCu;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F1C8u;
    fn_800db89c(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x14E9u;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F1E0u;
    fn_800db89c(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x14F4u;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F1F8u;
    fn_800db89c(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x14FEu;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F210u;
    fn_800db89c(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x1506u;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F228u;
    fn_800db89c(ctx, mem);
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    R(4) = R(31) + 0x1510u;
    R(5) = 0u + 0xFFFFFFFFu;
    R(6) = 0u + 0x1u;
    R(7) = 0u + 0x0u;
    ctx->lr = 0x8019F240u;
    fn_800db89c(ctx, mem);
L_8019f240:
    ea = R(13) + 0xFFFFB898u;
    R(3) = ppc_ld32(mem, ea);
    ctx->lr = 0x8019F248u;
    fn_8019a0dc(ctx, mem);
    ctx->lr = 0x8019F24Cu;
    fn_80070d34(ctx, mem);
    ctx->lr = 0x8019F250u;
    fn_8019ea4c(ctx, mem);
L_8019f250:
    ea = R(1) + 0xCu;
    R(31) = ppc_ld32(mem, ea);
    ea = R(1) + 0x14u;
    R(0) = ppc_ld32(mem, ea);
    ctx->lr = R(0);
    R(1) = R(1) + 0x10u;
    return;
}
