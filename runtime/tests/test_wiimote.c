// test_wiimote.c: offline tests of input_wiimote.c with synthetic HID reports (no remote needed)
// SPDX-License-Identifier: GPL-3.0-or-later
// Build: gcc -std=gnu11 -O2 -Wall -iquote src tests/test_wiimote.c src/input_wiimote.c -lm -lpthread -o test_wiimote
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "input_wiimote.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define NEAR(a, b, e) (fabsf((float)(a) - (float)(b)) <= (e))

// Data report 0x37: buttons, 10-bit acc, 10 basic IR bytes, 6 extension bytes
static void make_37(uint8_t b[22], uint16_t btn, const uint16_t acc[3], const uint16_t dots[4][2], const uint8_t ext[6])
{
    memset(b, 0, 22);
    b[0] = 0x37;
    b[1] = (uint8_t)(btn & 0x1F) | (uint8_t)((acc[0] & 3) << 5);
    b[2] = (uint8_t)(btn >> 8 & 0x9F) | (uint8_t)((acc[1] >> 1 & 1) << 5) | (uint8_t)((acc[2] >> 1 & 1) << 6);
    for (int i = 0; i < 3; i++) b[3 + i] = (uint8_t)(acc[i] >> 2);
    for (int g = 0; g < 2; g++) {
        const uint16_t *p = dots[2 * g], *q = dots[2 * g + 1];
        uint8_t *o = b + 6 + 5 * g;
        o[0] = (uint8_t)p[0];
        o[1] = (uint8_t)p[1];
        o[2] = (uint8_t)((p[1] >> 8 & 3) << 6 | (p[0] >> 8 & 3) << 4 | (q[1] >> 8 & 3) << 2 | (q[0] >> 8 & 3));
        o[3] = (uint8_t)q[0];
        o[4] = (uint8_t)q[1];
    }
    memcpy(b + 16, ext, 6);
}

static const uint16_t NODOTS[4][2] = { { 1023, 1023 }, { 1023, 1023 }, { 1023, 1023 }, { 1023, 1023 } };

// The game's shake detector 0x8018A350 to check that samples really start a shake.
typedef struct { int shaking; float timer, prev[3]; } shake_t;
static void shake_step(shake_t *s, const float a[3], float dt)
{
    s->timer += dt;
    if (s->shaking && s->timer > 0.25f) s->shaking = 0;
    float m = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (m - 1.0f <= 0.75f) return;
    float n[3] = { a[0] / m, a[1] / m, a[2] / m };
    float d = n[0] * s->prev[0] + n[1] * s->prev[1] + n[2] * s->prev[2];
    d = d > 1 ? 1 : d < -1 ? -1 : d;
    if (acosf(d) / dt >= 75.0f) {
        if (!s->shaking && s->timer < 0.25f) s->shaking = 1;
        s->timer = 0;
    }
    memcpy(s->prev, n, sizeof n);
}

static void test_buttons_acc(void)
{
    uint8_t b[22];
    uint16_t acc[3] = { 0x2AB, 0x1F2, 0x302 };
    uint8_t ext[6] = { 0 };
    make_37(b, 0x9F1F, acc, NODOTS, ext);
    wm_report r;
    CHECK(wm_parse(b, 22, &r) == 0, "parse 0x37");
    CHECK(r.buttons == 0x9F1F, "all buttons %04x", r.buttons);
    CHECK(r.acc[0] == 0x2AB && r.acc[1] == 0x1F2 && r.acc[2] == 0x302, "acc %x %x %x", r.acc[0], r.acc[1], r.acc[2]);
    CHECK(r.nir == 0, "no dots %d", r.nir);
    CHECK(r.ext_len == 6, "ext len %d", r.ext_len);
    // one button at a time: the raw bits are the WPAD bits
    static const struct { uint8_t b1, b2; uint16_t w; } one[] = {
        { 0x01, 0, 0x0001 }, { 0x02, 0, 0x0002 }, { 0x04, 0, 0x0004 }, { 0x08, 0, 0x0008 }, { 0x10, 0, 0x0010 },
        { 0, 0x01, 0x0100 }, { 0, 0x02, 0x0200 }, { 0, 0x04, 0x0400 }, { 0, 0x08, 0x0800 }, { 0, 0x10, 0x1000 }, { 0, 0x80, 0x8000 },
    };
    for (unsigned i = 0; i < sizeof one / sizeof one[0]; i++) {
        uint8_t c[3] = { 0x30, one[i].b1, one[i].b2 };
        CHECK(wm_parse(c, 3, &r) == 0 && r.buttons == one[i].w, "button %u: %04x", i, r.buttons);
    }
    // acc LSB bits must not leak into the buttons
    uint8_t c[6] = { 0x31, 0x60, 0x60, 0x80, 0x80, 0x80 };
    CHECK(wm_parse(c, 6, &r) == 0 && r.buttons == 0 && r.acc[0] == 0x203 && r.acc[1] == 0x202 && r.acc[2] == 0x202, "lsb %04x %x %x %x", r.buttons, r.acc[0], r.acc[1], r.acc[2]);
    CHECK(wm_parse(c, 5, &r) == -1, "short report");
    uint8_t x[3] = { 0x3D, 0, 0 };
    CHECK(wm_parse(x, 3, &r) == -1, "0x3d has no buttons");
}

