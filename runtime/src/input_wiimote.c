// input_wiimote.c: Wii Remote HID reports, the remote's set-up sequence, and the motion samples for KPADRead
// SPDX-License-Identifier: GPL-3.0-or-later
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "input_wiimote.h"

// ---- calibration ----

void wm_cal_default_remote(wm_acc_cal *c)
{
    for (int i = 0; i < 3; i++) c->zero[i] = 512, c->one[i] = 616;
}

void wm_cal_default_nunchuk(wm_nun_cal *c)
{
    for (int i = 0; i < 3; i++) c->acc.zero[i] = 512, c->acc.one[i] = 716;
    c->sx[0] = c->sy[0] = 32;
    c->sx[1] = c->sy[1] = 128;
    c->sx[2] = c->sy[2] = 224;
}

// 8 high bits in d[0..2], the two low bits of each in d[3] (X 5:4, Y 3:2, Z 1:0)
static void cal10(const uint8_t *d, float out[3])
{
    for (int i = 0; i < 3; i++) out[i] = (float)(d[i] << 2 | (d[3] >> (4 - 2 * i) & 3));
}

static int cal_sane(const wm_acc_cal *c)
{
    for (int i = 0; i < 3; i++)
        if (c->one[i] < c->zero[i] + 20 || c->zero[i] < 256 || c->zero[i] > 768) return 0;
    return 1;
}

int wm_cal_parse_remote(const uint8_t d[10], wm_acc_cal *c)
{
    unsigned sum = 0x55;
    for (int i = 0; i < 9; i++) sum += d[i];
    wm_acc_cal t;
    cal10(d, t.zero);
    cal10(d + 4, t.one);
    if ((sum & 0xFF) != d[9] || !cal_sane(&t)) return -1;
    *c = t;
    return 0;
}

int wm_cal_parse_nunchuk(const uint8_t d[16], wm_nun_cal *c)
{
    unsigned sum = 0;
    for (int i = 0; i < 14; i++) sum += d[i];
    wm_nun_cal t;
    cal10(d, t.acc.zero);
    cal10(d + 4, t.acc.one);
    for (int i = 0; i < 3; i++) {
        static const int k[3] = { 1, 2, 0 };    // min, centre, max from max, min, centre
        t.sx[i] = d[8 + k[i]];
        t.sy[i] = d[11 + k[i]];
    }
    // many third-party Nunchuks send a bad block; they get the defaults
    if (((sum + 0x55) & 0xFF) != d[14] || ((sum + 0xAA) & 0xFF) != d[15] || !cal_sane(&t.acc)) return -1;
    if (!(t.sx[0] + 20 < t.sx[1] && t.sx[1] + 20 < t.sx[2] && t.sy[0] + 20 < t.sy[1] && t.sy[1] + 20 < t.sy[2])) return -1;
    *c = t;
    return 0;
}

// ---- reports ----

static void ir_basic(const uint8_t *p, wm_report *r)
{
    for (int g = 0; g < 2; g++, p += 5) {
        uint16_t x1 = p[0] | (p[2] >> 4 & 3) << 8, y1 = p[1] | (p[2] >> 6 & 3) << 8;
        uint16_t x2 = p[3] | (p[2] & 3) << 8, y2 = p[4] | (p[2] >> 2 & 3) << 8;
        if (y1 != 0x3FF) r->ir[r->nir][0] = x1, r->ir[r->nir++][1] = y1;
        if (y2 != 0x3FF) r->ir[r->nir][0] = x2, r->ir[r->nir++][1] = y2;
    }
}

static void ir_ext(const uint8_t *p, wm_report *r)
{
    for (int i = 0; i < 4; i++, p += 3) {
        uint16_t x = p[0] | (p[2] >> 4 & 3) << 8, y = p[1] | (p[2] >> 6 & 3) << 8;
        if (y != 0x3FF) r->ir[r->nir][0] = x, r->ir[r->nir++][1] = y;
    }
}

