// photo_mode.c: free camera with the game held, HUD hidden and PNG screenshots
// SPDX-License-Identifier: GPL-3.0-or-later
// The orig_ copy must count entries like the lifted body, or the interrupt timing shifts.
#define PPC_POLL 1
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir(p, 0755)
#endif
#include "rt.h"
#include "funcs.h"
#include "input_host.h"
#include "mp_det.h"
#include "mp_session.h"
#include "settings.h"
#include "ui.h"
#include "photo_mode.h"

#define VIEWS 0x806CC080u
#define V_POS 0x04u
#define V_EULER 0x10u
#define V_LENS 0x1Cu
#define WORLD_UPDATE 0x8019b7e0u    // per-frame world step: AI, scripts, physics. The draw is a separate call.
#define MOVE_SPEED 6.0f             // game units per second
#define LOOK_RATE 120.0f            // degrees per second at a full stick
#define DEG2RAD 0.017453292f

static struct {
    int on;
    uint32_t view;
    float save_pos[3], save_eul[3], save_lens;
    float pos[3], yaw, pitch, lens;
    int want_toggle, want_shot, shot_now;
    uint64_t last_ns;
    float mvx, mvy, mvz, zoom;   // this tick's input
} ph;

static int gaddr(uint32_t a) { return (a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u); }
static float rdf(uint32_t a) { return ppc_u2f(rd32(a)); }
static void wrf(uint32_t a, float v) { wr32(a, ppc_f2u(v)); }

static int env_on(void)
{
    static int e = -1;
    if (e < 0) e = getenv("GBWII_PHOTO") ? atoi(getenv("GBWII_PHOTO")) != 0 : 0;
    return e;
}

// Online play and a closed screen of the game: no photo mode.
static int allowed(void)
{
    if (!(settings.photo_mode || env_on()) || mp_local_player() >= 0) return 0;
    return !ui_settings_open && !ui_pause_open;
}

int photo_active(void) { return ph.on; }
int photo_hide_2d(void) { return ph.on; }

static void put_camera(void)
{
    for (int i = 0; i < 3; i++) wrf(ph.view + V_POS + 4 * i, ph.pos[i]);
    wrf(ph.view + V_EULER, ph.pitch);
    wrf(ph.view + V_EULER + 4, ph.yaw);
    wrf(ph.view + V_EULER + 8, 0.0f);
    wrf(ph.view + V_LENS, ph.lens);
}

// Test aid, GBWII_PHOTO_LOG=1: a sum over the player object tells whether the world held still.
static uint32_t snap[0x900];
static uint32_t world_sum(void)
{
    uint32_t ch = rd32(ph.view + 0x220), s = 0, n = 0;
    if (!gaddr(ch)) return 0;
    for (uint32_t i = 0; i < 0x2400; i += 4) {
        uint32_t w = rd32(ch + i);
        s = s * 31 + w;
        if (!ph.on && snap[i / 4] != w && n++ < 40) printf("photo: word +%x %08x -> %08x\n", i, snap[i / 4], w);
        snap[i / 4] = w;
    }
    return s;
}

static void enter(void)
{
    uint32_t v = rd32(VIEWS);
    if (!gaddr(v)) return;
    ph.view = v;
    for (int i = 0; i < 3; i++) {
        ph.save_pos[i] = rdf(v + V_POS + 4 * i);
        ph.save_eul[i] = rdf(v + V_EULER + 4 * i);
        ph.pos[i] = ph.save_pos[i];
    }
    ph.save_lens = ph.lens = rdf(v + V_LENS);
    ph.pitch = ph.save_eul[0];
    ph.yaw = ph.save_eul[1];
    ph.on = 1;
    ph.last_ns = rt_host_ns();
    if (getenv("GBWII_PHOTO_LOG")) printf("photo: retrace %u player sum %08x\n", vi_retrace_count, world_sum());
    printf("photo: on, camera %.2f %.2f %.2f yaw %.1f pitch %.1f lens %.1f\n", ph.pos[0], ph.pos[1], ph.pos[2],
           ph.yaw / DEG2RAD, ph.pitch / DEG2RAD, ph.lens);
}

static void leave(void)
{
    if (!ph.on) return;
    for (int i = 0; i < 3; i++) {
        wrf(ph.view + V_POS + 4 * i, ph.save_pos[i]);
        wrf(ph.view + V_EULER + 4 * i, ph.save_eul[i]);
    }
    wrf(ph.view + V_LENS, ph.save_lens);
    ph.on = 0;
    if (getenv("GBWII_PHOTO_LOG")) printf("photo: retrace %u player sum %08x\n", vi_retrace_count, world_sum());
    printf("photo: off\n");
}

static float axis_of(const uint8_t *down, const float *val, int k)
{
    float v = val[k];
    return v > 0 ? v : down[k] ? 1.0f : 0.0f;
}

