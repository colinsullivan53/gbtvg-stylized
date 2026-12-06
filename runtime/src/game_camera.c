// game_camera.c: native PC camera over the Buster Cam: pinned crosshair, mouse turn, fixed follow
// SPDX-License-Identifier: GPL-3.0-or-later
// The orig_ copies must count entries like the lifted bodies, or Wii mode shifts the interrupt timing.
#define PPC_POLL 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include "rt.h"
#include "funcs.h"
#include "settings.h"
#include "mp_input.h"
#include "game_camera.h"
#include "photo_mode.h"

#define GAME_PTR 0x80768638u
#define VIEWS 0x806CC080u
#define HUD_OFF 0x1F884u
#define SNAP_BEAM 0x807663C8u      // u8 "Snap Beam Enabled"
#define BRAIN_CURSOR_LR 0x802A22E8u // the brain update's own cursor read, once per tick
#define TURN_CLAMP_LR 0x801D4200u
#define PIN_RETRACES 20     // guest retraces with no brain tick: pause, menu or cinematic
#define SCRIPT_GAP 120
#define DEG2RAD 0.017453292f
// Proton stream end: target T3 and point P3 of CRFProtonBeam (CAMERA.md, Beam aim)
#define BEAM_T3 0xA7ECu
#define BEAM_P3 0xA810u
#define WEAPON_BEAM 0x9D4u
#define WEAPON_AIM 0x9DCu
#define WEAPON_GHOST 0xE4u          // wrangled or locked ghost
#define BRAIN_SNAP 0x1A4u           // Snap Beam ghost
#define MAX_BEAMS 4

static void orig_802a5a50(ppc_ctx *ctx, uint8_t *mem);
static void orig_802a362c(ppc_ctx *ctx, uint8_t *mem);
static void orig_80295900(ppc_ctx *ctx, uint8_t *mem);
static void orig_800f907c(ppc_ctx *ctx, uint8_t *mem);
static void orig_801e079c(ppc_ctx *ctx, uint8_t *mem);
static void orig_801de97c(ppc_ctx *ctx, uint8_t *mem);
static void orig_80295a30(ppc_ctx *ctx, uint8_t *mem);

typedef struct { uint32_t at, len; float dx, dy; } look_ev;

static struct {
    int init, mode_env, wrangle, assist, gamepad, log, beam_env;
    float sens_env, pitch_lo, pitch_hi, pos_spring;
    void (*delta)(float *dx, float *dy);
    look_ev *script;
    int nscript;
} cfg;

static float acc_x, acc_y, vcur[2];
static uint32_t last_drain, nlog;
static volatile uint32_t pin_seen;
static volatile int pin_state;
static int assist_saved;
static uint8_t assist_orig;

static float env_f(const char *n, float d) { const char *s = getenv(n); return s && *s ? (float)atof(s) : d; }

// GBWII_CAMERA_SCRIPT lines: "at RETRACE look DX DY for N" adds DX, DY counts on each of N retraces.
static void load_script(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "camera: cannot open %s\n", path); return; }
    char line[160];
    int cap = 0;
    while (fgets(line, sizeof line, f)) {
        look_ev e = { 0, 1, 0, 0 };
        if (sscanf(line, " at %u look %f %f for %u", &e.at, &e.dx, &e.dy, &e.len) < 3) continue;
        if (cfg.nscript == cap) cfg.script = realloc(cfg.script, (cap = cap ? cap * 2 : 32) * sizeof *cfg.script);
        cfg.script[cfg.nscript++] = e;
    }
    fclose(f);
    printf("camera: script %s, %d looks\n", path, cfg.nscript);
}