int wm_parse(const uint8_t *b, int len, wm_report *r)
{
    memset(r, 0, sizeof *r);
    if (len < 3) return -1;
    r->id = b[0];
    // offsets of acc, IR (10 basic or 12 extended bytes) and extension bytes; 0 = not in this report
    static const struct { uint8_t id, acc, ir, irlen, ext, extlen, minlen; } m[] = {
        { 0x20, 0, 0, 0, 0, 0, 7 }, { 0x21, 0, 0, 0, 0, 0, 22 }, { 0x22, 0, 0, 0, 0, 0, 5 },
        { 0x30, 0, 0, 0, 0, 0, 3 }, { 0x31, 3, 0, 0, 0, 0, 6 }, { 0x32, 0, 0, 0, 3, 8, 11 },
        { 0x33, 3, 6, 12, 0, 0, 18 }, { 0x34, 0, 0, 0, 3, 19, 22 }, { 0x35, 3, 0, 0, 6, 16, 22 },
        { 0x36, 0, 3, 10, 13, 9, 22 }, { 0x37, 3, 6, 10, 16, 6, 22 },
    };
    for (unsigned i = 0; i < sizeof m / sizeof m[0]; i++) {
        if (m[i].id != b[0]) continue;
        if (len < m[i].minlen) return -1;
        r->buttons = (uint16_t)((b[1] | b[2] << 8) & 0x9F1F);
        if (m[i].acc) {
            r->has_acc = 1;
            r->acc[0] = (uint16_t)(b[3] << 2 | (b[1] >> 5 & 3));
            r->acc[1] = (uint16_t)(b[4] << 2 | (b[2] >> 4 & 2));
            r->acc[2] = (uint16_t)(b[5] << 2 | (b[2] >> 5 & 2));
        }
        if (m[i].irlen == 10) ir_basic(b + m[i].ir, r);
        if (m[i].irlen == 12) ir_ext(b + m[i].ir, r);
        if (m[i].extlen) memcpy(r->ext, b + m[i].ext, r->ext_len = m[i].extlen);
        return 0;
    }
    return -1;
}

static void to_g(const float raw[3], const wm_acc_cal *c, float out[3])
{
    float g[3];
    for (int i = 0; i < 3; i++) g[i] = (raw[i] - c->zero[i]) / (c->one[i] - c->zero[i]);
    out[0] = -g[0];
    out[1] = -g[2];
    out[2] = g[1];
    // the slam detector adds 3.4 to an axis and assumes that stays positive
    for (int i = 0; i < 3; i++) out[i] = out[i] < -3.4f ? -3.4f : out[i] > 3.4f ? 3.4f : out[i];
}

void wm_acc_kpad(const uint16_t raw[3], const wm_acc_cal *c, float out[3])
{
    float f[3] = { raw[0], raw[1], raw[2] };
    to_g(f, c, out);
}

static float stick_axis(float v, const float k[3])
{
    float d = v - k[1], s = d > 0 ? k[2] - k[1] : k[1] - k[0];
    d = s > 0 ? d / s : 0;
    return d < -1 ? -1 : d > 1 ? 1 : d;
}

void wm_nunchuk(const uint8_t e[6], const wm_nun_cal *c, float stick[2], float acc[3], uint32_t *zc)
{
    stick[0] = stick_axis(e[0], c->sx);
    stick[1] = stick_axis(e[1], c->sy);
    float raw[3];
    for (int i = 0; i < 3; i++) raw[i] = (float)(e[2 + i] << 2 | (e[5] >> (2 + 2 * i) & 3));
    to_g(raw, &c->acc, acc);
    // 0 = pressed
    *zc = (e[5] & 1 ? 0 : 0x2000u) | (e[5] & 2 ? 0 : 0x4000u);
}

