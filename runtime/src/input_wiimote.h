// input_wiimote.h: real Wii Remote + Nunchuk over HID, and gyro pad motion, for the KPAD HLE
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef INPUT_WIIMOTE_H
#define INPUT_WIIMOTE_H
#include <stdint.h>
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WM_VID 0x057E
#define WM_PID 0x0306       // RVL-CNT-01, also every DolphinBar slot
#define WM_PID_TR 0x0330    // RVL-CNT-01-TR (MotionPlus inside)
#define WM_REPORT 22        // largest report: id + 21 bytes

// ---- report parsing (no I/O; tests/test_wiimote.c feeds it bytes) ----

typedef struct { float zero[3], one[3]; } wm_acc_cal;          // raw 10-bit counts at 0 g and at 1 g
typedef struct { wm_acc_cal acc; float sx[3], sy[3]; } wm_nun_cal;  // stick min, centre, max

void wm_cal_default_remote(wm_acc_cal *c);
void wm_cal_default_nunchuk(wm_nun_cal *c);
int wm_cal_parse_remote(const uint8_t d[10], wm_acc_cal *c);     // 0 ok; -1 bad checksum, *c unchanged
int wm_cal_parse_nunchuk(const uint8_t d[16], wm_nun_cal *c);

typedef struct {
    int id;
    uint16_t buttons;       // WPAD bits, the same bits the remote sends
    int has_acc;
    uint16_t acc[3];        // raw 10-bit X, Y, Z
    int nir;
    uint16_t ir[4][2];      // visible IR dots, camera pixels 0..1023 x 0..767
    int ext_len;
    uint8_t ext[21];
} wm_report;
int wm_parse(const uint8_t *b, int len, wm_report *r);           // 0 for a report with buttons, -1 otherwise

// KPAD axes in g, the transform of KPADRead (0x80371774): x = -X, y = -Z, z = +Y
void wm_acc_kpad(const uint16_t raw[3], const wm_acc_cal *c, float out[3]);
// Nunchuk bytes after the 0x55/0x00 init (not encrypted). *zc gets the WPAD Z and C bits.
void wm_nunchuk(const uint8_t e[6], const wm_nun_cal *c, float stick[2], float acc[3], uint32_t *zc);

// IR dots to the KPAD pointer: -1..1, +y down. Returns dpd_valid_fg (0, 1 or 2 dots).
typedef struct { float mid[2], half[2]; int have; } wm_ir;
int wm_ir_pos(wm_ir *s, const wm_report *r, float range, const int flip[2], float pos[2]);

// ---- protocol state machine (no I/O): input reports in, output reports out ----

enum { WM_EXT_NONE, WM_EXT_NUNCHUK, WM_EXT_OTHER };
typedef struct {
    int ir_on, rumble, leds;
    int ext;                // WM_EXT_*
    int rumble_dirty;
    wm_acc_cal cal;
    wm_nun_cal ncal;
    wm_ir irs;
    // the latest state
    uint32_t hold;
    float acc[3], nacc[3], stick[2], pos[2];
    int dpd, fresh;         // fresh: a data report came since the last wm_dev_input return
    // queued output reports; a read or write waits for its reply
    struct { uint8_t b[WM_REPORT]; int len, wait; } q[24];
    int qn, qwait;
    double qt;
    uint32_t rd_addr;
} wm_dev;

void wm_dev_init(wm_dev *d, int ir_on);
// One input report. Returns 1 when it was a data report (buttons, motion).
int wm_dev_input(wm_dev *d, const uint8_t *b, int len);
// The next output report to send, or 0. now is in seconds; a lost reply times out after 0.3 s.
int wm_dev_output(wm_dev *d, uint8_t out[WM_REPORT], double now);
void wm_dev_set_rumble(wm_dev *d, int on);

// ---- shared state: the SDL thread writes, the guest thread reads ----

enum { INWM_SRC_REMOTE, INWM_SRC_PAD };
typedef struct {
    int connected, nunchuk, ir_on, dpd;
    uint32_t hold;
    float stick[2], pos[2];
} inwm_state;

void inwm_set_remote(const wm_dev *d, int connected);
int inwm_get(inwm_state *s);                       // 1 while a remote is connected
// Motion samples in KPAD units (g), oldest first. take() keeps at most max, evenly spread over the frame.
void inwm_push(int src, const float acc[3], const float nacc[3]);
int inwm_take(int src, float acc[][3], float nacc[][3], int max);
void inwm_gyro_add(float yaw_deg, float pitch_deg);    // +yaw right, +pitch up
void inwm_gyro_take(float *yaw_deg, float *pitch_deg);
void inwm_pad_motion(int on);                      // the SDL thread has a pad with an accelerometer
int inwm_pad_motion_on(void);
// SDL axes (m/s^2, +x right, +y up, +z toward the player) to KPAD axes in g
void inwm_sdl_to_kpad(const float sdl[3], float out[3]);

// Per bind profile ("set motion 1" lines). Off by default; written only when not default.
typedef struct { int motion, gyro_aim; float gyro_sens; } inwm_profile;
extern inwm_profile inwm_cfg;
void inwm_cfg_reset(void);
int inwm_cfg_set(const char *name, const char *value);  // 1 when the name is ours
void inwm_cfg_write(FILE *f);

// The Wii Remote gave the last input (button prompts follow it)
void inwm_note_input(int remote, int other);
int inwm_last_input(void);

#ifdef __cplusplus
}
#endif
#endif
