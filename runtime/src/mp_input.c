// mp_input.c: deterministic input: per-tick records in a queue, delivered to the KPAD HLE as KPADStatus
// SPDX-License-Identifier: GPL-3.0-or-later
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "mp_det.h"
#include "mp_input.h"

_Static_assert(sizeof(mp_input_rec) == MP_INPUT_WORDS * 4, "mp_input_rec is the wire layout");

#define RING 256
static mp_input_rec ring[RING];
static uint32_t got[RING];
static mp_input_source source;
static uint32_t local_mask = 1, need_mask = 1, present_mask = 1, delay, tick;
static mp_input_rec cur;
static int started;
int (*mp_input_wait)(uint32_t tick);
void (*mp_input_on_local)(const mp_input_rec *r, uint32_t mask);
void (*mp_input_on_tick)(uint32_t tick);

static FILE *log_f, *replay_f;
int mp_records, mp_two_players;

#define FORCE_COOP 0x80767F30u      // tweak "Co-Op / Force Co-Op Mode": both heroes at every level start

void mp_input_neutral(mp_input_rec *r, uint32_t t)
{
    memset(r, 0, sizeof *r);
    r->version = MP_INPUT_VERSION;
    r->words = MP_INPUT_WORDS;
    r->tick = t;
    r->cam_sens = 1;
    for (int c = 0; c < MP_CHANNELS; c++) {
        r->ch[c].acc[1] = -1.0f;
        r->ch[c].nacc[1] = -1.0f;
    }
    for (int c = 0; c < MP_CHANNELS; c++) if (present_mask & 1u << c) r->ch[c].flags = MP_CH_PRESENT;
}

void mp_input_set_present(uint32_t mask) { present_mask = mask; }

static uint32_t forced_local;
void mp_input_set_source(mp_input_source f, uint32_t mask) { source = f; local_mask = forced_local ? forced_local : mask; need_mask |= local_mask; }
void mp_input_set_local(uint32_t mask) { forced_local = local_mask = mask; }
void mp_input_set_need(uint32_t mask) { need_mask = mask; }
void mp_input_set_delay(uint32_t ticks) { if (!started) delay = ticks < RING / 2 ? ticks : RING / 2; }
uint32_t mp_input_tick(void) { return tick; }

void mp_input_put(const mp_input_rec *r, uint32_t mask)
{
    uint32_t s = r->tick % RING;
    if (r->tick < tick || r->tick - tick >= RING) { fprintf(stderr, "mp: input for tick %u dropped at tick %u\n", r->tick, tick); return; }
    if (ring[s].tick != r->tick) { mp_input_neutral(&ring[s], r->tick); got[s] = 0; }
    for (int c = 0; c < MP_CHANNELS; c++) if (mask & 1u << c) ring[s].ch[c] = r->ch[c];
    if (mask & 1) {
        memcpy(ring[s].cam, r->cam, sizeof r->cam);
        ring[s].cam_sens = r->cam_sens;
        ring[s].cam_flags = r->cam_flags;
    }
    got[s] |= mask;
}

static void le32(uint8_t *o, uint32_t v) { o[0] = (uint8_t)v; o[1] = (uint8_t)(v >> 8); o[2] = (uint8_t)(v >> 16); o[3] = (uint8_t)(v >> 24); }

void mp_input_pack(const mp_input_rec *r, uint8_t out[MP_INPUT_WORDS * 4])
{
    uint32_t w[MP_INPUT_WORDS];
    memcpy(w, r, sizeof w);
    for (int i = 0; i < MP_INPUT_WORDS; i++) le32(out + 4 * i, w[i]);
}

int mp_input_unpack(mp_input_rec *r, const uint8_t in[MP_INPUT_WORDS * 4])
{
    uint32_t w[MP_INPUT_WORDS];
    for (int i = 0; i < MP_INPUT_WORDS; i++)
        w[i] = in[4 * i] | (uint32_t)in[4 * i + 1] << 8 | (uint32_t)in[4 * i + 2] << 16 | (uint32_t)in[4 * i + 3] << 24;
    memcpy(r, w, sizeof w);
    return r->version == MP_INPUT_VERSION && r->words == MP_INPUT_WORDS ? 0 : -1;
}

