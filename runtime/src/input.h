// input.h: pad HLE (KPAD, WPAD, PAD) fed from host keys and mouse through a bindings file
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef INPUT_H
#define INPUT_H
#include "input_host.h"
#ifdef __cplusplus
extern "C" {
#endif

// Set by main.c before the guest starts. NULL means the default.
extern const char *input_script_path, *input_bindings_path;

// Wii Remote and Nunchuk state that one KPADRead returns.
typedef struct {
    uint32_t hold;
    float acc[3], nacc[3];  // remote and Nunchuk acceleration in g
    float pos[2];           // IR pointer, -1..1, +y is down
    float stick[2];         // Nunchuk stick, -1..1, +y is up
} input_wii_state;

void input_init(void);
void input_make_state(input_wii_state *w);
int input_make_state_p2(input_wii_state *w);    // local co-op P2, after input_make_state; 1 = its device is there
int input_make_state_pn(int p, input_wii_state *w);  // the same for player p, 1..3
void input_dump_controls(void);

// The bindings as the settings screen sees them: actions with up to INPUT_SLOTS keys and INPUT_PAD_SLOTS pad codes.
// Slot s < INPUT_SLOTS is a key, the next INPUT_PAD_SLOTS slots are pad codes. Any thread; the table is locked.
#define INPUT_SLOTS 3
#define INPUT_PAD_SLOTS 2
#define INPUT_ALL_SLOTS (INPUT_SLOTS + INPUT_PAD_SLOTS)
typedef struct { const char *target, *label; } input_action;
int input_action_count(void);
const input_action *input_action_get(int i);
int input_action_key(int action, int slot);
void input_action_set(int action, int slot, int key);   // key 0 clears; the key leaves every other action
void input_bindings_reset(void);
int input_bindings_save(void);                           // writes the active profile file
int input_key_reserved(int key);                         // host keys that no action may take
const char *input_key_label(int key, int dev);           // display name; pad codes follow dev (INPUT_DEV_*)
float input_pointer_speed(void);
void input_set_pointer_speed(float v);

// Bind profiles. "" is the default profile (input_bindings.txt); NAME is input_bindings.NAME.txt next to it.
int input_profile_list(char (*names)[32], int max);     // "" first, then the names found on disk
const char *input_profile_active(void);
int input_profile_switch(const char *name);              // reads the file and makes it active; -1 if missing
int input_profile_save_as(const char *name);             // writes the table as NAME and makes it active
int input_profile_load(void);                            // reads the active file again

// The device that gave the last input, INPUT_DEV_*; for button prompts.
int input_active_device(void);
int input_pad_label_type(void);                          // INPUT_DEV_PAD_* of the last pad seen

// PC camera input. Degrees since the last call, +x right, +y up, with camera_sens and invert_y applied.
// It collects mouse motion and the CAMERA_* bindings only while the pointer is pinned (centred, no edge turn).
void input_camera_delta(float *dx, float *dy);
void input_set_pointer_pinned(int on);
int input_pointer_pinned(void);

// Asks for the settings screen; the pause menu opens first when it is not up.
void input_request_settings(void);

#ifdef __cplusplus
}
#endif
#endif
