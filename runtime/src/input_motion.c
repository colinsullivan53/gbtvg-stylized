// input_motion.c: acceleration of one emulated Wii Remote + Nunchuk from real sensors, flicks or gesture keys
// SPDX-License-Identifier: GPL-3.0-or-later
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "game_camera.h"
#include "input_motion.h"

#define GAME_PTR (0x8076CDA0u - 0x4768)
#define GESTURES 0x1F8E0u       // CGame: gesture manager 0x8027D480
#define G_DETECTORS 0x184u      // manager: one {data, count} vector per remote, 0xC apart
#define DET_ON 0x4u
#define DET_MODE 0x8u
#define DET_SLAM_WAIT 0xB0u     // slam detector: time left of Slam Min Wait
#define MODE_SLAM 4
#define STICK_REST 0.3f
#define STICK_FLICK 0.9f
#define STICK_FLICK_TIME 0.35f

// Slam detector codes 1 -y, 2 +y, 3 -x, 4 +x. Index MDIR_UP..MDIR_RIGHT; set from in-game tests (INPUT.md).
static int dir_code[5] = { 0, 2, 1, 3, 4 };

static int gaddr(uint32_t a) { return (a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u); }

void motion_reset(motion_t *m)
{
    memset(m, 0, sizeof *m);
    m->since_slam = MOTION_SLAM_WAIT;
    const char *s = getenv("GBWII_SLAM_MAP");   // test switch: codes for up, down, left, right
    if (s && strlen(s) == 4)
        for (int i = 0; i < 4; i++) dir_code[i + 1] = s[i] - '0';
}

void motion_from_sdl(const float sdl[3], float kpad[3])
{
    // KPADRead 0x803717C4 gives (-raw x, -raw z, raw y); SDL's Wii driver gives (-raw x, raw z, raw y) in m/s^2
    kpad[0] = sdl[0] / 9.80665f;
    kpad[1] = -sdl[1] / 9.80665f;
    kpad[2] = sdl[2] / 9.80665f;
}

static uint32_t slam_detector(int chan)
{
    uint32_t g = rd32(GAME_PTR);
    if (!gaddr(g) || chan < 0 || chan > 3) return 0;
    uint32_t mgr = rd32(g + GESTURES);
    if (!gaddr(mgr)) return 0;
    uint32_t v = mgr + G_DETECTORS + 0xC * (uint32_t)chan, d = rd32(v), n = rd32(v + 4);
    if (!gaddr(d) || n > 8) return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t det = rd32(d + 4 * i);
        if (gaddr(det) && rd32(det + DET_MODE) == MODE_SLAM) return det;
    }
    return 0;
}

int motion_game_listening(int chan)
{
    uint32_t det = slam_detector(chan);
    return det && rd8(det + DET_ON);
}

int motion_game_slammed(int chan)
{
    static float last[4];
    uint32_t det = slam_detector(chan);
    if (!det || chan < 0 || chan > 3) return 0;
    float w = ppc_u2f(rd32(det + DET_SLAM_WAIT));
    int hit = w > last[chan] + 0.1f;
    last[chan] = w;
    return hit;
}

static int dir_of(float x, float y)
{
    if (x == 0 && y == 0) return MDIR_NONE;
    if (fabsf(x) >= fabsf(y)) return x < 0 ? MDIR_LEFT : MDIR_RIGHT;
    return y < 0 ? MDIR_DOWN : MDIR_UP;
}

static int auto_dir(const motion_t *m, const motion_in *in)
{
    if (hypotf(in->move[0], in->move[1]) > 0.5f) return dir_of(in->move[0], in->move[1]);
    if (hypotf(in->look[0], in->look[1]) > 0.5f) return dir_of(in->look[0], in->look[1]);
    if (m->last_mouse_age < 0.5f) return dir_of(m->last_mouse[0], m->last_mouse[1]);
    return MDIR_DOWN;
}