static void test_cal_and_kpad(void)
{
    uint8_t d[10] = { 0x80, 0x80, 0x80, 0x00, 0x9A, 0x9A, 0x9A, 0x00, 0x40, 0 };
    unsigned sum = 0x55;
    for (int i = 0; i < 9; i++) sum += d[i];
    d[9] = (uint8_t)sum;
    wm_acc_cal c;
    wm_cal_default_remote(&c);
    CHECK(wm_cal_parse_remote(d, &c) == 0 && c.zero[0] == 512 && c.one[2] == 616, "remote cal %g %g", c.zero[0], c.one[2]);
    d[3] = 0x3F;    // X0 +3, Y0 +3, Z0 +3; the checksum then fails
    CHECK(wm_cal_parse_remote(d, &c) == -1 && c.zero[0] == 512, "bad checksum keeps the old values");
    d[9] = (uint8_t)(sum + 0x3F);
    CHECK(wm_cal_parse_remote(d, &c) == 0 && c.zero[0] == 515 && c.zero[1] == 515 && c.zero[2] == 515, "lsbs %g %g %g", c.zero[0], c.zero[1], c.zero[2]);
    wm_cal_default_remote(&c);
    float k[3];
    // face up on a table: the sensor Z reads +1 g, KPAD gives (0, -1, 0) as the HLE neutral
    uint16_t flat[3] = { 512, 512, 616 }, up[3] = { 512, 616, 512 }, side[3] = { 408, 512, 512 };
    wm_acc_kpad(flat, &c, k);
    CHECK(NEAR(k[0], 0, 1e-6) && NEAR(k[1], -1, 1e-6) && NEAR(k[2], 0, 1e-6), "flat %g %g %g", k[0], k[1], k[2]);
    // IR end up: +z, the trap detector's "tilt up"
    wm_acc_kpad(up, &c, k);
    CHECK(NEAR(k[2], 1, 1e-6) && NEAR(k[1], 0, 1e-6), "up %g %g %g", k[0], k[1], k[2]);
    wm_acc_kpad(side, &c, k);
    CHECK(NEAR(k[0], 1, 1e-6), "x is the negated sensor X: %g", k[0]);
    uint16_t big[3] = { 0, 1023, 512 };
    wm_acc_kpad(big, &c, k);
    CHECK(k[0] == 3.4f && k[2] == 3.4f, "clamped to 3.4 g: %g %g", k[0], k[2]);
}

