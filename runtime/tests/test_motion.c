// test_motion.c: offline test of input_motion.c against a C model of the game's slam detector (0x8027F82C, 0x802CB460)
// SPDX-License-Identifier: GPL-3.0-or-later
// Build: see the comment at the end of this file.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "input_motion.h"

uint8_t *gmem;
uint32_t mmio_read(uint32_t a, int n) { (void)a; (void)n; return 0; }

// ---- the game's detector, from the disassembly ----
#define NS 90
typedef struct { float b0[NS], b1[NS], t; int i, fired; } spike_t;
static void spike_seed(spike_t *d, float x) { for (int k = 0; k < NS; k++) d->b0[k] = x, d->b1[k] = 0; d->i = 0, d->t = 0, d->fired = 0; }
static void spike_add(spike_t *d, float x, float dt)
{
    d->t += dt;
    float mean = 0, var = 0, m1 = 0;
    for (int k = 0; k < NS; k++) mean += d->b0[k];
    mean /= NS;
    for (int k = 0; k < NS; k++) var += (d->b0[k] - mean) * (d->b0[k] - mean);
    var /= NS;
    float e = x - (1.5142857f - 0.0025715f * var) * mean;
    if (e < 0) e = 0;
    for (int k = 0; k < NS; k++) m1 += d->b1[k];
    m1 /= NS;
    float f4 = e - m1;
    d->fired = d->t >= 0.05f && f4 > 0;
    if (d->fired) d->t = 0;
    d->b0[d->i] = x, d->b1[d->i] = e, d->i = (d->i + 1) % NS;
}
typedef struct { spike_t ch[4]; float elapsed, wait; } slam_t;
// Returns the code it posts, or 0. Channels: 3.4+x, 3.4+y, 3.4-x, 3.4-y.
static int slam_add(slam_t *s, const float *a, float dt)
{
    float v[4] = { 3.4f + a[0], 3.4f + a[1], 3.4f - a[0], 3.4f - a[1] };
    if (s->elapsed == 0) for (int k = 0; k < 4; k++) spike_seed(&s->ch[k], v[k]);
    s->elapsed += dt;
    for (int k = 0; k < 4; k++) spike_add(&s->ch[k], v[k], dt);
    s->wait -= dt;
    if (s->wait > 0) return 0;
    static const int order[4] = { 0, 2, 1, 3 }, code[4] = { 4, 3, 2, 1 };
    for (int k = 0; k < 4; k++)
        if (s->ch[order[k]].fired) { s->wait = 0.5f; return code[k]; }
    return 0;
}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Runs n polls of dt with in; counts swings started and slams the model detector posts.
static void run(motion_t *m, slam_t *g, motion_in *in, int n, int *swings, int *slams, int *last_code)
{
    float acc[3], nacc[3];
    for (int i = 0; i < n; i++) {
        int c = motion_step(m, in, acc, nacc);
        if (c) (*swings)++;
        int s = slam_add(g, acc, in->dt);
        if (s) (*slams)++, *last_code = s;
    }
}

static void fresh(motion_t *m, slam_t *g) { motion_reset(m); memset(g, 0, sizeof *g); }