static void init(void)
{
    if (cfg.init) return;
    cfg.init = 1;
    const char *m = getenv("GBWII_CAMERA"), *w = getenv("GBWII_WRANGLE"), *a = getenv("GBWII_AIM_ASSIST"), *s = getenv("GBWII_CAMERA_SCRIPT");
    cfg.mode_env = m && *m ? strcasecmp(m, "wii") != 0 : -1;
    cfg.wrangle = w && !strcasecmp(w, "center") ? CAMERA_WRANGLE_CENTER : CAMERA_WRANGLE_CURSOR;
    cfg.assist = a && !strcasecmp(a, "on") ? CAMERA_ASSIST_ON : a && !strcasecmp(a, "off") ? CAMERA_ASSIST_OFF : CAMERA_ASSIST_AUTO;
    cfg.sens_env = env_f("GBWII_SENS", 0);
    cfg.pitch_lo = env_f("GBWII_PITCH_MIN", -45) * DEG2RAD;
    cfg.pitch_hi = env_f("GBWII_PITCH_MAX", 60) * DEG2RAD;
    cfg.pos_spring = env_f("GBWII_CAM_POS_SPRING", 0);
    cfg.log = (int)env_f("GBWII_CAMERA_LOG", 0);
    const char *b = getenv("GBWII_BEAM_AIM");
    cfg.beam_env = !b || !*b ? -1 : !strcasecmp(b, "classic") ? BEAM_AIM_CLASSIC : !strcasecmp(b, "locked") ? BEAM_AIM_LOCKED : BEAM_AIM_AUTO;
    if (s && *s) load_script(s);
}

void camera_set_input(void (*delta)(float *dx, float *dy)) { cfg.delta = delta; }
void camera_set_gamepad(int on) { cfg.gamepad = on; }
void camera_set_wrangle(int mode) { init(); cfg.wrangle = mode; }
void camera_set_aim_assist(int mode) { init(); cfg.assist = mode; }

// With no delta source the mouse still drives the Wii pointer, so a pinned cursor would lock the camera.
static int pc_mode(void)
{
    init();
    if (!cfg.delta && !cfg.nscript) return 0;
    return cfg.mode_env >= 0 ? cfg.mode_env : settings.camera_mode == CAM_PC;
}

static float sens(void)
{
    float s; int iv, gp;
    if (mp_camera_values(&s, &iv, &gp)) return s;
    return cfg.sens_env > 0 ? cfg.sens_env : settings.camera_sens > 0 ? settings.camera_sens : 1.0f;
}

// Deterministic mode: invert and the aim-assist device come from the tick's input record.
static int invert_y(void) { float s; int iv, gp; return mp_camera_values(&s, &iv, &gp) ? iv : settings.invert_y; }
static int gamepad(void) { float s; int iv, gp; return mp_camera_values(&s, &iv, &gp) ? gp : cfg.gamepad; }

int camera_pointer_pinned(void)
{
    return pc_mode() && pin_state && vi_retrace_count - pin_seen <= PIN_RETRACES;
}

static int gaddr(uint32_t a) { return (a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u); }

// Buster Cam on views[0] with no script camera and no cinematic that owns it.
static uint32_t play_view(void)
{
    uint32_t v = rd32(VIEWS);
    if (!gaddr(v)) return 0;
    uint32_t st = rd32(v + 0x264);
    if ((st != 0xF && st != 0x10) || rd32(v + 0x268) || (rd8(v + 0x64) && !rd8(v + 0x404))) return 0;
    return gaddr(rd32(v + 0x220)) ? v : 0;
}

// The brain of the character that views[0] follows: only it may pin or eat the mouse counts (co-op has two).
static int cam_brain(uint32_t brain)
{
    uint32_t v = rd32(VIEWS);
    return !gaddr(v) || !gaddr(brain) || rd32(brain + 0x50) == rd32(v + 0x220);
}

static int ui_reticle(void)
{
    uint32_t g = rd32(GAME_PTR), hud = gaddr(g) ? rd32(g + HUD_OFF) : 0;
    return gaddr(hud) && rd8(hud + 0x170);
}

// Local mouse player in free play: Buster Cam, turn facet on, no in-world UI cursor.
static int gameplay(uint32_t brain)
{
    if (!pc_mode() || !gaddr(brain)) return 0;
    uint32_t v = play_view();
    return v && rd32(brain + 0x50) == rd32(v + 0x220) && (rd32(brain + 0x218) & 2) && !ui_reticle();
}

static void pin(int on)
{
    if (cfg.log && on != pin_state) {
        uint32_t v = rd32(VIEWS);
        printf("camera: r=%u pinned %d (style %x script %x cine %u/%u uireticle %d)\n", vi_retrace_count, on, gaddr(v) ? rd32(v + 0x264) : 0,
               gaddr(v) ? rd32(v + 0x268) : 0, gaddr(v) ? rd8(v + 0x64) : 0, gaddr(v) ? rd8(v + 0x404) : 0, ui_reticle());
    }
    pin_state = on;
    pin_seen = vi_retrace_count;
}