// Mouse flick: the wrangle cursor would travel MOTION_FLICK_DIST / strength in MOTION_FLICK_TIME. Screen +y up.
static int mouse_flick(motion_t *m, const motion_in *in)
{
    float *w = m->win[m->iwin];
    w[0] = in->mouse[0], w[1] = -in->mouse[1], w[2] = in->dt;
    m->iwin = (m->iwin + 1) % 6;
    if (in->mouse[0] || in->mouse[1]) {
        m->last_mouse[0] = in->mouse[0], m->last_mouse[1] = -in->mouse[1], m->last_mouse_age = 0;
    } else m->last_mouse_age += in->dt;
    if (in->flick <= 0) return MDIR_NONE;
    float sx = 0, sy = 0, t = 0;
    for (int i = 1; i <= 6 && t < MOTION_FLICK_TIME; i++) {
        float *e = m->win[(m->iwin + 6 - i) % 6];
        sx += e[0], sy += e[1], t += e[2];
    }
    if (hypotf(sx, sy) * CAMERA_CURSOR_PER_COUNT < MOTION_FLICK_DIST / in->flick) return MDIR_NONE;
    memset(m->win, 0, sizeof m->win);
    return dir_of(sx, sy);
}

// Stick flick: out past STICK_FLICK and back to rest quickly. Holding the stick to steer never fires.
static int stick_flick(motion_t *m, const motion_in *in)
{
    float x = in->look[0], y = in->look[1], mag = hypotf(x, y);
    if (!m->stick_out) {
        if (mag < STICK_REST) return MDIR_NONE;
        m->stick_out = 1, m->stick_time = 0, m->stick_peak[0] = x, m->stick_peak[1] = y;
        return MDIR_NONE;
    }
    m->stick_time += in->dt;
    if (mag > hypotf(m->stick_peak[0], m->stick_peak[1])) m->stick_peak[0] = x, m->stick_peak[1] = y;
    if (mag >= STICK_REST) return MDIR_NONE;
    m->stick_out = 0;
    float lim = STICK_FLICK_TIME * (in->flick < 2 ? in->flick : 2);
    if (hypotf(m->stick_peak[0], m->stick_peak[1]) < STICK_FLICK || m->stick_time > lim) return MDIR_NONE;
    return dir_of(m->stick_peak[0], m->stick_peak[1]);
}

int motion_step(motion_t *m, const motion_in *in, float acc[3], float nacc[3])
{
    static const float rest[3] = { 0, -1, 0 };
    memcpy(acc, in->sensors & MOTION_ACC ? in->acc : rest, sizeof rest);
    memcpy(nacc, in->sensors & MOTION_NACC ? in->nacc : rest, sizeof rest);
    m->since_slam += in->dt;

    int fm = mouse_flick(m, in), fs = stick_flick(m, in), dir = in->slam;
    // a real Wii Remote swings by itself; flicks are for devices without one
    if (!dir && in->listen && !(in->sensors & MOTION_ACC) && m->since_slam >= MOTION_SLAM_WAIT) dir = fm ? fm : fs;
    if (dir == MDIR_AUTO) dir = auto_dir(m, in);
    int started = 0;
    if (dir > MDIR_NONE && dir < MDIR_AUTO) {
        m->swing_code = started = dir_code[dir];
        m->swing_time = 0;
        m->since_slam = 0;
    }
    if (m->swing_code) {
        // 4 g on -y: that channel needs about 3.3 g, at the sensor limit
        static const float spike[5] = { 0, -4.0f, 3.4f, -3.0f, 3.0f };
        acc[m->swing_code <= 2 ? 1 : 0] = spike[m->swing_code];
        m->swing_time += in->dt;
        if (m->swing_time >= MOTION_SWING_TIME) m->swing_code = 0;
    }
    // +3, 0, -3, 0 g: both the vector delta and acc_speed (magnitude change) swing
    static const float shake_x[4] = { 3.0f, 0.0f, -3.0f, 0.0f };
    if (in->shake || in->nshake) {
        if (in->shake) acc[0] = shake_x[m->shake_phase & 3];
        if (in->nshake) nacc[0] = shake_x[m->shake_phase & 3];
        m->shake_phase++;
    }
    return started;
}