int wm_ir_pos(wm_ir *s, const wm_report *r, float range, const int flip[2], float pos[2])
{
    float mid[2], ang = 0;
    int ret;
    if (r->nir >= 2) {
        int bi = 0, bj = 1;
        float best = -1;
        // reflections add dots: the sensor bar is the pair farthest apart
        for (int i = 0; i < r->nir; i++)
            for (int j = i + 1; j < r->nir; j++) {
                float dx = (float)r->ir[j][0] - r->ir[i][0], dy = (float)r->ir[j][1] - r->ir[i][1];
                if (dx * dx + dy * dy > best) best = dx * dx + dy * dy, bi = i, bj = j;
            }
        if (r->ir[bi][0] > r->ir[bj][0]) { int t = bi; bi = bj; bj = t; }
        for (int k = 0; k < 2; k++) {
            s->mid[k] = mid[k] = (r->ir[bi][k] + r->ir[bj][k]) * 0.5f;
            s->half[k] = (r->ir[bj][k] - r->ir[bi][k]) * 0.5f;
        }
        s->have = 1;
        ret = 2;
    } else if (r->nir == 1) {
        float p[2] = { r->ir[0][0], r->ir[0][1] };
        if (s->have) {
            // one dot left: it is the end of the bar that keeps the centre nearest to the last one
            float a[2] = { p[0] - s->half[0], p[1] - s->half[1] }, b[2] = { p[0] + s->half[0], p[1] + s->half[1] };
            float da = (a[0] - s->mid[0]) * (a[0] - s->mid[0]) + (a[1] - s->mid[1]) * (a[1] - s->mid[1]);
            float db = (b[0] - s->mid[0]) * (b[0] - s->mid[0]) + (b[1] - s->mid[1]) * (b[1] - s->mid[1]);
            const float *c = da < db ? a : b;
            s->mid[0] = mid[0] = c[0];
            s->mid[1] = mid[1] = c[1];
        } else {
            mid[0] = p[0];
            mid[1] = p[1];
        }
        ret = 1;
    } else {
        return 0;
    }
    if (s->have) ang = atan2f(s->half[1], s->half[0]);
    // the offset in the frame of the bar, so a rolled remote still points straight
    float ox = mid[0] - 512, oy = mid[1] - 384, ca = cosf(ang), sa = sinf(ang);
    float rx = ox * ca + oy * sa, ry = -ox * sa + oy * ca;
    // Dolphin's camera model: pointing right raises x, pointing down lowers y
    pos[0] = rx / 512 * range * (flip[0] ? -1 : 1);
    pos[1] = -ry / 384 * range * (flip[1] ? -1 : 1);
    for (int k = 0; k < 2; k++) pos[k] = pos[k] < -1.2f ? -1.2f : pos[k] > 1.2f ? 1.2f : pos[k];
    return ret;
}

// ---- protocol ----

// wait: 1 = a write that the remote acks with 0x22, 2 = a read answered by 0x21
static void q_add(wm_dev *d, const uint8_t *b, int len, int wait)
{
    if (d->qn == (int)(sizeof d->q / sizeof d->q[0])) return;
    memset(d->q[d->qn].b, 0, WM_REPORT);
    memcpy(d->q[d->qn].b, b, (size_t)len);
    d->q[d->qn].len = len;
    d->q[d->qn++].wait = wait;
}

static void write_reg(wm_dev *d, uint32_t addr, const uint8_t *data, int n)
{
    uint8_t b[WM_REPORT] = { 0x16, 0x04, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr, (uint8_t)n };
    memcpy(b + 6, data, (size_t)n);
    q_add(d, b, WM_REPORT, 1);
}

static void read_mem(wm_dev *d, int space, uint32_t addr, int n)
{
    uint8_t b[7] = { 0x17, (uint8_t)space, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr, (uint8_t)(n >> 8), (uint8_t)n };
    q_add(d, b, 7, 2);
}

static void one(wm_dev *d, uint8_t id, uint8_t v)
{
    uint8_t b[2] = { id, v };
    q_add(d, b, 2, 0);
}

static void set_mode(wm_dev *d)
{
    uint8_t b[3] = { 0x12, 0x04, (uint8_t)(d->ir_on ? 0x37 : 0x35) };
    q_add(d, b, 3, 0);
}

void wm_dev_init(wm_dev *d, int ir_on)
{
    memset(d, 0, sizeof *d);
    d->ir_on = ir_on;
    d->leds = 0x10;
    wm_cal_default_remote(&d->cal);
    wm_cal_default_nunchuk(&d->ncal);
    d->acc[1] = d->nacc[1] = -1;
    one(d, 0x11, (uint8_t)d->leds);
    read_mem(d, 0x00, 0x0016, 10);
    if (ir_on) {
        // camera on, sensitivity "level 3" of the Wii settings, basic mode (10 bytes for two pairs)
        static const uint8_t b1[9] = { 0x02, 0x00, 0x00, 0x71, 0x01, 0x00, 0xAA, 0x00, 0x64 }, b2[2] = { 0x63, 0x03 };
        static const uint8_t on = 0x08, basic = 0x01;
        one(d, 0x13, 0x04);
        one(d, 0x1A, 0x04);
        write_reg(d, 0xB00030, &on, 1);
        write_reg(d, 0xB00000, b1, 9);
        write_reg(d, 0xB0001A, b2, 2);
        write_reg(d, 0xB00033, &basic, 1);
        write_reg(d, 0xB00030, &on, 1);
    }
    // the status reply tells if a Nunchuk is in, and then the report mode goes out
    one(d, 0x15, 0x00);
}