static void test_nunchuk(void)
{
    wm_nun_cal c;
    wm_cal_default_nunchuk(&c);
    float st[2], a[3];
    uint32_t zc;
    // centre stick, flat (Z axis +1 g = 716), both buttons up (bits 1)
    uint8_t e[6] = { 128, 128, 128, 128, 179, 0x03 };
    wm_nunchuk(e, &c, st, a, &zc);
    CHECK(st[0] == 0 && st[1] == 0 && zc == 0, "rest %g %g %x", st[0], st[1], zc);
    CHECK(NEAR(a[1], -1, 1e-6) && NEAR(a[0], 0, 1e-6) && NEAR(a[2], 0, 1e-6), "flat %g %g %g", a[0], a[1], a[2]);
    uint8_t f[6] = { 224, 32, 128, 128, 128, 0x00 | (3 << 6) };
    wm_nunchuk(f, &c, st, a, &zc);
    CHECK(st[0] == 1 && st[1] == -1 && zc == 0x6000, "full right, down, Z+C %g %g %x", st[0], st[1], zc);
    CHECK(NEAR(a[1], -(515.0f - 512) / 204, 1e-5), "AZ lsb %g", a[1]);
    uint8_t g[6] = { 128, 128, 128, 128, 128, 0x02 };
    wm_nunchuk(g, &c, st, a, &zc);
    CHECK(zc == 0x2000, "Z only %x", zc);
    // calibration block with good checksums
    uint8_t cb[16] = { 0x80, 0x80, 0x80, 0, 0xB3, 0xB3, 0xB3, 0, 230, 25, 125, 220, 30, 130, 0, 0 };
    unsigned s = 0;
    for (int i = 0; i < 14; i++) s += cb[i];
    cb[14] = (uint8_t)(s + 0x55);
    cb[15] = (uint8_t)(s + 0xAA);
    CHECK(wm_cal_parse_nunchuk(cb, &c) == 0 && c.sx[0] == 25 && c.sx[1] == 125 && c.sx[2] == 230 && c.sy[1] == 130, "nunchuk cal");
    cb[15]++;
    CHECK(wm_cal_parse_nunchuk(cb, &c) == -1, "nunchuk cal checksum");
}