void photo_poll(const uint8_t *down, const uint8_t *prev, const float *val, int *mouse_dx, int *mouse_dy)
{
#define EDGE(k) (down[k] && !prev[k])
    int pad_toggle = down[IK_PAD_LS] && down[IK_PAD_RS] && (EDGE(IK_PAD_LS) || EDGE(IK_PAD_RS));
    if (EDGE(IK_F9) || pad_toggle) {
        if (ph.on) leave();
        else if (allowed()) enter();
    }
    if (ph.on && !allowed()) leave();
    if (!ph.on) return;
    if (EDGE(IK_ESCAPE) || EDGE(IK_PAD_B)) { leave(); return; }
    if (EDGE(IK_F8) || EDGE(IK_ENTER) || EDGE(IK_MOUSE_LEFT) || EDGE(IK_PAD_A)) ph.want_shot = 1;
    ph.mvx = axis_of(down, val, IK_D) - axis_of(down, val, IK_A) + val[IK_PAD_LSTICK_RIGHT] - val[IK_PAD_LSTICK_LEFT];
    ph.mvz = axis_of(down, val, IK_W) - axis_of(down, val, IK_S) + val[IK_PAD_LSTICK_UP] - val[IK_PAD_LSTICK_DOWN];
    ph.mvy = axis_of(down, val, IK_E) - axis_of(down, val, IK_Q) + val[IK_PAD_RT] - val[IK_PAD_LT];
    if (down[IK_LSHIFT] || down[IK_PAD_RB]) { ph.mvx *= 4; ph.mvy *= 4; ph.mvz *= 4; }
    if (down[IK_LCTRL]) { ph.mvx *= 0.25f; ph.mvy *= 0.25f; ph.mvz *= 0.25f; }
    uint64_t now = rt_host_ns();
    float dt = (float)(now - ph.last_ns) * 1e-9f;
    ph.last_ns = now;
    if (!(dt > 0 && dt < 0.1f)) dt = 0.1f;
    if (mp_det) dt = 1.0f / 30;   // the host clock means nothing there
    float sens = (settings.camera_sens > 0 ? settings.camera_sens : 1.0f) * 0.1f;
    float inv = settings.invert_y ? -1.0f : 1.0f;
    float turn = LOOK_RATE * dt;
    // pitch grows downward: mouse counts down and a stick pushed down both add to it
    float dyaw = *mouse_dx * sens + (val[IK_PAD_RSTICK_RIGHT] - val[IK_PAD_RSTICK_LEFT]) * turn;
    float dpitch = (*mouse_dy * sens + (val[IK_PAD_RSTICK_DOWN] - val[IK_PAD_RSTICK_UP]) * turn) * inv;
    ph.zoom = (float)(down[IK_WHEEL_UP] - down[IK_WHEEL_DOWN]);
    *mouse_dx = *mouse_dy = 0;
    ph.yaw += dyaw * DEG2RAD;
    ph.pitch += dpitch * DEG2RAD;
    float lim = 89.0f * DEG2RAD;
    if (ph.pitch > lim) ph.pitch = lim;
    if (ph.pitch < -lim) ph.pitch = -lim;
    float cp = cosf(ph.pitch), sp = sinf(ph.pitch), sy = sinf(ph.yaw), cy = cosf(ph.yaw);
    float fwd[3] = { sy * cp, -sp, cy * cp }, right[3] = { cy, 0, -sy };
    for (int i = 0; i < 3; i++) ph.pos[i] += (fwd[i] * ph.mvz + right[i] * ph.mvx) * MOVE_SPEED * dt;
    ph.pos[1] += ph.mvy * MOVE_SPEED * dt;
    if (ph.zoom) {
        ph.lens *= ph.zoom > 0 ? 1.1f : 1 / 1.1f;
        if (ph.lens < 6) ph.lens = 6;
        if (ph.lens > 120) ph.lens = 120;
    }
    put_camera();
}

void photo_frame(void)
{
    if (ph.on) put_camera();
}

int photo_shot_take(char *out, size_t n)
{
    if (!ph.on || !ph.want_shot) return 0;
    ph.want_shot = 0;
    char dir[900];
    if (rt_exe_dir(dir, sizeof dir)) return 0;
    char sub[960];
    snprintf(sub, sizeof sub, "%s/screenshots", dir);
    MKDIR(sub);
    time_t t = time(0);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", &tmv);
    for (int i = 0; i < 100; i++) {
        if (i) snprintf(out, n, "%s/gbwii_%s_%d.png", sub, stamp, i);
        else snprintf(out, n, "%s/gbwii_%s.png", sub, stamp);
        struct stat st;
        if (stat(out, &st)) return 1;
    }
    return 0;
}

// BEGIN ORIG 8019b7e0
// END ORIG

// The world step is the sim. With it left out the guest still draws, from the camera that photo_frame sets.
HLE(8019b7e0)
{
    if (ph.on) return;
    orig_8019b7e0(ctx, mem);
}