static void script_delta(uint32_t from, uint32_t to, float *dx, float *dy)
{
    if (to - from > SCRIPT_GAP) return;
    for (uint32_t r = from + 1; r <= to && r > from; r++)
        for (int i = 0; i < cfg.nscript; i++)
            if (r >= cfg.script[i].at && r < cfg.script[i].at + cfg.script[i].len) *dx += cfg.script[i].dx, *dy += cfg.script[i].dy;
}

// The input code drops its own sum while unpinned; a slow frame must not lose counts.
static void drain(void)
{
    uint32_t now = vi_retrace_count;
    float dx = 0, dy = 0;
    if (cfg.delta) cfg.delta(&dx, &dy);
    else script_delta(last_drain, now, &dx, &dy);
    last_drain = now;
    acc_x += dx;
    acc_y += dy;
}

static void assist_apply(void)
{
    if (pc_mode()) {
        if (!assist_saved) assist_orig = rd8(SNAP_BEAM), assist_saved = 1;
        wr8(SNAP_BEAM, cfg.assist == CAMERA_ASSIST_ON || (cfg.assist == CAMERA_ASSIST_AUTO && gamepad()));
    } else if (assist_saved) {
        wr8(SNAP_BEAM, assist_orig);
        assist_saved = 0;
    }
}

static int guest_bool(ppc_ctx *ctx, uint8_t *mem, ppc_func fn, uint32_t a0)
{
    uint32_t lr = ctx->lr;
    ctx->r[3] = a0;
    fn(ctx, mem);
    ctx->lr = lr;
    return ctx->r[3] != 0;
}

static void log_other(uint32_t lr, int play, float x, float y)
{
    static uint32_t lrs[16];
    static int plays[16];
    int i = 0;
    while (i < 15 && lrs[i] && lrs[i] != lr) i++;
    if (lrs[i] == lr && plays[i] == play) return;
    lrs[i] = lr, plays[i] = play;
    printf("camera: r=%u cursor from %08x play %d: %.3f %.3f\n", vi_retrace_count, lr, play, x, y);
}

// H1 getCursor(brain, &x, &y): pinned at the centre, or the wrangle cursor that the mouse moves.
HLE(802a5a50)
{
    HLE_ENTER(802a5a50);
    uint32_t brain = ctx->r[3], px = ctx->r[4], py = ctx->r[5], lr = ctx->lr;
    int play = gameplay(brain);
    if (lr == BRAIN_CURSOR_LR && cam_brain(brain)) pin(play);
    if (!play) {
        orig_802a5a50(ctx, mem);
        if (cfg.log && lr != BRAIN_CURSOR_LR) log_other(lr, 0, ppc_u2f(rd32(px)), ppc_u2f(rd32(py)));
        return;
    }
    if (cfg.wrangle == CAMERA_WRANGLE_CURSOR && guest_bool(ctx, mem, fn_8029ec48, brain + 0x224)) {
        if (lr == BRAIN_CURSOR_LR) {
            drain();
            vcur[0] += acc_x * CAMERA_CURSOR_PER_COUNT * sens();
            vcur[1] += acc_y * CAMERA_CURSOR_PER_COUNT * sens();
            acc_x = acc_y = 0;
            for (int i = 0; i < 2; i++) vcur[i] = vcur[i] < -0.9f ? -0.9f : vcur[i] > 0.9f ? 0.9f : vcur[i];
        }
    } else vcur[0] = vcur[1] = 0;
    wr32(px, ppc_f2u(vcur[0]));
    wr32(py, ppc_f2u(vcur[1]));
    ctx->r[3] = 1;
    if (cfg.log && lr != BRAIN_CURSOR_LR) log_other(lr, 1, vcur[0], vcur[1]);
    if (cfg.log > 0 && lr == BRAIN_CURSOR_LR && nlog % cfg.log == 0) printf("camera: r=%u cursor %.3f %.3f\n", vi_retrace_count, vcur[0], vcur[1]);
}