static void test_ir(void)
{
    uint8_t b[22];
    uint16_t acc[3] = { 512, 512, 616 };
    uint8_t ext[6] = { 128, 128, 128, 128, 179, 3 };
    wm_report r;
    wm_ir s = { 0 };
    const int nf[2] = { 0, 0 };
    float pos[2];
    uint16_t centre[4][2] = { { 412, 384 }, { 612, 384 }, { 1023, 1023 }, { 1023, 1023 } };
    make_37(b, 0, acc, centre, ext);
    wm_parse(b, 22, &r);
    CHECK(r.nir == 2 && r.ir[1][0] == 612, "two dots, %d", r.nir);
    CHECK(wm_ir_pos(&s, &r, 1, nf, pos) == 2 && NEAR(pos[0], 0, 1e-6) && NEAR(pos[1], 0, 1e-6), "centre %g %g", pos[0], pos[1]);
    // high bits of x and y go through the shared byte
    uint16_t right[4][2] = { { 812, 584 }, { 1012, 584 }, { 1023, 1023 }, { 1023, 1023 } };
    make_37(b, 0, acc, right, ext);
    wm_parse(b, 22, &r);
    CHECK(r.ir[0][0] == 812 && r.ir[0][1] == 584 && r.ir[1][0] == 1012, "high bits %d %d %d", r.ir[0][0], r.ir[0][1], r.ir[1][0]);
    wm_ir_pos(&s, &r, 1, nf, pos);
    CHECK(NEAR(pos[0], 400.0f / 512, 1e-5) && NEAR(pos[1], -200.0f / 384, 1e-5), "offset %g %g", pos[0], pos[1]);
    float ref[2] = { pos[0], pos[1] };
    // the same pointing with the remote rolled 30 degrees: the bar turns about its centre
    float a = 0.5235988f, cx = 912, cy = 584;
    uint16_t rolled[4][2] = { { (uint16_t)lrintf(cx - 100 * cosf(a)), (uint16_t)lrintf(cy - 100 * sinf(a)) },
                              { (uint16_t)lrintf(cx + 100 * cosf(a)), (uint16_t)lrintf(cy + 100 * sinf(a)) }, { 1023, 1023 }, { 1023, 1023 } };
    // the centre itself moves with the roll: rotate the offset from the camera centre too
    float ox = cx - 512, oy = cy - 384, rx = ox * cosf(a) - oy * sinf(a) + 512, ry = ox * sinf(a) + oy * cosf(a) + 384;
    for (int i = 0; i < 2; i++) rolled[i][0] = (uint16_t)lrintf(rolled[i][0] - cx + rx), rolled[i][1] = (uint16_t)lrintf(rolled[i][1] - cy + ry);
    make_37(b, 0, acc, rolled, ext);
    wm_parse(b, 22, &r);
    wm_ir_pos(&s, &r, 1, nf, pos);
    CHECK(NEAR(pos[0], ref[0], 0.01f) && NEAR(pos[1], ref[1], 0.01f), "roll compensated %g %g vs %g %g", pos[0], pos[1], ref[0], ref[1]);
    // one dot lost: the other end of the bar keeps the centre
    make_37(b, 0, acc, centre, ext);
    wm_parse(b, 22, &r);
    wm_ir_pos(&s, &r, 1, nf, pos);
    uint16_t one[4][2] = { { 612, 384 }, { 1023, 1023 }, { 1023, 1023 }, { 1023, 1023 } };
    make_37(b, 0, acc, one, ext);
    wm_parse(b, 22, &r);
    CHECK(wm_ir_pos(&s, &r, 1, nf, pos) == 1 && NEAR(pos[0], 0, 1e-5) && NEAR(pos[1], 0, 1e-5), "one dot %g %g", pos[0], pos[1]);
    make_37(b, 0, acc, NODOTS, ext);
    wm_parse(b, 22, &r);
    pos[0] = 0.5f;
    CHECK(wm_ir_pos(&s, &r, 1, nf, pos) == 0 && pos[0] == 0.5f, "no dots keeps the pointer");
    // range and flip
    make_37(b, 0, acc, right, ext);
    wm_parse(b, 22, &r);
    const int fl[2] = { 1, 1 };
    wm_ir_pos(&s, &r, 1.5f, fl, pos);
    CHECK(NEAR(pos[0], -400.0f / 512 * 1.5f, 1e-5) && NEAR(pos[1], 200.0f / 384 * 1.5f, 1e-5), "range, flip %g %g", pos[0], pos[1]);
    wm_ir_pos(&s, &r, 3, fl, pos);
    CHECK(pos[0] == -1.2f, "clamp %g", pos[0]);
    // extended IR (report 0x33), 3 bytes a dot
    uint8_t x[18] = { 0x33, 0, 0, 0x80, 0x80, 0x9A, 0x2C, 0x80, 0x10 | 0x40 | 3, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    CHECK(wm_parse(x, 18, &r) == 0 && r.nir == 1 && r.ir[0][0] == 0x12C && r.ir[0][1] == 0x180, "extended %d %d %d", r.nir, r.ir[0][0], r.ir[0][1]);
}

// Replies a remote sends to what wm_dev_output asked; returns the reply length.
static int reply(const uint8_t *o, int len, uint8_t *in, int ext_in)
{
    memset(in, 0, 22);
    (void)len;
    if (o[0] == 0x16) { in[0] = 0x22; in[3] = 0x16; return 5; }
    if (o[0] == 0x15) { in[0] = 0x20; in[3] = ext_in ? 0x02 : 0; return 7; }
    if (o[0] == 0x17) {
        int addr = o[3] << 8 | o[4], n = o[5] << 8 | o[6];
        in[0] = 0x21;
        in[3] = (uint8_t)((n - 1) << 4);
        in[4] = (uint8_t)o[3];
        in[5] = (uint8_t)o[4];
        if (addr == 0x0016) {
            uint8_t d[10] = { 0x80, 0x80, 0x80, 0x00, 0xA0, 0xA0, 0xA0, 0x00, 0x40, 0 };
            unsigned s = 0x55;
            for (int i = 0; i < 9; i++) s += d[i];
            d[9] = (uint8_t)s;
            memcpy(in + 6, d, 10);
        } else if (addr == 0x00FA) {
            uint8_t id[6] = { 0x00, 0x00, 0xA4, 0x20, 0x00, 0x00 };
            memcpy(in + 6, id, 6);
        } else if (addr == 0x0020) {
            memset(in + 6, 0xFF, 16);    // a third-party Nunchuk: no calibration
        }
        return 22;
    }
    return 0;
}

static void test_protocol(void)
{
    wm_dev d;
    uint8_t o[22], in[22], seq[64];
    int n = 0, len;
    double t = 0;
    wm_dev_init(&d, 1);
    // drive the set-up with a remote that answers at once
    for (int step = 0; step < 100; step++, t += 0.004) {
        len = wm_dev_output(&d, o, t);
        if (!len) continue;
        seq[n++] = o[0];
        int rl = reply(o, len, in, 1);
        if (o[0] == 0x16 && o[2] == 0xB0 && o[4] == 0x33) CHECK(o[6] == 0x01, "IR basic mode %d", o[6]);
        if (o[0] == 0x12) CHECK(o[1] == 0x04 && o[2] == 0x37, "mode report %02x %02x", o[1], o[2]);
        if (rl) wm_dev_input(&d, in, rl);
    }
    static const uint8_t want[] = { 0x11, 0x17, 0x13, 0x1A, 0x16, 0x16, 0x16, 0x16, 0x16, 0x15, 0x16, 0x16, 0x17, 0x17, 0x12 };
    CHECK(n == (int)sizeof want && !memcmp(seq, want, sizeof want), "set-up order, %d reports", n);
    CHECK(d.ext == WM_EXT_NUNCHUK, "Nunchuk found %d", d.ext);
    CHECK(d.cal.one[0] == 640 && d.ncal.acc.one[0] == 716, "cal from the remote, default for the Nunchuk %g %g", d.cal.one[0], d.ncal.acc.one[0]);
    // a data report: A, Z held, stick right, remote flat, two dots
    uint8_t b[22];
    uint16_t acc[3] = { 512, 512, 640 }, dots[4][2] = { { 412, 300 }, { 612, 300 }, { 1023, 1023 }, { 1023, 1023 } };
    uint8_t ext[6] = { 224, 128, 128, 128, 179, 0x02 };
    make_37(b, 0x0800, acc, dots, ext);
    CHECK(wm_dev_input(&d, b, 22) == 1, "data report");
    CHECK(d.hold == 0x2800, "A + Z %04x", d.hold);
    CHECK(NEAR(d.stick[0], 1, 1e-6) && NEAR(d.acc[1], -1, 1e-6) && NEAR(d.nacc[1], -1, 1e-6), "stick %g acc %g nacc %g", d.stick[0], d.acc[1], d.nacc[1]);
    CHECK(d.dpd == 2 && NEAR(d.pos[1], 84.0f / 384, 1e-5), "dots high in the camera = pointing down, +y %d %g", d.dpd, d.pos[1]);
    // rumble: one 0x10 report, then the bit rides on every report
    wm_dev_set_rumble(&d, 1);
    len = wm_dev_output(&d, o, t);
    CHECK(len == 2 && o[0] == 0x10 && o[1] == 1, "rumble report");
    // the Nunchuk comes out: status report, then the mode again
    uint8_t st[7] = { 0x20, 0, 0, 0x00, 0, 0, 0 };
    wm_dev_input(&d, st, 7);
    CHECK(d.ext == WM_EXT_NONE && d.stick[0] == 0 && !(d.hold & 0x6000), "unplug");
    len = wm_dev_output(&d, o, t);
    CHECK(len == 3 && o[0] == 0x12 && o[1] == 0x05, "mode again, rumble bit %02x %02x", o[0], o[1]);
    // a read with no reply times out
    wm_dev_init(&d, 0);
    wm_dev_output(&d, o, 10.0);    // 0x11
    len = wm_dev_output(&d, o, 10.0);
    CHECK(len == 7 && o[0] == 0x17, "read sent");
    CHECK(wm_dev_output(&d, o, 10.1) == 0, "waits for the reply");
    CHECK(wm_dev_output(&d, o, 10.4) == 2 && o[0] == 0x15, "goes on after 0.3 s");
}

static void test_samples(void)
{
    float a[16][3], na[16][3];
    inwm_take(INWM_SRC_PAD, a, na, 16);
    for (int i = 0; i < 40; i++) {
        float v[3] = { (float)i, -1, 0 };
        inwm_push(i % 5 == 4 ? INWM_SRC_REMOTE : INWM_SRC_PAD, v, v);
    }
    int n = inwm_take(INWM_SRC_PAD, a, na, 16);
    CHECK(n == 16 && a[15][0] == 38 && a[0][0] < a[1][0], "16 of 32 pad samples, newest last: %d %g", n, a[15][0]);
    CHECK(inwm_take(INWM_SRC_PAD, a, na, 16) == 0, "take empties the queue");
    float v[3] = { 1, 2, 3 };
    inwm_push(INWM_SRC_PAD, v, v);
    usleep(150000);
    CHECK(inwm_take(INWM_SRC_PAD, a, na, 16) == 0, "stale samples dropped");
    float s[3] = { 0, 9.80665f, 0 }, k[3];
    inwm_sdl_to_kpad(s, k);
    CHECK(NEAR(k[1], -1, 1e-6) && k[0] == 0 && k[2] == 0, "pad flat = remote flat %g %g %g", k[0], k[1], k[2]);
    float up[3] = { 0, 0, -9.80665f };
    inwm_sdl_to_kpad(up, k);
    CHECK(NEAR(k[2], 1, 1e-6), "pad front up = +z %g", k[2]);
    inwm_gyro_add(1, 2);
    inwm_gyro_add(1, 2);
    float y, p;
    inwm_gyro_take(&y, &p);
    CHECK(y == 2 && p == 4, "gyro sum");
    inwm_gyro_take(&y, &p);
    CHECK(y == 0 && p == 0, "gyro taken");
}

static void test_cfg(void)
{
    char buf[256] = "";
    FILE *f = fmemopen(buf, sizeof buf, "w");
    inwm_cfg_write(f);
    fclose(f);
    CHECK(!buf[0], "defaults write nothing");
    CHECK(inwm_cfg_set("motion", "1") && inwm_cfg_set("gyro_sens", "9") && !inwm_cfg_set("pointer", "absolute"), "cfg names");
    f = fmemopen(buf, sizeof buf, "w");
    inwm_cfg_write(f);
    fclose(f);
    CHECK(!strcmp(buf, "set motion 1\nset gyro_sens 5\n"), "written: %s", buf);
    inwm_cfg_reset();
    CHECK(!inwm_cfg.motion && inwm_cfg.gyro_sens == 1, "reset");
}

// Synthetic motion end to end: raw reports -> KPAD -> the game's shake detector.
static void test_shake_through_detector(void)
{
    wm_dev d;
    wm_dev_init(&d, 0);
    d.ext = WM_EXT_NUNCHUK;
    const float rate = 100;     // reports per second of a remote in continuous mode
    shake_t many = { 0 }, single = { 0 }, pad = { 0 };
    int fired = 0, fired1 = 0, firedp = 0;
    for (int i = 0; i < 100; i++) {
        float t = i / rate, x = 2.5f * sinf(2 * 3.14159265f * 4 * t);    // 4 Hz, 2.5 g side to side
        uint16_t acc[3] = { (uint16_t)lrintf(512 - x * 104), 512, 616 };
        uint8_t b[22], ext[6] = { 128, 128, (uint8_t)lrintf((512 + x * 204) / 4), 128, 179, 3 };
        make_37(b, 0, acc, NODOTS, ext);
        wm_dev_input(&d, b, 22);
        shake_step(&many, d.nacc, 1 / rate);
        fired |= many.shaking;
        // the old HLE: one sample per 30 Hz frame
        if (i % 3 == 0) shake_step(&single, d.nacc, 1 / 30.0f), fired1 |= single.shaking;
        // a pad at 250 Hz, as the SDL accelerometer gives it, decimated to 8 samples per frame
        float s[3] = { -x * 9.80665f, 9.80665f, 0 }, k[3];
        inwm_sdl_to_kpad(s, k);
        shake_step(&pad, k, 1 / rate);
        firedp |= pad.shaking;
    }
    CHECK(fired, "a 4 Hz Nunchuk shake at 100 samples/s starts the game's shake");
    CHECK(!fired1, "one sample per frame does not (why KPADRead gives all samples)");
    CHECK(firedp, "a pad shake through inwm_sdl_to_kpad starts it");
    // the pad shake key pattern of input.c: 4 samples a poll at +-3 g on z
    shake_t k = { 0 };
    for (int poll = 0; poll < 2 && !k.shaking; poll++)
        for (int i = 0; i < 4; i++) {
            float a[3] = { 0, 0, (i + poll) & 1 ? 3.0f : -3.0f };
            shake_step(&k, a, 0.05f / 4);
        }
    CHECK(k.shaking, "pad shake key pattern starts a shake even at 20 fps");
    shake_t m = { 0 };
    for (int poll = 0; poll < 8; poll++) {
        float a[3] = { 0, 0, poll & 1 ? 3.0f : -3.0f };
        shake_step(&m, a, 1 / 30.0f);
    }
    CHECK(m.shaking, "one sample a poll (netplay records) at 30 fps");
}

int main(void)
{
    test_buttons_acc();
    test_cal_and_kpad();
    test_nunchuk();
    test_ir();
    test_protocol();
    test_samples();
    test_cfg();
    test_shake_through_detector();
    printf("test_wiimote: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
