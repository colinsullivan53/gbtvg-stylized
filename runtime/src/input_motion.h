// input_motion.h: the motion half of one emulated Wii Remote + Nunchuk: real sensors, mouse and stick flicks, gesture keys
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef INPUT_MOTION_H
#define INPUT_MOTION_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// Screen directions of a slam. MDIR_AUTO takes the move stick, the look stick or the last mouse motion.
enum { MDIR_NONE, MDIR_UP, MDIR_DOWN, MDIR_LEFT, MDIR_RIGHT, MDIR_AUTO };
// Bits of motion_in.sensors and input_host_state.pad_motion
enum { MOTION_ACC = 1, MOTION_NACC = 2, MOTION_GYRO = 4 };

typedef struct {
    float dt;               // seconds since the last poll
    int slam;               // MDIR_* on the poll a Slam key goes down (or repeats)
    int shake, nshake;      // Wii Remote or Nunchuk shake keys held
    float mouse[2];         // mouse counts x sensitivity this poll, +x right, +y down
    float move[2], look[2]; // move and look stick (or keys), -1..1, +y up
    int listen;             // the game has its slam detector on for this remote
    float flick;            // flick strength setting, 0 = no flick slams
    int sensors;            // MOTION_* bits: acc, nacc hold real device data
    float acc[3], nacc[3];  // device acceleration in KPAD g
} motion_in;

typedef struct {
    float win[6][3];        // recent mouse motion: dx, dy, dt
    int iwin;
    float stick_peak[2], stick_time;
    int stick_out;
    float last_mouse[2], last_mouse_age;
    float swing_time, since_slam;
    int swing_code;
    int shake_phase;
} motion_t;

void motion_reset(motion_t *m);
// Writes acc and nacc for this poll. Returns the slam code it started (1..4), or 0.
int motion_step(motion_t *m, const motion_in *in, float acc[3], float nacc[3]);
// 1 while the game's slam detector (gesture mode 4) is on for remote chan.
int motion_game_listening(int chan);
// The game took a slam on chan since the last call (its Slam Min Wait timer restarted).
int motion_game_slammed(int chan);
// SDL sensor data (m/s^2, SDL axes) to KPAD g.
void motion_from_sdl(const float sdl[3], float kpad[3]);

// The tuning, for tests and the docs
#define MOTION_FLICK_DIST 0.8f      // wrangle cursor travel (pointer units) in MOTION_FLICK_TIME at flick strength 1
#define MOTION_FLICK_TIME 0.1f
#define MOTION_SWING_TIME 0.06f     // how long a synthetic swing holds its spike
#define MOTION_SLAM_WAIT 0.5f       // the game's Slam Min Wait

#ifdef __cplusplus
}
#endif
#endif