// H2 (brain, out, dt): mouse yaw into out+0x0C, aim pitch integrated and clamped, no autolevel.
HLE(802a362c)
{
    HLE_ENTER(802a362c);
    uint32_t b = ctx->r[3], o = ctx->r[4];
    assist_apply();
    if (!cam_brain(b)) {
        orig_802a362c(ctx, mem);
        return;
    }
    int play = gameplay(b);
    if (pc_mode()) {
        drain();
        pin(play);
    }
    if (!play) {
        acc_x = acc_y = 0;
        orig_802a362c(ctx, mem);
        return;
    }
    float k = CAMERA_DEG_PER_COUNT * DEG2RAD * sens();
    float dyaw = acc_x * k, dpitch = (invert_y() ? acc_y : -acc_y) * k;
    acc_x = acc_y = 0;
    float p = ppc_u2f(rd32(b + 0x174)) + dpitch;
    p = p < cfg.pitch_lo ? cfg.pitch_lo : p > cfg.pitch_hi ? cfg.pitch_hi : p;
    wr32(b + 0x174, ppc_f2u(p));
    wr32(o + 0x10, ppc_f2u(p));
    wr32(o + 0x0C, ppc_f2u(ppc_u2f(rd32(o + 0x0C)) + dyaw));
    wr8(b + 0x180, 0);
    wr32(b + 0x184, 0);
    wr32(b + 0x188, 0);
    if (cfg.log > 0 && nlog++ % cfg.log == 0) {
        uint32_t ch = rd32(b + 0x50), v = rd32(VIEWS);
        printf("camera: r=%u dyaw=%.4f pitch=%.2f charyaw=%.4f camyaw=%.4f campitch=%.2f\n", vi_retrace_count, dyaw, p / DEG2RAD,
               ppc_u2f(rd32(ch + 0x9C)), ppc_u2f(rd32(v + 0x14)), ppc_u2f(rd32(v + 0x10)) / DEG2RAD);
    }
}

// H3 spring(pos, vel, target, k, dt): the player's camera snaps, so the player stays put on screen.
HLE(80295900)
{
    uint32_t p = ctx->r[3], v = ctx->r[4], t = ctx->r[5], view;
    if (pc_mode() && (view = play_view()) && (p == view + 0x44C || p == view + 0x458)) {
        if (p == view + 0x44C && cfg.pos_spring > 0) {
            PS0(1) = PS1(1) = cfg.pos_spring;
            orig_80295900(ctx, mem);
            return;
        }
        for (int i = 0; i < 12; i += 4) {
            wr32(p + i, rd32(t + i));
            wr32(v + i, 0);
        }
        return;
    }
    orig_80295900(ctx, mem);
}

// H4 clamp(&x, &lo, &hi): the player's 250 deg/s turn clamp at 0x801D41FC is skipped in PC mode.
HLE(800f907c)
{
    if (ctx->lr == TURN_CLAMP_LR && pc_mode()) {
        uint32_t ch = ctx->r[31], view = play_view();
        if (view && ctx->r[3] == ch + 0x1658 && rd32(view + 0x220) == ch) return;
    }
    orig_800f907c(ctx, mem);
}

// Generated by tools/extract_orig.py from lifter/out/v3rt. Do not edit by hand.
// ---- beam aim ----

static struct { uint32_t beam, weapon, vt; int pc; } marks[MAX_BEAMS];
static struct { uint32_t beam, weapon, vt; double dt; } pend;

static int beam_mode(void) { init(); return cfg.beam_env >= 0 ? cfg.beam_env : settings.beam_aim; }

static int player_char(uint32_t ch)
{
    for (int i = 0; i < 4; i++) {
        uint32_t v = rd32(VIEWS + 4 * i);
        if (gaddr(v) && rd32(v + 0x220) == ch) return 1;
    }
    return 0;
}

static void vec(uint32_t a, float *o) { for (int i = 0; i < 3; i++) o[i] = ppc_u2f(rd32(a + 4 * i)); }
static void put_vec(uint32_t a, const float *v) { for (int i = 0; i < 3; i++) wr32(a + 4 * i, ppc_f2u(v[i])); }
static void copy_vec(uint32_t to, uint32_t from) { for (int i = 0; i < 12; i += 4) wr32(to + i, rd32(from + i)); }

static int unit(float *v)
{
    float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(l > 1e-6f)) return 0;
    for (int i = 0; i < 3; i++) v[i] /= l;
    return 1;
}

