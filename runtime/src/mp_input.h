// mp_input.h: the per-tick input record that the KPAD and WPAD HLE take in deterministic mode (the netplay payload)
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MP_INPUT_H
#define MP_INPUT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define MP_INPUT_VERSION 2
#define MP_CHANNELS 4                   // Wii Remotes 1..4 = players 1..4
#define MP_INPUT_WORDS 56               // wire size in 32-bit little-endian words

enum { MP_CH_PRESENT = 1, MP_CH_GAMEPAD = 2 };     // mp_pad.flags
enum { MP_CAM_INVERT = 1 };                         // mp_input_rec.cam_flags

// One Wii Remote + Nunchuk for one tick. The HLE makes trig, release, speeds and magnitudes from two ticks.
typedef struct {
    uint32_t flags;         // MP_CH_*: no PRESENT = no remote (WPADProbe -1)
    uint32_t hold;          // WPAD button bits
    float acc[3], nacc[3];  // remote and Nunchuk acceleration in g
    float pos[2];           // IR pointer, -1..1, +y down
    float stick[2];         // Nunchuk stick, -1..1, +y up
} mp_pad;

// Tick N = the Nth KPADRead of channel 0, the game's one input read per frame (0x80016D44).
typedef struct {
    uint16_t version, words;
    uint32_t tick;
    mp_pad ch[MP_CHANNELS];
    float cam[2];           // PC camera counts at sensitivity 1, +x right, +y down; channel 0 owns them
    float cam_sens;         // the sensitivity the counts were scaled by, for logs only
    uint32_t cam_flags;     // MP_CAM_*
    uint32_t reserved[2];
} mp_input_rec;

// Fills ch[0] (and the camera) for tick r->tick, or every channel of mask for a multi-channel source.
// With one local channel above 0 (a netplay client) the ch[0] output moves there, and its camera counts move its pointer.
typedef void (*mp_input_source)(mp_input_rec *r, uint32_t mask);
void mp_input_set_source(mp_input_source f, uint32_t local_mask);
void mp_input_set_present(uint32_t mask);  // channels that neutral records mark as present
void mp_input_set_local(uint32_t mask);    // a session picks the local channels; wins over set_source
void mp_input_set_delay(uint32_t ticks);    // before the first read only
void mp_input_neutral(mp_input_rec *r, uint32_t tick);

// The queue. A tick is complete when every channel of need_mask has come in; netplay puts the remote channels.
void mp_input_put(const mp_input_rec *r, uint32_t mask);
void mp_input_set_need(uint32_t need_mask);
// Netplay hook: called while tick has no complete record. Returns 0 to keep waiting, -1 to give up.
extern int (*mp_input_wait)(uint32_t tick);
// Netplay hooks: each local record as it is made, and each tick at its start (guest thread).
extern void (*mp_input_on_local)(const mp_input_rec *r, uint32_t mask);
extern void (*mp_input_on_tick)(uint32_t tick);
void mp_input_log_to(const char *path);
uint32_t mp_input_tick(void);

void mp_input_pack(const mp_input_rec *r, uint8_t out[MP_INPUT_WORDS * 4]);
int mp_input_unpack(mp_input_rec *r, const uint8_t in[MP_INPUT_WORDS * 4]);

// 1: the KPAD HLE takes input records (deterministic mode, netplay or local co-op). input.c sets it once.
extern int mp_records;
// Two or more Wii Remotes are in use: Force Co-Op is written at each tick, and a missing remote 2 does not freeze play.
extern int mp_two_players;

// The HLE side (input.c). mp_kpad_read returns the sample count and starts a tick on channel 0.
int mp_kpad_read(uint32_t chan, uint32_t buf);
int mp_wpad_present(uint32_t chan);

// The PC camera's delta source in deterministic mode (camera_set_input).
void mp_cam_counts(float *dx, float *dy);
// For game_camera.c: 0 outside deterministic mode; else the values the current tick's record carries.
int mp_camera_values(float *sens, int *invert_y, int *gamepad);

#ifdef __cplusplus
}
#endif
#endif