void wm_dev_set_rumble(wm_dev *d, int on)
{
    on = on != 0;
    if (on == d->rumble) return;
    d->rumble = on;
    d->rumble_dirty = 1;
}

int wm_dev_input(wm_dev *d, const uint8_t *b, int len)
{
    wm_report r;
    if (wm_parse(b, len, &r)) return 0;
    d->hold = r.buttons | (d->hold & 0x6000u);
    if (r.id == 0x20) {
        int ext = b[3] & 0x02;
        if (ext && d->ext == WM_EXT_NONE) {
            static const uint8_t k55 = 0x55, k00 = 0x00;
            write_reg(d, 0xA400F0, &k55, 1);
            write_reg(d, 0xA400FB, &k00, 1);
            read_mem(d, 0x04, 0xA400FA, 6);
            read_mem(d, 0x04, 0xA40020, 16);
            d->ext = WM_EXT_OTHER;
        } else if (!ext) {
            d->ext = WM_EXT_NONE;
            d->hold &= ~0x6000u;
            d->stick[0] = d->stick[1] = 0;
            d->nacc[0] = d->nacc[2] = 0;
            d->nacc[1] = -1;
        }
        // after a status report the remote sends no data until the mode is set again
        set_mode(d);
        return 0;
    }
    if (r.id == 0x21) {
        if (d->qwait == 2) d->qwait = 0;
        int size = (b[3] >> 4) + 1, addr = b[4] << 8 | b[5];
        const uint8_t *p = b + 6;
        if (b[3] & 0x0F) return 0;
        if (addr == 0x0016 && size >= 10 && wm_cal_parse_remote(p, &d->cal)) wm_cal_default_remote(&d->cal);
        if (addr == 0x00FA && size >= 6) d->ext = p[2] == 0xA4 && p[3] == 0x20 && p[4] == 0 && p[5] == 0 ? WM_EXT_NUNCHUK : WM_EXT_OTHER;
        if (addr == 0x0020 && size >= 16 && wm_cal_parse_nunchuk(p, &d->ncal)) wm_cal_default_nunchuk(&d->ncal);
        return 0;
    }
    if (r.id == 0x22) {
        if (d->qwait == 1) d->qwait = 0;
        return 0;
    }
    d->hold = r.buttons;
    if (r.has_acc) wm_acc_kpad(r.acc, &d->cal, d->acc);
    if (d->ir_on && (r.id == 0x33 || r.id == 0x36 || r.id == 0x37)) {
        static const int noflip[2] = { 0, 0 };
        d->dpd = wm_ir_pos(&d->irs, &r, 1.0f, noflip, d->pos);
    }
    if (d->ext == WM_EXT_NUNCHUK && r.ext_len >= 6) {
        uint32_t zc;
        wm_nunchuk(r.ext, &d->ncal, d->stick, d->nacc, &zc);
        d->hold |= zc;
    }
    d->fresh = 1;
    return 1;
}

int wm_dev_output(wm_dev *d, uint8_t out[WM_REPORT], double now)
{
    if (d->rumble_dirty) {
        // rumble rides on bit 0 of every output report; 0x10 sets only that bit
        d->rumble_dirty = 0;
        out[0] = 0x10;
        out[1] = (uint8_t)d->rumble;
        return 2;
    }
    if (d->qwait && now - d->qt < 0.3) return 0;
    d->qwait = 0;
    if (!d->qn) return 0;
    int len = d->q[0].len;
    memcpy(out, d->q[0].b, WM_REPORT);
    out[1] |= (uint8_t)d->rumble;
    d->qwait = d->q[0].wait;
    d->qt = now;
    memmove(&d->q[0], &d->q[1], sizeof d->q[0] * (size_t)--d->qn);
    return len;
}

// ---- shared state ----

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static inwm_state remote;
static struct { float acc[3], nacc[3]; double t; int src; } ring[128];
static int rhead, rcount;
static float gyro_acc[2];
static volatile int pad_motion, last_remote;

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