// The target is the aim point of the camera before this frame's turn: keep its depth, put it on the new ray.
static void beam_to_ray(uint32_t beam, const float *c0, float *d0, uint32_t view)
{
    float c1[3], d1[3], a[3];
    vec(view + 0x44C, c1), vec(view + 0x458, d1), vec(beam + BEAM_T3, a);
    if (!unit(d0) || !unit(d1)) return;
    float s = (a[0] - c0[0]) * d0[0] + (a[1] - c0[1]) * d0[1] + (a[2] - c0[2]) * d0[2];
    if (!(s > 0)) return;
    for (int i = 0; i < 3; i++) a[i] = c1[i] + d1[i] * s;
    put_vec(beam + BEAM_T3, a);
}

static void beam_process(ppc_ctx *ctx, uint8_t *mem, uint32_t beam, double dt)
{
    uint32_t lr = ctx->lr, r3 = ctx->r[3];
    double f0 = PS0(1), f1 = PS1(1);
    copy_vec(beam + BEAM_P3, beam + BEAM_T3);
    ctx->r[3] = beam;
    PS0(1) = PS1(1) = dt;
    orig_801de97c(ctx, mem);
    ctx->lr = lr, ctx->r[3] = r3, PS0(1) = f0, PS1(1) = f1;
}

// A held beam whose camera did not run: it still gets its step. view 0: no ray correction.
static void beam_run_pending(ppc_ctx *ctx, uint8_t *mem, const float *c0, float *d0, uint32_t view)
{
    uint32_t beam = pend.beam, w = pend.weapon;
    pend.beam = 0;
    if (rd32(w + WEAPON_BEAM) != beam || rd32(beam) != pend.vt) return;
    uint32_t ch = rd32(w + 0x48), brain = gaddr(ch) ? rd32(ch + 0x237C) : 0;
    if (view && !rd32(w + WEAPON_GHOST) && gaddr(brain) && !rd32(brain + BRAIN_SNAP)) beam_to_ray(beam, c0, d0, view);
    beam_process(ctx, mem, beam, pend.dt);
}

void camera_frame_start(ppc_ctx *ctx, uint8_t *mem)
{
    photo_frame();
    memset(marks, 0, sizeof marks);
    if (pend.beam) beam_run_pending(ctx, mem, 0, 0, 0);
}

// The three beam hooks have no HLE_ENTER, so classic keeps the poll timing of the lifted code.
// 0x801E079C(beam, &weapon+0x9DC): the weapon sets the beam targets from the aim point, once per fire frame.
HLE(801e079c)
{
    uint32_t beam = ctx->r[3], w = ctx->r[4] - WEAPON_AIM;
    orig_801e079c(ctx, mem);
    int m = beam_mode();
    if (m == BEAM_AIM_CLASSIC) return;
    uint32_t ch = rd32(w + 0x48), brain = gaddr(ch) ? rd32(ch + 0x237C) : 0;
    int pc = gameplay(brain);
    if (!pc && ((m == BEAM_AIM_AUTO && !pc_mode()) || !gaddr(ch) || !player_char(ch))) return;
    int i = 0;
    while (i < MAX_BEAMS - 1 && marks[i].beam && marks[i].beam != beam) i++;
    marks[i].beam = beam, marks[i].weapon = w, marks[i].vt = rd32(beam), marks[i].pc = pc;
}

// CRFProtonBeam::process(beam, dt): the end goes to the target at once. The PC player's beam waits for the camera.
HLE(801de97c)
{
    uint32_t beam = ctx->r[3];
    int i = 0;
    while (i < MAX_BEAMS && marks[i].beam != beam) i++;
    if (!beam || i == MAX_BEAMS) {
        orig_801de97c(ctx, mem);
        return;
    }
    marks[i].beam = 0;
    if (marks[i].pc && !pend.beam && play_view()) {
        pend.beam = beam, pend.weapon = marks[i].weapon, pend.vt = marks[i].vt, pend.dt = PS0(1);
        return;
    }
    beam_process(ctx, mem, beam, PS0(1));
}

// Buster Cam(view, dt). The aim ray of this frame used the camera before the turn.
HLE(80295a30)
{
    uint32_t v = ctx->r[3];
    float c0[3], d0[3];
    vec(v + 0x44C, c0), vec(v + 0x458, d0);
    orig_80295a30(ctx, mem);
    if (pend.beam && v == rd32(VIEWS)) beam_run_pending(ctx, mem, c0, d0, v);
}

// BEGIN ORIG 802a5a50 802a362c 80295900 800f907c 801e079c 801de97c 80295a30
// END ORIG