// GBWII_INPUT_REPLAY plays a GBWII_INPUT_LOG back: the run repeats the logged one exactly.
static void replay_source(mp_input_rec *r, uint32_t mask)
{
    uint8_t b[MP_INPUT_WORDS * 4];
    mp_input_rec x;
    (void)mask;
    while (fread(b, sizeof b, 1, replay_f) == 1)
        if (!mp_input_unpack(&x, b) && x.tick >= r->tick) {
            if (x.tick == r->tick) { *r = x; return; }
            fseek(replay_f, -(long)sizeof b, SEEK_CUR);
            break;
        }
    mp_input_neutral(r, r->tick);
}

void mp_input_log_to(const char *path)
{
    if (log_f) fclose(log_f);
    if (!(log_f = fopen(path, "wb"))) fprintf(stderr, "mp: cannot write %s\n", path);
}

// A remote-style local player on channel c: its mouse aims the pointer, as only P1 has the PC camera.
static void to_channel(mp_input_rec *r, int c)
{
    static float aim[2];
    mp_pad *p = &r->ch[c];
    *p = r->ch[0];
    r->ch[0] = (mp_pad){ 0 };
    for (int i = 0; i < 2; i++) {
        aim[i] += r->cam[i] * 0.003f;
        aim[i] = aim[i] < -1 ? -1 : aim[i] > 1 ? 1 : aim[i];
        float v = p->pos[i] + aim[i];
        p->pos[i] = v < -1 ? -1 : v > 1 ? 1 : v;
        r->cam[i] = 0;
    }
}

static void start(void)
{
    const char *s;
    started = 1;
    if ((s = getenv("GBWII_INPUT_DELAY")) && *s) delay = (uint32_t)atoi(s) < RING / 2 ? (uint32_t)atoi(s) : RING / 2;
    if (!log_f && (s = getenv("GBWII_INPUT_LOG")) && *s) mp_input_log_to(s);
    if ((s = getenv("GBWII_INPUT_REPLAY")) && *s) {
        if ((replay_f = fopen(s, "rb"))) source = replay_source, local_mask = need_mask;
        else fprintf(stderr, "mp: cannot read %s\n", s);
    }
    // the first ticks of a delay have no local sample yet
    for (uint32_t t = 1; t <= delay; t++) {
        mp_input_rec r;
        mp_input_neutral(&r, t);
        mp_input_put(&r, need_mask);
    }
    mp_input_neutral(&cur, 0);
    printf("mp: input records v%u, delay %u ticks, local channels %x, needed %x%s\n", MP_INPUT_VERSION, delay, local_mask, need_mask,
           replay_f ? ", replay" : "");
}

// ---- camera: counts of the delivered ticks, until the camera drains them ----

static float cam_acc[2];
static int cam_unread;

void mp_cam_counts(float *dx, float *dy)
{
    *dx = cam_acc[0];
    *dy = cam_acc[1];
    cam_acc[0] = cam_acc[1] = 0;
    cam_unread = 0;
}

int mp_camera_values(float *sens, int *invert_y, int *gamepad)
{
    if (!mp_records) return 0;
    *sens = 1.0f;
    *invert_y = (cur.cam_flags & MP_CAM_INVERT) != 0;
    *gamepad = (cur.ch[0].flags & MP_CH_GAMEPAD) != 0;
    return 1;
}

// ---- delivery ----