void inwm_set_remote(const wm_dev *d, int connected)
{
    pthread_mutex_lock(&mx);
    remote.connected = connected;
    if (connected) {
        remote.nunchuk = d->ext == WM_EXT_NUNCHUK;
        remote.ir_on = d->ir_on;
        remote.dpd = d->dpd;
        remote.hold = d->hold;
        memcpy(remote.stick, d->stick, sizeof remote.stick);
        memcpy(remote.pos, d->pos, sizeof remote.pos);
    }
    pthread_mutex_unlock(&mx);
}

int inwm_get(inwm_state *s)
{
    pthread_mutex_lock(&mx);
    *s = remote;
    pthread_mutex_unlock(&mx);
    return s->connected;
}

void inwm_push(int src, const float acc[3], const float nacc[3])
{
    double t = now_s();
    pthread_mutex_lock(&mx);
    int i = (rhead + rcount) % 128;
    if (rcount == 128) rhead = (rhead + 1) % 128;
    else rcount++;
    memcpy(ring[i].acc, acc, sizeof ring[i].acc);
    memcpy(ring[i].nacc, nacc, sizeof ring[i].nacc);
    ring[i].t = t;
    ring[i].src = src;
    pthread_mutex_unlock(&mx);
}

int inwm_take(int src, float acc[][3], float nacc[][3], int max)
{
    static int idx[128];
    double old = now_s() - 0.1;
    int n = 0, out = 0;
    pthread_mutex_lock(&mx);
    // samples older than 0.1 s (a load, a pause) are not this frame's motion
    for (int k = 0; k < rcount; k++) {
        int i = (rhead + k) % 128;
        if (ring[i].src == src && ring[i].t >= old) idx[n++] = i;
    }
    int m = n < max ? n : max;
    for (int k = 0; k < m; k++) {
        int i = idx[(k + 1) * n / m - 1];
        memcpy(acc[out], ring[i].acc, sizeof acc[0]);
        memcpy(nacc[out++], ring[i].nacc, sizeof nacc[0]);
    }
    rhead = rcount = 0;
    pthread_mutex_unlock(&mx);
    return out;
}

void inwm_gyro_add(float yaw, float pitch)
{
    pthread_mutex_lock(&mx);
    gyro_acc[0] += yaw;
    gyro_acc[1] += pitch;
    pthread_mutex_unlock(&mx);
}

void inwm_gyro_take(float *yaw, float *pitch)
{
    pthread_mutex_lock(&mx);
    *yaw = gyro_acc[0];
    *pitch = gyro_acc[1];
    gyro_acc[0] = gyro_acc[1] = 0;
    pthread_mutex_unlock(&mx);
}

void inwm_pad_motion(int on) { pad_motion = on; }
int inwm_pad_motion_on(void) { return pad_motion; }

void inwm_sdl_to_kpad(const float s[3], float out[3])
{
    const float g = 9.80665f;
    // a pad held flat is a remote pointed at the screen: rest = (0, -1, 0), front up = +z
    out[0] = s[0] / g;
    out[1] = -s[1] / g;
    out[2] = -s[2] / g;
    for (int i = 0; i < 3; i++) out[i] = out[i] < -3.4f ? -3.4f : out[i] > 3.4f ? 3.4f : out[i];
}

inwm_profile inwm_cfg = { 0, 0, 1.0f };

void inwm_cfg_reset(void)
{
    inwm_cfg.motion = inwm_cfg.gyro_aim = 0;
    inwm_cfg.gyro_sens = 1.0f;
}

int inwm_cfg_set(const char *name, const char *v)
{
    if (!strcasecmp(name, "motion")) inwm_cfg.motion = atoi(v) != 0;
    else if (!strcasecmp(name, "gyro_aim")) inwm_cfg.gyro_aim = atoi(v) != 0;
    else if (!strcasecmp(name, "gyro_sens")) inwm_cfg.gyro_sens = (float)atof(v) < 0.1f ? 0.1f : (float)atof(v) > 5 ? 5 : (float)atof(v);
    else return 0;
    return 1;
}

void inwm_cfg_write(FILE *f)
{
    if (inwm_cfg.motion) fprintf(f, "set motion 1\n");
    if (inwm_cfg.gyro_aim) fprintf(f, "set gyro_aim 1\n");
    if (inwm_cfg.gyro_sens != 1.0f) fprintf(f, "set gyro_sens %g\n", (double)inwm_cfg.gyro_sens);
}

void inwm_note_input(int r, int other)
{
    if (r) last_remote = 1;
    else if (other) last_remote = 0;
}

int inwm_last_input(void) { return last_remote; }