int main(void)
{
    gmem = calloc(1, 0x14000000u);
    motion_t m;
    slam_t g;
    float dt = 1 / 30.0f;
    int sw, sl, code;

    // 1. Each key direction reaches the detector as exactly one slam with its own code.
    for (int d = MDIR_UP; d <= MDIR_RIGHT; d++) {
        fresh(&m, &g);
        motion_in in = { .dt = dt, .flick = 1, .listen = 1 };
        sw = sl = code = 0;
        run(&m, &g, &in, 30, &sw, &sl, &code);  // settle
        in.slam = d;
        run(&m, &g, &in, 1, &sw, &sl, &code);
        in.slam = 0;
        run(&m, &g, &in, 30, &sw, &sl, &code);
        CHECK(sw == 1 && sl == 1, "key dir %d: swings %d slams %d", d, sw, sl);
        printf("key dir %d -> detector code %d\n", d, code);
    }
    // 2. A mouse flick: 300 counts (x sens 1) in 3 polls fires once, to the right.
    fresh(&m, &g);
    motion_in in = { .dt = dt, .flick = 1, .listen = 1 };
    sw = sl = code = 0;
    run(&m, &g, &in, 30, &sw, &sl, &code);
    in.mouse[0] = 100;
    run(&m, &g, &in, 3, &sw, &sl, &code);
    in.mouse[0] = 0;
    run(&m, &g, &in, 30, &sw, &sl, &code);
    CHECK(sw == 1 && sl == 1 && code == 4, "flick right: swings %d slams %d code %d", sw, sl, code);
    // 3. The same flick while the game does not listen: nothing.
    fresh(&m, &g);
    in.listen = 0;
    sw = sl = code = 0;
    in.mouse[0] = 100;
    run(&m, &g, &in, 3, &sw, &sl, &code);
    in.mouse[0] = 0;
    run(&m, &g, &in, 30, &sw, &sl, &code);
    CHECK(sw == 0 && sl == 0, "no listen: swings %d slams %d", sw, sl);
    in.listen = 1;
    // 4. Steering: 20 s of mouse motion up to 2000 counts/s in every direction, smooth. No swing.
    fresh(&m, &g);
    sw = sl = code = 0;
    for (int i = 0; i < 600; i++) {
        float t = i * dt, v = 2000 * dt * (0.5f + 0.5f * sinf(t * 1.3f));
        in.mouse[0] = v * cosf(t * 0.7f), in.mouse[1] = v * sinf(t * 0.9f);
        run(&m, &g, &in, 1, &sw, &sl, &code);
    }
    CHECK(sw == 0 && sl == 0, "steering 2000/s: swings %d slams %d", sw, sl);
    // 5. Flick threshold: 220 counts in 0.1 s does not fire at strength 1, does at 1.5.
    for (int k = 0; k < 2; k++) {
        fresh(&m, &g);
        in.flick = k ? 1.5f : 1.0f;
        sw = sl = code = 0;
        in.mouse[0] = 0, in.mouse[1] = -73.4f;
        run(&m, &g, &in, 3, &sw, &sl, &code);
        in.mouse[1] = 0;
        run(&m, &g, &in, 20, &sw, &sl, &code);
        CHECK(sw == k, "strength %.1f: swings %d", in.flick, sw);
    }
    in.flick = 1;
    // 6. Right stick: a tap out and back fires; holding it to steer does not.
    fresh(&m, &g);
    sw = sl = code = 0;
    in.look[0] = -1;
    run(&m, &g, &in, 4, &sw, &sl, &code);
    in.look[0] = 0;
    run(&m, &g, &in, 20, &sw, &sl, &code);
    CHECK(sw == 1 && code == 3, "stick tap left: swings %d code %d", sw, code);
    fresh(&m, &g);
    sw = sl = code = 0;
    in.look[0] = 1;
    run(&m, &g, &in, 30, &sw, &sl, &code);
    in.look[0] = 0;
    run(&m, &g, &in, 20, &sw, &sl, &code);
    CHECK(sw == 0, "stick hold: swings %d", sw);
    // 7. Auto direction follows the move stick, then the last mouse motion.
    fresh(&m, &g);
    sw = sl = code = 0;
    run(&m, &g, &in, 30, &sw, &sl, &code);
    in.move[1] = 1, in.slam = MDIR_AUTO;
    run(&m, &g, &in, 1, &sw, &sl, &code);
    in.move[1] = 0, in.slam = 0;
    run(&m, &g, &in, 20, &sw, &sl, &code);
    int up_code = code;
    fresh(&m, &g);
    sw = sl = code = 0;
    run(&m, &g, &in, 30, &sw, &sl, &code);
    in.mouse[1] = 10;   // mouse down a little, below the flick distance
    run(&m, &g, &in, 1, &sw, &sl, &code);
    in.mouse[1] = 0, in.slam = MDIR_AUTO;
    run(&m, &g, &in, 1, &sw, &sl, &code);
    in.slam = 0;
    run(&m, &g, &in, 20, &sw, &sl, &code);
    CHECK(sw == 1 && code != up_code, "auto: up code %d, mouse-down code %d", up_code, code);
    // 8. SDL sensor data: rest is (0, -1, 0) in KPAD, and a real swing passes through.
    float sdl[3] = { 0, 9.80665f, 0 }, k[3];
    motion_from_sdl(sdl, k);
    CHECK(fabsf(k[0]) < 1e-6f && fabsf(k[1] + 1) < 1e-6f && fabsf(k[2]) < 1e-6f, "sdl rest %.2f %.2f %.2f", k[0], k[1], k[2]);
    fresh(&m, &g);
    sw = sl = code = 0;
    in.sensors = MOTION_ACC | MOTION_NACC;
    memcpy(in.acc, k, sizeof k), memcpy(in.nacc, k, sizeof k);
    run(&m, &g, &in, 30, &sw, &sl, &code);
    in.mouse[0] = 300;   // a flick is ignored when the remote is real
    in.acc[0] = 3.2f;    // a hard swing on +x
    run(&m, &g, &in, 2, &sw, &sl, &code);
    in.mouse[0] = 0;
    memcpy(in.acc, k, sizeof k);
    run(&m, &g, &in, 30, &sw, &sl, &code);
    CHECK(sw == 0 && sl == 1 && code == 4, "real swing: swings %d slams %d code %d", sw, sl, code);
    float acc[3], nacc[3];
    in.nacc[2] = 0.7f;
    motion_step(&m, &in, acc, nacc);
    CHECK(nacc[2] == 0.7f && acc[1] == -1, "pass-through nacc %.2f acc %.2f", nacc[2], acc[1]);
    in.sensors = 0;
    // 9. 60 fps: a key slam still posts exactly one slam.
    fresh(&m, &g);
    in.dt = 1 / 60.0f;
    sw = sl = code = 0;
    run(&m, &g, &in, 60, &sw, &sl, &code);
    in.slam = MDIR_LEFT;
    run(&m, &g, &in, 1, &sw, &sl, &code);
    in.slam = 0;
    run(&m, &g, &in, 60, &sw, &sl, &code);
    CHECK(sw == 1 && sl == 1, "60 fps: swings %d slams %d", sw, sl);

    printf("%s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails != 0;
}
// gcc -std=gnu11 -O1 -Isrc -Iinclude -I../lifter/runtime -I../lifter/out/v3rt tests/test_motion.c src/input_motion.c -lm -o test_motion