static void next_tick(void)
{
    if (!started) start();
    if (source) {
        mp_input_rec r;
        mp_input_neutral(&r, tick + 1 + delay);
        source(&r, local_mask);
        r.tick = tick + 1 + delay;
        int one = local_mask > 1 && !(local_mask & (local_mask - 1));
        if (one && source != replay_source) to_channel(&r, __builtin_ctz(local_mask));
        mp_input_put(&r, local_mask);
        if (mp_input_on_local) mp_input_on_local(&r, local_mask);
    }
    tick++;
    if (mp_two_players) wr8(FORCE_COOP, 1);
    if (mp_input_on_tick) mp_input_on_tick(tick);
    uint32_t s = tick % RING;
    while (ring[s].tick != tick || (got[s] & need_mask) != need_mask) {
        if (!mp_input_wait || mp_input_wait(tick) < 0) {
            static int n;
            if (n++ < 5) fprintf(stderr, "mp: no input for tick %u, neutral used\n", tick);
            if (ring[s].tick != tick) mp_input_neutral(&ring[s], tick);
            break;
        }
    }
    cur = ring[s];
    if (log_f) {
        uint8_t b[MP_INPUT_WORDS * 4];
        mp_input_pack(&cur, b);
        fwrite(b, sizeof b, 1, log_f);
        if (tick % 300 == 0) fflush(log_f);
    }
    // a camera that stopped draining does not get a burst later
    if (++cam_unread > 8) cam_acc[0] = cam_acc[1] = 0, cam_unread = 1;
    cam_acc[0] += cur.cam[0];
    cam_acc[1] += cur.cam[1];
    mp_det_tick(tick);
}

static inline void wrf(uint32_t a, float v) { wr32(a, ppc_f2u(v)); }

static struct { uint32_t hold; float pos[2], av, nav; } prev[MP_CHANNELS];

// KPADStatus as input.c writes it (INPUT_RE.md section 3): one sample, 0xC0 bytes.
static void write_status(int c, const mp_pad *p, uint32_t b)
{
    memset(gptr(b), 0, 0xC0);
    wr32(b + 0x00, p->hold);
    wr32(b + 0x04, p->hold & ~prev[c].hold);
    wr32(b + 0x08, prev[c].hold & ~p->hold);
    prev[c].hold = p->hold;
    float av = sqrtf(p->acc[0] * p->acc[0] + p->acc[1] * p->acc[1] + p->acc[2] * p->acc[2]);
    for (int i = 0; i < 3; i++) wrf(b + 0x0C + 4 * i, p->acc[i]);
    wrf(b + 0x18, av);
    wrf(b + 0x1C, av - prev[c].av);
    prev[c].av = av;
    float vx = p->pos[0] - prev[c].pos[0], vy = p->pos[1] - prev[c].pos[1];
    wrf(b + 0x20, p->pos[0]); wrf(b + 0x24, p->pos[1]);
    wrf(b + 0x28, vx); wrf(b + 0x2C, vy);
    wrf(b + 0x30, sqrtf(vx * vx + vy * vy));
    prev[c].pos[0] = p->pos[0]; prev[c].pos[1] = p->pos[1];
    wrf(b + 0x34, 1.0f);   // horizon: remote held level
    wrf(b + 0x48, 2.0f);   // dist: 2 m from the sensor bar
    wrf(b + 0x54, 1.0f);   // acc_vertical
    wr8(b + 0x5C, 1);      // dev_type: Nunchuk
    wr8(b + 0x5D, 0);      // wpad_err: none
    wr8(b + 0x5E, 2);      // dpd_valid_fg: two IR points
    wr8(b + 0x5F, 5);      // data_format: Nunchuk + acc + DPD
    wrf(b + 0x70, p->stick[0]); wrf(b + 0x74, p->stick[1]);
    float nav = sqrtf(p->nacc[0] * p->nacc[0] + p->nacc[1] * p->nacc[1] + p->nacc[2] * p->nacc[2]);
    for (int i = 0; i < 3; i++) wrf(b + 0x78 + 4 * i, p->nacc[i]);
    wrf(b + 0x84, nav);
    wrf(b + 0x88, nav - prev[c].nav);
    prev[c].nav = nav;
}

int mp_kpad_read(uint32_t chan, uint32_t buf)
{
    if (chan == 0) next_tick();
    if (chan >= MP_CHANNELS || !(cur.ch[chan].flags & MP_CH_PRESENT)) return 0;
    write_status((int)chan, &cur.ch[chan], buf);
    return 1;
}

int mp_wpad_present(uint32_t chan)
{
    if (!started) return chan < MP_CHANNELS && (present_mask & 1u << chan);
    return chan < MP_CHANNELS && (cur.ch[chan].flags & MP_CH_PRESENT);
}
