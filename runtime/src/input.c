// input.c: KPAD, WPAD and PAD HLE: Wii Remote + Nunchuk on channel 0 (and 1 in local co-op), driven by host input
// SPDX-License-Identifier: GPL-3.0-or-later
#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#include "rt.h"
#include "game_camera.h"
#include "game_pausemenu.h"
#include "gfx.h"
#include "input.h"
#include "input_wiimote.h"
#include "mp_det.h"
#include "mp_input.h"
#include "mp_session.h"
#include "photo_mode.h"
#include "settings.h"
#include "ui.h"
#include "savestate.h"
#include "crash.h"

#define R13 0x8076CDA0u
#define GAME_PTR (R13 - 0x4768)
#define CTRL_BINDS 0x1E4ECu     // CGame offset: one 0x14 record per eControl id
#define CTRL_TABLE 0x804980F0u  // eControl records: id, enum name, label, glyph tag, is_axis, 0
#define CTRL_COUNT 0x3E
#define SCREEN_MGR 0x1F884u     // CGame offset: ScreenManager (ScreenManager.cpp)
#define PAUSE_VTABLE 0x804D7D40u  // cPauseScreen, built by 0x80228FD4

// WPAD button bits in KPADStatus.hold. Nunchuk Z and C share the word.
enum {
    W_LEFT = 0x0001, W_RIGHT = 0x0002, W_DOWN = 0x0004, W_UP = 0x0008, W_PLUS = 0x0010,
    W_2 = 0x0100, W_1 = 0x0200, W_B = 0x0400, W_A = 0x0800, W_MINUS = 0x1000,
    W_Z = 0x2000, W_C = 0x4000, W_HOME = 0x8000,
};

// A camera stick at full throw turns STICK_DEG per second at sensitivity 1; it reaches the camera as mouse counts.
#define STICK_DEG 200.0f
#define PTR_STICK 1.6f          // pointer travel per second (screen width = 2) from a camera stick
#define PRESS 0.5f              // an analog code counts as held from here

const char *input_script_path, *input_bindings_path;

static const char *const key_names[IK_COUNT] = {
    "NONE",
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
    "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
    "SPACE", "ENTER", "ESCAPE", "TAB", "BACKSPACE",
    "LSHIFT", "RSHIFT", "LCTRL", "RCTRL", "LALT", "RALT",
    "UP", "DOWN", "LEFT", "RIGHT",
    "MOUSE_LEFT", "MOUSE_RIGHT", "MOUSE_MIDDLE", "MOUSE_X1", "MOUSE_X2",
    "WHEEL_UP", "WHEEL_DOWN",
    "GRAVE", "MINUS", "EQUALS", "LBRACKET", "RBRACKET", "SEMICOLON", "APOSTROPHE",
    "COMMA", "PERIOD", "SLASH", "BACKSLASH", "CAPSLOCK",
    "INSERT", "DELETE", "HOME", "END", "PGUP", "PGDN",
    "KP0", "KP1", "KP2", "KP3", "KP4", "KP5", "KP6", "KP7", "KP8", "KP9",
    "PAD_A", "PAD_B", "PAD_X", "PAD_Y", "PAD_BACK", "PAD_GUIDE", "PAD_START", "PAD_LS", "PAD_RS",
    "PAD_LB", "PAD_RB", "PAD_UP", "PAD_DOWN", "PAD_LEFT", "PAD_RIGHT",
    "PAD_MISC1", "PAD_RP1", "PAD_LP1", "PAD_RP2", "PAD_LP2", "PAD_TOUCHPAD",
    "PAD_LT", "PAD_RT",
    "PAD_LSTICK_UP", "PAD_LSTICK_DOWN", "PAD_LSTICK_LEFT", "PAD_LSTICK_RIGHT",
    "PAD_RSTICK_UP", "PAD_RSTICK_DOWN", "PAD_RSTICK_LEFT", "PAD_RSTICK_RIGHT",
};

#define NPAD (IK_COUNT - IK_PAD_FIRST)
static const char *const pad_xbox[NPAD] = {
    "A", "B", "X", "Y", "View", "Guide", "Menu", "LS", "RS", "LB", "RB", "Up", "Down", "Left", "Right",
    "Share", "P1", "P3", "P2", "P4", "Touchpad", "LT", "RT",
    "LS up", "LS down", "LS left", "LS right", "RS up", "RS down", "RS left", "RS right",
};
static const char *const pad_ps[NPAD] = {
    "Cross", "Circle", "Square", "Triangle", "Create", "PS", "Options", "L3", "R3", "L1", "R1", "Up", "Down", "Left", "Right",
    "Mic", "RB paddle", "LB paddle", "RF paddle", "LF paddle", "Touchpad", "L2", "R2",
    "L up", "L down", "L left", "L right", "R up", "R down", "R left", "R right",
};

const char *input_key_name(int k) { return k > 0 && k < IK_COUNT ? key_names[k] : "NONE"; }

const char *input_key_label(int k, int dev)
{
    if (k < IK_PAD_FIRST || k >= IK_COUNT) return input_key_name(k);
    return (dev == INPUT_DEV_PAD_PS ? pad_ps : pad_xbox)[k - IK_PAD_FIRST];
}

int input_key_from_name(const char *name)
{
    for (int k = 1; k < IK_COUNT; k++)
        if (!strcasecmp(name, key_names[k])) return k;
    if (!strcasecmp(name, "ESC")) return IK_ESCAPE;
    if (!strcasecmp(name, "RETURN")) return IK_ENTER;
    return IK_NONE;
}

static int is_pad(int k) { return k >= IK_PAD_FIRST; }

// ---- bindings ----

enum { T_BUTTON, T_STICK, T_WALK, T_SLAM, T_SHAKE, T_NSHAKE, T_TRAP, T_CENTER, T_WEAPON, T_CAMERA, T_TILT };
typedef struct { const char *name; int kind; uint32_t arg; } target_t;
static const target_t targets[] = {
    { "A", T_BUTTON, W_A }, { "B", T_BUTTON, W_B }, { "1", T_BUTTON, W_1 }, { "2", T_BUTTON, W_2 },
    { "PLUS", T_BUTTON, W_PLUS }, { "MINUS", T_BUTTON, W_MINUS }, { "HOME", T_BUTTON, W_HOME },
    { "Z", T_BUTTON, W_Z }, { "C", T_BUTTON, W_C },
    { "DPAD_UP", T_BUTTON, W_UP }, { "DPAD_DOWN", T_BUTTON, W_DOWN },
    { "DPAD_LEFT", T_BUTTON, W_LEFT }, { "DPAD_RIGHT", T_BUTTON, W_RIGHT },
    { "STICK_UP", T_STICK, 0 }, { "STICK_DOWN", T_STICK, 1 }, { "STICK_LEFT", T_STICK, 2 }, { "STICK_RIGHT", T_STICK, 3 },
    { "WALK", T_WALK, 0 },
    // slam codes of the detector 0x8027F82C; 0x80266A5C turns 1..4 into the up, down, left, right slam
    { "SLAM_UP", T_SLAM, 1 }, { "SLAM_DOWN", T_SLAM, 2 }, { "SLAM_LEFT", T_SLAM, 3 }, { "SLAM_RIGHT", T_SLAM, 4 },
    { "SLAM_STICK", T_SLAM, 0 },
    { "REMOTE_SHAKE", T_SHAKE, 0 }, { "NUNCHUK_SHAKE", T_NSHAKE, 0 }, { "TRAP_THROW", T_TRAP, 0 },
    { "POINTER_CENTER", T_CENTER, 0 },
    { "WEAPON_NEXT", T_WEAPON, 1 }, { "WEAPON_PREV", T_WEAPON, 3 },
    { "CAMERA_UP", T_CAMERA, 0 }, { "CAMERA_DOWN", T_CAMERA, 1 }, { "CAMERA_LEFT", T_CAMERA, 2 }, { "CAMERA_RIGHT", T_CAMERA, 3 },
    { "TRAP_TILT", T_TILT, 0 },
};
#define NTARGETS (int)(sizeof targets / sizeof targets[0])

#define MAX_BINDS 192
static struct { int key; int target; } binds[MAX_BINDS];
static int nbinds;
static int ptr_relative = 1;
static float ptr_sens = 0.0025f, walk_scale = 0.5f;
static pthread_mutex_t bind_mx = PTHREAD_MUTEX_INITIALIZER;

// The PC defaults, the same lines as input_bindings.txt. Reset in the settings screen loads these.
static const char *const default_binds[] = {
    "MOUSE_LEFT B", "BACKSPACE B", "MOUSE_RIGHT A", "E A", "ENTER A", "ESCAPE 1", "TAB 2", "T 2", "N PLUS", "M MINUS",
    "W STICK_UP", "S STICK_DOWN", "A STICK_LEFT", "D STICK_RIGHT", "LCTRL WALK",
    "SPACE C", "C C", "LSHIFT Z", "Z Z", "F TRAP_THROW", "R NUNCHUK_SHAKE", "X NUNCHUK_SHAKE",
    "MOUSE_MIDDLE SLAM_STICK", "G REMOTE_SHAKE", "V POINTER_CENTER",
    "Q WEAPON_PREV", "WHEEL_DOWN WEAPON_PREV", "WHEEL_UP WEAPON_NEXT",
    "1 DPAD_DOWN", "DOWN DPAD_DOWN", "2 DPAD_LEFT", "LEFT DPAD_LEFT", "3 DPAD_RIGHT", "RIGHT DPAD_RIGHT", "4 DPAD_UP", "UP DPAD_UP",
    "I SLAM_UP", "K SLAM_DOWN", "J SLAM_LEFT", "L SLAM_RIGHT",
};
// Twin-stick pad defaults. Files without "set version 2" get these added at load.
static const char *const default_pad_binds[] = {
    "PAD_LSTICK_UP STICK_UP", "PAD_LSTICK_DOWN STICK_DOWN", "PAD_LSTICK_LEFT STICK_LEFT", "PAD_LSTICK_RIGHT STICK_RIGHT",
    "PAD_RSTICK_UP CAMERA_UP", "PAD_RSTICK_DOWN CAMERA_DOWN", "PAD_RSTICK_LEFT CAMERA_LEFT", "PAD_RSTICK_RIGHT CAMERA_RIGHT",
    "PAD_RT B", "PAD_B B", "PAD_A A", "PAD_LT A", "PAD_START 1", "PAD_BACK 2", "PAD_RS PLUS", "PAD_LS C",
    "PAD_LB Z", "PAD_Y TRAP_THROW", "PAD_X NUNCHUK_SHAKE", "PAD_RB WEAPON_NEXT",
    "PAD_DOWN DPAD_DOWN", "PAD_LEFT DPAD_LEFT", "PAD_RIGHT DPAD_RIGHT", "PAD_UP DPAD_UP",
};
#define NDEF (int)(sizeof default_binds / sizeof default_binds[0])
#define NDEF_PAD (int)(sizeof default_pad_binds / sizeof default_pad_binds[0])

// Menu order and names of the targets.
static const input_action actions[] = {
    { "STICK_UP", "Move forward" }, { "STICK_DOWN", "Move back" }, { "STICK_LEFT", "Move left" }, { "STICK_RIGHT", "Move right" },
    { "CAMERA_UP", "Look up" }, { "CAMERA_DOWN", "Look down" }, { "CAMERA_LEFT", "Look left" }, { "CAMERA_RIGHT", "Look right" },
    { "WALK", "Walk" }, { "C", "Camera lock, dodge (C)" },
    { "B", "Fire, menu back (B)" }, { "A", "Interact, second fire, menu OK (A)" },
    { "NUNCHUK_SHAKE", "Shake Nunchuk: remove slime (pad: also capture stream, slam)" },
    { "SLAM_STICK", "Slam in the mouse direction, start the capture stream" },
    { "Z", "Deploy trap (Z)" }, { "TRAP_THROW", "Throw trap" }, { "TRAP_TILT", "Throw trap, analog tilt (stick or trigger)" },
    { "WEAPON_NEXT", "Next weapon" }, { "WEAPON_PREV", "Previous weapon" },
    { "DPAD_DOWN", "Blast Stream (D-pad down)" }, { "DPAD_LEFT", "Slime Blower (D-pad left)" },
    { "DPAD_RIGHT", "Stasis Stream (D-pad right)" }, { "DPAD_UP", "P.K.E. Meter (D-pad up)" },
    { "1", "Pause (1)" }, { "2", "Tobin's Spirit Guide (2)" }, { "PLUS", "Next page, skip scene (+)" }, { "MINUS", "Previous page (-)" },
    { "SLAM_UP", "Slam up" }, { "SLAM_DOWN", "Slam down" }, { "SLAM_LEFT", "Slam left" }, { "SLAM_RIGHT", "Slam right" },
    { "REMOTE_SHAKE", "Shake Wii Remote" }, { "POINTER_CENTER", "Centre the pointer" }, { "HOME", "Home button" },
};
#define NACTIONS (int)(sizeof actions / sizeof actions[0])

static int file_version;

// Caller holds bind_mx.
static int parse_line(const char *line, const char *where, int lineno)
{
    char a[64], b[64], c[64];
    int n = sscanf(line, "%63s %63s %63s", a, b, c);
    if (n <= 0 || a[0] == '#') return 0;
    if (!strcasecmp(a, "set") && n == 3) {
        if (!strcasecmp(b, "pointer")) ptr_relative = strcasecmp(c, "absolute") != 0;
        else if (!strcasecmp(b, "sensitivity")) ptr_sens = (float)atof(c);
        else if (!strcasecmp(b, "walk_scale")) walk_scale = (float)atof(c);
        else if (!strcasecmp(b, "version")) file_version = atoi(c);
        else if (inwm_cfg_set(b, c)) return 0;
        else goto bad;
        return 0;
    }
    if (n < 2) goto bad;
    int k = input_key_from_name(a);
    if (k == IK_NONE) goto bad;
    for (int t = 0; t < NTARGETS; t++) {
        if (strcasecmp(b, targets[t].name)) continue;
        if (nbinds == MAX_BINDS) goto bad;
        for (int i = 0; i < nbinds; i++)
            if (binds[i].key == k && binds[i].target == t) return 0;
        binds[nbinds].key = k;
        binds[nbinds++].target = t;
        return 1;
    }
bad:
    fprintf(stderr, "input: %s:%d: bad line: %s\n", where, lineno, line);
    return 0;
}

static void load_defaults(void)
{
    nbinds = 0;
    for (int i = 0; i < NDEF; i++) parse_line(default_binds[i], "default", i + 1);
    for (int i = 0; i < NDEF_PAD; i++) parse_line(default_pad_binds[i], "default", NDEF + i + 1);
}

// Replaces the table with the file. -1 when the file cannot be read; the table is then not changed.
static int load_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    int no = 0, pads = 0;
    pthread_mutex_lock(&bind_mx);
    nbinds = 0;
    file_version = 1;
    inwm_cfg_reset();
    while (fgets(line, sizeof line, f)) {
        char *h = strchr(line, '#');
        if (h) *h = 0;
        parse_line(line, path, ++no);
    }
    fclose(f);
    for (int i = 0; i < nbinds; i++) pads += is_pad(binds[i].key);
    if (file_version < 2 && !pads) {
        for (int i = 0; i < NDEF_PAD; i++) parse_line(default_pad_binds[i], "default", i + 1);
        printf("input: %s has no pad lines, %d default pad bindings added\n", path, NDEF_PAD);
    }
    int n = nbinds;
    pthread_mutex_unlock(&bind_mx);
    return n;
}

// ---- bind profiles: input_bindings.txt is the default, NAME lives in input_bindings.NAME.txt ----

static char base_path[1024];

static void profile_path(const char *name, char *out, size_t n)
{
    if (!name || !name[0]) { snprintf(out, n, "%s", base_path); return; }
    const char *dot = strrchr(base_path, '.'), *sl = strrchr(base_path, '/'), *bs = strrchr(base_path, '\\');
    if (bs > sl) sl = bs;
    int stem = dot && dot > (sl ? sl : base_path) ? (int)(dot - base_path) : (int)strlen(base_path);
    snprintf(out, n, "%.*s.%s.txt", stem, base_path, name);
}

static const char *active_path(void)
{
    static char p[1100];
    profile_path(settings.bind_profile, p, sizeof p);
    return p;
}

static int clean_name(const char *in, char *out)
{
    int n = 0;
    for (; *in && n < 31; in++)
        if (isalnum((unsigned char)*in) || *in == '_' || *in == '-') out[n++] = *in;
    out[n] = 0;
    if (!strcasecmp(out, "default")) out[0] = 0;
    return n;
}

static void set_active(const char *name)
{
    snprintf(settings.bind_profile, sizeof settings.bind_profile, "%s", name);
    settings_commit(&settings.bind_profile);
}

const char *input_profile_active(void) { return settings.bind_profile; }

int input_profile_list(char (*names)[32], int max)
{
    int n = 0;
    if (max > 0) names[n++][0] = 0;
    char dir[1024], stem[1024];
    snprintf(dir, sizeof dir, "%s", base_path);
    char *sl = strrchr(dir, '/'), *bs = strrchr(dir, '\\');
    if (bs > sl) sl = bs;
    const char *file = sl ? sl + 1 : dir;
    snprintf(stem, sizeof stem, "%s", file);
    char *dot = strrchr(stem, '.');
    if (dot) *dot = 0;
    if (sl) *sl = 0;
    else snprintf(dir, sizeof dir, ".");
    DIR *d = opendir(dir);
    if (!d) return n;
    size_t sn = strlen(stem);
    for (struct dirent *e; (e = readdir(d)) && n < max;) {
        size_t len = strlen(e->d_name);
        if (len <= sn + 5 || strncmp(e->d_name, stem, sn) || e->d_name[sn] != '.' || strcmp(e->d_name + len - 4, ".txt")) continue;
        char nm[64], c[32];
        snprintf(nm, sizeof nm, "%.*s", (int)(len - sn - 5), e->d_name + sn + 1);
        if (clean_name(nm, c) && !strcmp(c, nm)) snprintf(names[n++], 32, "%s", c);
    }
    closedir(d);
    // sorted after the default entry
    for (int i = 1; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (strcasecmp(names[j], names[i]) < 0) { char t[32]; memcpy(t, names[i], 32); memcpy(names[i], names[j], 32); memcpy(names[j], t, 32); }
    return n;
}

int input_profile_switch(const char *name)
{
    char c[32], p[1100];
    clean_name(name, c);
    profile_path(c, p, sizeof p);
    int n = load_file(p);
    if (n < 0) { fprintf(stderr, "input: profile \"%s\": cannot read %s\n", c, p); return -1; }
    set_active(c);
    printf("input: profile \"%s\" active, %d bindings from %s\n", c[0] ? c : "default", n, p);
    return 0;
}

int input_profile_save_as(const char *name)
{
    char c[32];
    clean_name(name, c);
    set_active(c);
    printf("input: profile \"%s\" saved\n", c[0] ? c : "default");
    return input_bindings_save();
}

int input_profile_load(void)
{
    int n = load_file(active_path());
    if (n < 0) { fprintf(stderr, "input: cannot read %s\n", active_path()); return -1; }
    printf("input: profile reloaded, %d bindings from %s\n", n, active_path());
    return 0;
}

void input_bindings_reset(void)
{
    pthread_mutex_lock(&bind_mx);
    load_defaults();
    pthread_mutex_unlock(&bind_mx);
    printf("input: bindings reset to the %d defaults\n", nbinds);
}

static const input_backend *backend;
static input_host_state raw;    // all host devices, polled once per tick
static int coop_on;             // local co-op: P2..P4 play on channels 1..3
static int coop_n = 2;          // local co-op players, at most MP_CHANNELS
static void cam_counts(float *dx, float *dy);
static void mp_source(mp_input_rec *r, uint32_t mask);

static void find_base_path(void)
{
    if (input_bindings_path) { snprintf(base_path, sizeof base_path, "%s", input_bindings_path); return; }
    char exe[1024];
    if (!rt_exe_dir(exe, sizeof exe - 32)) {
        // Linux keeps the file one level up from build-v3/. Windows keeps it next to the exe
#ifdef _WIN32
        strcat(exe, "/input_bindings.txt");
#else
        strcat(exe, "/../input_bindings.txt");
#endif
        FILE *f = fopen(exe, "r");
        if (f) { fclose(f); snprintf(base_path, sizeof base_path, "%s", exe); return; }
    }
    snprintf(base_path, sizeof base_path, "input_bindings.txt");
}

void input_init(void)
{
    static int done;
    if (done) return;
    done = 1;
    find_base_path();
    input_bindings_path = base_path;
    int n = -1;
    if (settings.bind_profile[0]) {
        n = load_file(active_path());
        if (n < 0) fprintf(stderr, "input: profile \"%s\" not found, default profile\n", settings.bind_profile), settings.bind_profile[0] = 0;
    }
    if (n < 0) n = load_file(base_path);
    if (n >= 0) printf("input: %d bindings from %s\n", n, active_path());
    else {
        pthread_mutex_lock(&bind_mx);
        load_defaults();
        pthread_mutex_unlock(&bind_mx);
        printf("input: no bindings file, %d default bindings\n", nbinds);
    }
    // in a netplay session settings.local_coop is already off
    coop_on = settings.local_coop != 0;
    mp_records = mp_det || coop_on;
    mp_two_players |= coop_on;
    camera_set_input(mp_records ? mp_cam_counts : cam_counts);
    if (coop_on) coop_n = settings.coop_players < 2 ? 2 : settings.coop_players > MP_CHANNELS ? MP_CHANNELS : settings.coop_players;
    if (mp_records) mp_input_set_source(mp_source, coop_on ? (1u << coop_n) - 1 : 1);
    if (coop_on) printf("input: local co-op, %d players, devices %d %d %d %d\n", coop_n, settings.coop_dev[0], settings.coop_dev[1],
                        settings.coop_dev[2], settings.coop_dev[3]);
    if (settings.camera_wrangle) camera_set_wrangle(settings.camera_wrangle);
    if (settings.aim_assist) camera_set_aim_assist(settings.aim_assist);
    if (input_script_path && input_script_load(input_script_path)) backend = &input_script_backend;
#ifdef _WIN32
    else {
        backend = &input_win32_backend;
        input_sdl_start();
    }
#endif
    printf("input: backend %s, pointer %s, sensitivity %g\n", backend ? backend->name : "none (idle remote)",
           ptr_relative ? "relative" : "absolute", (double)ptr_sens);
}

// ---- bindings for the settings screen ----

static int target_of(const char *name)
{
    for (int t = 0; t < NTARGETS; t++)
        if (!strcmp(targets[t].name, name)) return t;
    return -1;
}

int input_action_count(void) { return NACTIONS; }
const input_action *input_action_get(int i) { return i >= 0 && i < NACTIONS ? &actions[i] : 0; }

// The bind of slot s of target t, or -1. Slots below INPUT_SLOTS hold keys, the rest pad codes.
static int bind_slot(int t, int s)
{
    int pad = s >= INPUT_SLOTS;
    if (pad) s -= INPUT_SLOTS;
    for (int i = 0; i < nbinds; i++)
        if (binds[i].target == t && is_pad(binds[i].key) == pad && s-- == 0) return i;
    return -1;
}

int input_action_key(int a, int s)
{
    if (a < 0 || a >= NACTIONS || s < 0 || s >= INPUT_ALL_SLOTS) return 0;
    pthread_mutex_lock(&bind_mx);
    int i = bind_slot(target_of(actions[a].target), s), k = i >= 0 ? binds[i].key : 0;
    pthread_mutex_unlock(&bind_mx);
    return k;
}

int input_key_reserved(int k) { return k == IK_F8 || k == IK_F9 || k == IK_F10 || k == IK_F12 || k == IK_PAD_GUIDE; }

void input_action_set(int a, int s, int key)
{
    if (a < 0 || a >= NACTIONS || s < 0 || s >= INPUT_ALL_SLOTS || input_key_reserved(key)) return;
    if (key && is_pad(key) != (s >= INPUT_SLOTS)) return;
    int t = target_of(actions[a].target);
    pthread_mutex_lock(&bind_mx);
    // one key does one thing: it leaves every other action first
    for (int i = 0; key && i < nbinds;)
        if (binds[i].key == key && binds[i].target != t) memmove(&binds[i], &binds[i + 1], sizeof binds[0] * (size_t)(--nbinds - i));
        else i++;
    int i = bind_slot(t, s), dup = -1;
    for (int j = 0; key && j < nbinds; j++)
        if (binds[j].key == key && binds[j].target == t) dup = j;
    if (dup >= 0 && dup != i) {
        // the key is in another slot of the same action: swap the two slots
        if (i >= 0) binds[dup].key = binds[i].key;
        else memmove(&binds[dup], &binds[dup + 1], sizeof binds[0] * (size_t)(--nbinds - dup));
        i = bind_slot(t, s);
    }
    if (i >= 0 && key) binds[i].key = key;
    else if (i >= 0) memmove(&binds[i], &binds[i + 1], sizeof binds[0] * (size_t)(--nbinds - i));
    else if (key && nbinds < MAX_BINDS) binds[nbinds++] = (typeof(binds[0])){key, t};
    pthread_mutex_unlock(&bind_mx);
    printf("input: %s slot %d = %s\n", actions[a].target, s + 1, key ? input_key_name(key) : "none");
}

float input_pointer_speed(void) { return ptr_sens; }
void input_set_pointer_speed(float v) { ptr_sens = v; }

// Writes the active profile file in the same format, grouped in menu order.
int input_bindings_save(void)
{
    const char *p = active_path();
    FILE *f = fopen(p, "w");
    if (!f) { fprintf(stderr, "input: cannot write %s\n", p); return -1; }
    fprintf(f, "# input_bindings.txt: host key or pad code -> Wii Remote + Nunchuk, read by gbwii at start (--bindings FILE to change).\n"
               "# The PC Settings screen writes this file. Format: KEY TARGET, or \"set NAME VALUE\". \"#\" starts a comment.\n"
               "# Key names, pad codes and targets: see INPUT.md. A profile NAME is the same format in input_bindings.NAME.txt.\n\n");
    fprintf(f, "set version 2\nset pointer %s\nset sensitivity %g\nset walk_scale %g\n\n", ptr_relative ? "relative" : "absolute",
            (double)ptr_sens, (double)walk_scale);
    inwm_cfg_write(f);
    pthread_mutex_lock(&bind_mx);
    for (int pad = 0; pad < 2; pad++) {
        if (pad) fprintf(f, "\n# gamepad\n");
        for (int a = 0; a < NACTIONS; a++) {
            int t = target_of(actions[a].target);
            for (int i = 0; i < nbinds; i++)
                if (binds[i].target == t && is_pad(binds[i].key) == pad)
                    fprintf(f, "%-16s %-14s # %s\n", input_key_name(binds[i].key), targets[t].name, actions[a].label);
        }
    }
    pthread_mutex_unlock(&bind_mx);
    fclose(f);
    printf("input: wrote %s\n", p);
    return 0;
}

// ---- pause menu and settings screen state (guest thread) ----

volatile int ui_settings_open, ui_pause_open, ui_pause_button, ui_button_hover, ui_capture_action = -1, ui_capture_slot, ui_tab;
volatile float ui_ptr_x = 0.5f, ui_ptr_y = 0.5f;
void (*ui_win_fullscreen)(int on);
void (*ui_win_cursor)(int free);
int (*ui_win_monitors)(char (*names)[64], int max);

static int guest_ptr(uint32_t a) { return (a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u); }

// Walks the ScreenManager stacks for a screen with this vtable: 1 + its depth, or 0.
// Global stack at mgr+0x10, player p at mgr+0x40+p*0x30; each has two lists of {prev, next, screen} nodes.
static int screen_depth(uint32_t vt)
{
    uint32_t game = rd32(GAME_PTR), mgr = guest_ptr(game) ? rd32(game + SCREEN_MGR) : 0;
    if (!guest_ptr(mgr)) return 0;
    for (int st = -1; st < 2; st++)
        for (int l = 0; l < 2; l++) {
            uint32_t list = (st < 0 ? mgr + 0x10 : mgr + 0x40 + 0x30 * (uint32_t)st) + 0xC * (uint32_t)l;
            uint32_t node = rd32(list + 8);
            for (int d = 0; d < 32 && node != list + 4 && guest_ptr(node); d++, node = rd32(node + 4)) {
                uint32_t scr = rd32(node + 8);
                if (guest_ptr(scr) && rd32(scr) == vt) {
                    static int logged;
                    if (!logged++) printf("input: cPauseScreen %08x on stack %d list %d depth %d\n", scr, st, l, d);
                    return d + 1;
                }
            }
        }
    return 0;
}

static uint32_t settings_wait, inject_1;

static void open_settings(int on)
{
    if (ui_settings_open == on) return;
    ui_settings_open = on;
    ui_capture_action = -1;
    settings_wait = 0;
    printf("input: settings screen %s (retrace %u)\n", on ? "open" : "closed", vi_retrace_count);
    if (ui_win_cursor) ui_win_cursor(on);
}

static uint32_t polls;

void input_request_settings(void)
{
    if (ui_settings_open) return;
    if (ui_pause_open) { open_settings(1); return; }
    // the game pauses on the 1 button; the screen opens when the pause menu is up, or after 1.5 s
    inject_1 = polls + 3;
    settings_wait = polls + 45;
}

// ---- active device, camera, rumble ----

static int active_dev = INPUT_DEV_KM, last_pad_type = INPUT_DEV_PAD_XBOX;
int input_active_device(void) { return active_dev; }
int input_pad_label_type(void) { return last_pad_type; }

static volatile int ptr_pinned;
static int cam_log, cam_pad;
static pthread_mutex_t cam_mx = PTHREAD_MUTEX_INITIALIZER;
static float cam_cnt[2];    // mouse counts, +y down
static int cam_unread;

void input_set_pointer_pinned(int on) { ptr_pinned = on != 0; }
// The online P2 has no PC camera: its mouse always moves its own Wii pointer.
int input_pointer_pinned(void) { return (ptr_pinned || camera_pointer_pinned()) && !ui_settings_open && !ui_pause_open && mp_local_player() < 1; }

// The camera's source (game_camera.h): raw counts, it applies sensitivity and invert itself.
static void cam_counts(float *dx, float *dy)
{
    pthread_mutex_lock(&cam_mx);
    *dx = cam_cnt[0];
    *dy = cam_cnt[1];
    cam_cnt[0] = cam_cnt[1] = 0;
    cam_unread = 0;
    pthread_mutex_unlock(&cam_mx);
}

void input_camera_delta(float *dx, float *dy)
{
    float x, y, k = CAMERA_DEG_PER_COUNT * settings.camera_sens;
    cam_counts(&x, &y);
    *dx = x * k;
    *dy = (settings.invert_y ? y : -y) * k;
}

static int rumble_now;

static void rumble(int on)
{
    static unsigned n;
    int s = on ? settings.rumble : 0;
    if (s == rumble_now) return;
    rumble_now = s;
    if (n++ < 20) printf("input: rumble %d (retrace %u)\n", s, vi_retrace_count);
    input_sdl_rumble(s);
}

// Local co-op: each player's pad rumbles; a keyboard player has none.
static void coop_rumble(int p, int on)
{
    static int now[4];
    int d = settings.coop_dev[p], s = on && d != COOP_DEV_KM ? settings.rumble : 0;
    if (s == now[p]) return;
    now[p] = s;
    if (d != COOP_DEV_KM) input_sdl_rumble_pad(d - 1, s);
}

// ---- host state to Wii Remote + Nunchuk ----

// One player: the host devices it owns and the state that turns them into a Wii Remote + Nunchuk.
typedef struct {
    input_host_state host;
    float ptr[2];
    struct { uint32_t start; int code; } slam;  // start poll, 0 when idle
    float mwin[16][3];      // recent mouse motion in screen widths (+y down) and the poll dt
    int mwi, slam_pend;     // slam_pend: SLAM_STICK held in a wrangle, it waits for a mouse direction
    float slam_since, abs_prev[2];
    uint32_t trap_held, trap_after;
    float tilt_a;           // TRAP_TILT: last tilt 0..1, held through the release frames
    uint32_t tilt_after;
    int weapon_slot;
    uint32_t weapon_until;
    uint8_t prev_key[IK_COUNT], held_mask[IK_COUNT];
    float val[IK_COUNT];
    uint8_t down[IK_COUNT];
} player_t;
static player_t pl[4], *P = &pl[0];
static float tick_dt;
// Real or pad-shake motion for this tick, oldest first. KPADRead gives all of them (input_wiimote.h).
static float mot_acc[16][3], mot_nacc[16][3];
static int mot_n, motion_keys, pad_shake, pad_motion_live, wm_dpd = -1;

// D-pad weapon slots in cycle order: Blast Stream, Slime Blower, Stasis/Shock, P.K.E. Meter
static const uint32_t weapon_dpad[4] = { W_DOWN, W_LEFT, W_RIGHT, W_UP };
static uint32_t prev_retrace;

static void spike(float acc[3], int code, float g)
{
    // code 1 -y, 2 +y, 3 -x, 4 +x. At rest (y = -1) the -y channel needs 3.26 g, so it gets 4 g of margin.
    if (code <= 2) acc[1] = code == 1 ? -4.0f * g : 3.4f * g;
    else acc[0] = code == 3 ? -3.0f * g : 3.0f * g;
}

// Radial dead zone, then the rest of the throw rescaled to 0..1.
static void stick_codes(float x, float y, float dz, int first)
{
    float m = sqrtf(x * x + y * y), k = 0;
    if (m > dz && m > 0) k = (m > 1 ? 1 : (m - dz) / (1 - dz)) / m;
    x *= k;
    y *= k;
    P->val[first] = y < 0 ? -y : 0;
    P->val[first + 1] = y > 0 ? y : 0;
    P->val[first + 2] = x < 0 ? -x : 0;
    P->val[first + 3] = x > 0 ? x : 0;
}

static void host_values(void)
{
    for (int k = 1; k < IK_COUNT; k++) P->val[k] = P->host.key[k];
    if (P->host.pad_connected) {
        float l[4], r[4], t[2];
        stick_codes(P->host.pad_axis[PAD_LX], P->host.pad_axis[PAD_LY], settings.deadzone_left, IK_PAD_LSTICK_UP);
        memcpy(l, &P->val[IK_PAD_LSTICK_UP], sizeof l);
        stick_codes(P->host.pad_axis[PAD_RX], P->host.pad_axis[PAD_RY], settings.deadzone_right, IK_PAD_RSTICK_UP);
        memcpy(r, &P->val[IK_PAD_RSTICK_UP], sizeof r);
        for (int i = 0; i < 2; i++) t[i] = P->host.pad_axis[PAD_LT + i] < 0.05f ? 0 : P->host.pad_axis[PAD_LT + i];
        // a scripted press of an analog code holds it at full value
        for (int i = 0; i < 4; i++) {
            P->val[IK_PAD_LSTICK_UP + i] = P->host.key[IK_PAD_LSTICK_UP + i] ? 1 : l[i];
            P->val[IK_PAD_RSTICK_UP + i] = P->host.key[IK_PAD_RSTICK_UP + i] ? 1 : r[i];
        }
        for (int i = 0; i < 2; i++) P->val[IK_PAD_LT + i] = P->host.key[IK_PAD_LT + i] ? 1 : t[i];
    } else {
        for (int k = IK_PAD_FIRST; k < IK_COUNT; k++) P->val[k] = 0;
    }
    for (int k = 1; k < IK_COUNT; k++) P->down[k] = P->val[k] >= PRESS;
}

static void pad_to_ui(int open)
{
    static uint8_t sent[IK_COUNT];
    for (int k = IK_PAD_FIRST; k < IK_COUNT; k++) {
        int d = open && P->down[k];
        if (d != sent[k]) { sent[k] = (uint8_t)d; ui_event_pad(k, d); }
    }
}

// Keyboard navigation of the screen. The Win32 backend sends the editing keys itself, so it gets only the rest.
static void keys_to_ui(int open)
{
    static const struct { int ik, ui, win32; } m[] = {
        {IK_UP, UI_KEY_UP, 0}, {IK_DOWN, UI_KEY_DOWN, 0}, {IK_TAB, UI_KEY_TAB, 0}, {IK_SPACE, UI_KEY_SPACE, 0},
        {IK_PGUP, UI_KEY_PGUP, 0}, {IK_PGDN, UI_KEY_PGDN, 0}, {IK_LEFT, UI_KEY_LEFT, 1}, {IK_RIGHT, UI_KEY_RIGHT, 1},
        {IK_ENTER, UI_KEY_ENTER, 1}, {IK_ESCAPE, UI_KEY_ESCAPE, 1},
    };
    static uint8_t sent[sizeof m / sizeof m[0]];
    int script = backend == &input_script_backend;
    for (unsigned i = 0; i < sizeof m / sizeof m[0]; i++) {
        if (m[i].win32 && !script) continue;
        int d = open && !ui_text_active && P->down[m[i].ik];
        if (d != sent[i]) { sent[i] = (uint8_t)d; ui_event_key(m[i].ui, d); }
    }
}

static void profile_cmd(int cmd, const char *name)
{
    if (cmd == UI_CMD_PROFILE_SAVE) input_profile_save_as(name);
    else if (cmd == UI_CMD_PROFILE_SWITCH) input_profile_switch(name);
    else if (cmd == UI_CMD_PROFILE_LOAD) input_profile_load();
    else if (cmd == UI_CMD_PROFILE_RESET) { input_bindings_reset(); input_bindings_save(); }
}

// Local co-op: each player sees only its own device. Solo and netplay: one player has them all.
static void player_host(int p)
{
    input_host_state *h = &pl[p].host;
    *h = raw;
    if (!coop_on) return;
    int d = settings.coop_dev[p];
    if (d == COOP_DEV_KM) {
        memset(&h->key[IK_PAD_FIRST], 0, IK_COUNT - IK_PAD_FIRST);
        memset(h->pad_axis, 0, sizeof h->pad_axis);
        h->pad_connected = 0;
        return;
    }
    memset(h->key, 0, IK_PAD_FIRST);
    h->mouse_dx = h->mouse_dy = h->mouse_abs = 0;
    // without SDL (scripts) gamepad 1 is the backend's pad
    int r = input_sdl_pad(d - 1, h);
    if (r < 0 && d > COOP_DEV_PAD1 && backend == &input_script_backend) r = input_script_pad(d - 1, h);
#ifdef _WIN32
    if (!r && !input_win32_foreground()) r = 1;
#endif
    if (r > 0 || (r < 0 && d != COOP_DEV_PAD1)) {
        memset(&h->key[IK_PAD_FIRST], 0, IK_COUNT - IK_PAD_FIRST);
        memset(h->pad_axis, 0, sizeof h->pad_axis);
        if (r < 0) h->pad_connected = 0;
    }
}

static void map_player(input_wii_state *w, float dt, int p1);

static void neutral(input_wii_state *w)
{
    memset(w, 0, sizeof *w);
    w->acc[1] = -1.0f;
    w->nacc[1] = -1.0f;
}

// Test hook: GBWII_TEST_GYRO_SHAKE=FROM,TO (retraces) feeds a 4 Hz, 2.5 g pad shake as SDL accelerometer samples.
static int test_gyro_shake(void)
{
    static int from = -1, to;
    static unsigned k;
    if (from < 0) {
        const char *e = getenv("GBWII_TEST_GYRO_SHAKE");
        from = 0;
        if (e && sscanf(e, "%d,%d", &from, &to) == 2) printf("input: test pad shake from retrace %d to %d\n", from, to);
    }
    if (!to || vi_retrace_count < (uint32_t)from || vi_retrace_count >= (uint32_t)to) return 0;
    for (int i = 0; i < 8; i++, k++) {
        float s[3] = { 2.5f * 9.80665f * sinf(2 * 3.14159265f * 4 * k / 240.0f), 9.80665f, 0 }, a[3];
        inwm_sdl_to_kpad(s, a);
        inwm_push(INWM_SRC_PAD, a, a);
    }
    return 1;
}

// GBWII_GESTURE_LOG=1: the shake states of the gesture manager (0x8018A350) when they change.
static void gesture_log(void)
{
    static int on = -1, last = -1;
    if (on < 0) on = getenv("GBWII_GESTURE_LOG") != 0;
    uint32_t g = on ? rd32(GAME_PTR) : 0, m = guest_ptr(g) ? rd32(g + 0x1F8E0) : 0;
    if (!guest_ptr(m)) return;
    int st = rd8(m + 4) | rd8(m + 0x54) << 1;
    if (st != last) printf("input: retrace %u remote shake %d nunchuk shake %d (samples %d)\n", vi_retrace_count, st & 1, st >> 1, mot_n);
    last = st;
}

// The slam detector (gesture mode 4, 0x8027F82C) of remote chan in the gesture manager's list, or 0.
static uint32_t slam_det(int chan)
{
    uint32_t g = rd32(GAME_PTR), m = guest_ptr(g) ? rd32(g + 0x1F8E0) : 0;
    if (!guest_ptr(m) || chan < 0 || chan > 3) return 0;
    uint32_t v = m + 0x184 + 0xC * (uint32_t)chan, d = rd32(v), n = rd32(v + 4);
    for (uint32_t i = 0; guest_ptr(d) && i < n && i < 8; i++) {
        uint32_t det = rd32(d + 4 * i);
        if (guest_ptr(det) && rd32(det + 8) == 4) return det;
    }
    return 0;
}

// cEnableSlamMechanic turned the detector on: a wrangle is on.
static int slam_ready(int chan)
{
    uint32_t d = slam_det(chan);
    return d && rd8(d + 4);
}

// Test hooks: GBWII_TEST_SLAM_ON=R turns the slam detector on at retrace R; GBWII_SLAM_LOG logs its four channels.
static void slam_log(void)
{
    static int on = -1, force = -1;
    static float last_wait;
    if (on < 0) {
        const char *f = getenv("GBWII_TEST_SLAM_ON");
        on = getenv("GBWII_SLAM_LOG") != 0;
        force = f ? atoi(f) : 0;
    }
    if (!on && !force) return;
    uint32_t d = slam_det(0);
    if (!d) return;
    if (force && vi_retrace_count >= (uint32_t)force && !rd8(d + 4)) wr8(d + 4, 1), printf("input: slam detector forced on (retrace %u)\n", vi_retrace_count);
    if (!on || !rd8(d + 4)) return;
    // channels 3.4+x, 3.4+y, 3.4-x, 3.4-y: newest sample and fired byte
    static const uint32_t ch[4] = { 0xC, 0x34, 0x5C, 0x84 };
    float v[4], wait = ppc_u2f(rd32(d + 0xB0));
    int fired = 0;
    for (int k = 0; k < 4; k++) {
        uint32_t s = d + ch[k], b = rd32(s), n = rd32(s + 4), i = rd32(s + 0x18);
        v[k] = guest_ptr(b) && n ? ppc_u2f(rd32(b + 4 * ((i + n - 1) % n))) : 0;
        fired |= rd8(s + 0x1C) << k;
    }
    if (fired || wait > last_wait + 0.1f || v[0] != 3.4f || v[1] != 2.4f)
        printf("input: retrace %u slam det on %d ch %.2f %.2f %.2f %.2f fired %x wait %.3f%s\n", vi_retrace_count, rd8(d + 4),
               (double)v[0], (double)v[1], (double)v[2], (double)v[3], fired, (double)wait, wait > last_wait + 0.1f ? " POSTED" : "");
    last_wait = wait;
}

// Counts for the PC camera from the remote's pointer or the gyro, on top of the mouse.
static void add_cam(float dx, float dy)
{
    pthread_mutex_lock(&cam_mx);
    cam_cnt[0] += dx;
    cam_cnt[1] += dy;
    pthread_mutex_unlock(&cam_mx);
}

// The real Wii Remote (buttons 1:1, Nunchuk, IR), gyro pad motion and the pad shake. P1 only; keys and mouse do not come here.
static void remote_and_motion(input_wii_state *w, float dt, int other_act)
{
    static uint32_t prev;
    static int ir_owner, have_last;
    static float last_acc[3], last_nacc[3];
    float yaw, pitch;
    inwm_state s;
    inwm_gyro_take(&yaw, &pitch);
    wm_dpd = -1;
    mot_n = 0;
    int open = ui_settings_open;
    if (inwm_get(&s) && !coop_on) {
        uint32_t edge = s.hold & ~prev;
        prev = s.hold;
        // Home opens the PC Settings screen: the game's Home menu is a stub here
        if (edge & W_HOME) { if (open) open_settings(0); else input_request_settings(); }
        inwm_note_input(edge != 0 || fabsf(s.stick[0]) > 0.3f || fabsf(s.stick[1]) > 0.3f, other_act);
        if (!open) {
            w->hold |= s.hold & ~(uint32_t)W_HOME;
            float dz = settings.deadzone_left, m = sqrtf(s.stick[0] * s.stick[0] + s.stick[1] * s.stick[1]);
            if (s.nunchuk && m > dz && m > sqrtf(w->stick[0] * w->stick[0] + w->stick[1] * w->stick[1])) {
                float k = (m > 1 ? 1 : (m - dz) / (1 - dz)) / m;
                w->stick[0] = s.stick[0] * k;
                w->stick[1] = s.stick[1] * k;
            }
            if (s.ir_on && s.dpd) ir_owner = 1;
            else if (abs(P->host.mouse_dx) + abs(P->host.mouse_dy) >= 3) ir_owner = 0;
            if (s.ir_on && s.dpd) {
                float p[2];
                for (int k = 0; k < 2; k++) {
                    p[k] = s.pos[k] * settings.wiimote_ir_range * (settings.wiimote_ir_flip >> k & 1 ? -1 : 1);
                    p[k] = p[k] < -1 ? -1 : p[k] > 1 ? 1 : p[k];
                }
                if (input_pointer_pinned()) {
                    // PC camera: the pointer offset turns the camera, as the right stick does
                    float c[2];
                    for (int k = 0; k < 2; k++) c[k] = fabsf(p[k]) > 0.2f ? (p[k] - copysignf(0.2f, p[k])) / 0.8f : 0;
                    add_cam(c[0] * fabsf(c[0]) * STICK_DEG * dt / CAMERA_DEG_PER_COUNT, c[1] * fabsf(c[1]) * STICK_DEG * dt / CAMERA_DEG_PER_COUNT);
                } else {
                    P->ptr[0] = w->pos[0] = p[0];
                    P->ptr[1] = w->pos[1] = p[1];
                }
            }
            // pointed away from the screen: the game shows its own "point at the screen" signs
            if (s.ir_on && ir_owner && !input_pointer_pinned()) wm_dpd = s.dpd;
        }
        if (!motion_keys && !pad_shake) mot_n = inwm_take(INWM_SRC_REMOTE, mot_acc, mot_nacc, 16);
        if (mot_n) memcpy(last_acc, mot_acc[mot_n - 1], sizeof last_acc), memcpy(last_nacc, mot_nacc[mot_n - 1], sizeof last_nacc), have_last = 1;
        else if (have_last && !motion_keys && !pad_shake) {
            memcpy(mot_acc[0], last_acc, sizeof last_acc);
            memcpy(mot_nacc[0], last_nacc, sizeof last_nacc);
            mot_n = 1;
        }
    } else if (pad_motion_live && !motion_keys && !pad_shake && !open) {
        mot_n = inwm_take(INWM_SRC_PAD, mot_acc, mot_nacc, 16);
    }
    if (pad_shake && !open) {
        // 4 samples per poll at +-3 g on z: pi rad per sample, far over the 75 rad/s of 0x8018A350 at any frame rate
        mot_n = 4;
        for (int i = 0; i < 4; i++) {
            float z = (i + polls) & 1 ? 3.0f : -3.0f;
            mot_acc[i][0] = w->acc[0];
            mot_acc[i][1] = w->acc[1] == -1.0f ? 0 : w->acc[1];
            mot_acc[i][2] = z;
            mot_nacc[i][0] = mot_nacc[i][1] = 0;
            mot_nacc[i][2] = z;
        }
    }
    if (mot_n) {
        memcpy(w->acc, mot_acc[mot_n - 1], sizeof w->acc);
        memcpy(w->nacc, mot_nacc[mot_n - 1], sizeof w->nacc);
    }
    if (inwm_cfg.gyro_aim && !open && active_dev != INPUT_DEV_KM && !coop_on && (yaw != 0 || pitch != 0)) {
        float k = inwm_cfg.gyro_sens;
        if (input_pointer_pinned()) add_cam(yaw * k / CAMERA_DEG_PER_COUNT, -pitch * k / CAMERA_DEG_PER_COUNT);
        else {
            // 40 degrees across the screen at speed 1
            P->ptr[0] += yaw * k / 20;
            P->ptr[1] -= pitch * k / 15;
            for (int i = 0; i < 2; i++) P->ptr[i] = P->ptr[i] < -1 ? -1 : P->ptr[i] > 1 ? 1 : P->ptr[i];
            w->pos[0] = P->ptr[0];
            w->pos[1] = P->ptr[1];
        }
    }
}

void input_make_state(input_wii_state *w)
{
    neutral(w);
    raw.mouse_dx = raw.mouse_dy = raw.dump = raw.ui_cmd = 0;
    if (backend) backend->poll(&raw, vi_retrace_count);
    P = &pl[0];
    player_host(0);
    polls++;
    float dt = (float)(vi_retrace_count - prev_retrace) / 60.0f;
    if (dt > 0.1f || polls == 1) dt = 0.1f;
    prev_retrace = vi_retrace_count;
    tick_dt = dt;
    host_values();
    photo_poll(P->down, P->prev_key, P->val, &P->host.mouse_dx, &P->host.mouse_dy);
    ui_pause_open = screen_depth(PAUSE_VTABLE) > 0;
    ui_pause_button = ui_pause_open && !pausemenu_native_ok;
    switch (P->host.ui_cmd) {
    case UI_CMD_OPEN: input_request_settings(); break;
    case UI_CMD_CLOSE: open_settings(0); break;
    case UI_CMD_TAB: ui_tab = P->host.ui_arg; break;
    case UI_CMD_CAPTURE: ui_capture_action = P->host.ui_arg; ui_capture_slot = P->host.ui_arg2; break;
    case UI_CMD_PIN: input_set_pointer_pinned(P->host.ui_arg); break;
    case UI_CMD_CAMLOG: cam_log = P->host.ui_arg; break;
    default: profile_cmd(P->host.ui_cmd, P->host.ui_str); break;
    }
    int was_open = ui_settings_open;
    if (settings_wait && (ui_pause_open || polls >= settings_wait)) open_settings(1);
    if (ui_close_request) { ui_close_request = 0; open_settings(0); }
    if (pausemenu_req_settings) {
        pausemenu_req_settings = 0;
        if (ui_pause_open && !ui_settings_open) open_settings(1);
    }

    int edge_key = 0, edge_pad = 0, km_act = abs(P->host.mouse_dx) + abs(P->host.mouse_dy) >= 3, pad_act = 0;
    for (int k = 1; k < IK_COUNT; k++) {
        if (!P->down[k] || P->prev_key[k]) continue;
        if (is_pad(k)) { if (!edge_pad) edge_pad = k; pad_act = 1; }
        else { if (!edge_key) edge_key = k; km_act = 1; }
    }
    for (int k = IK_PAD_LSTICK_UP; k < IK_COUNT; k++) pad_act |= P->val[k] > 0.3f;
    if (P->host.pad_connected) last_pad_type = P->host.pad_type ? P->host.pad_type : INPUT_DEV_PAD_OTHER;
    int dev = pad_act && P->host.pad_connected ? last_pad_type : km_act || !P->host.pad_connected ? INPUT_DEV_KM : active_dev;
    if (dev != active_dev) printf("input: active device %d (retrace %u)\n", dev, vi_retrace_count);
    active_dev = dev;
    // aim assist AUTO follows the pad
    if ((dev != INPUT_DEV_KM) != cam_pad) camera_set_gamepad(cam_pad = dev != INPUT_DEV_KM);

    if (edge_key == IK_F10 || edge_pad == IK_PAD_GUIDE) {
        if (ui_settings_open) open_settings(0);
        else input_request_settings();
    } else if (ui_settings_open && !ui_text_active) {
        int a = ui_capture_action, pad_slot = ui_capture_slot >= INPUT_SLOTS;
        if (a >= 0 && (edge_key == IK_ESCAPE || edge_pad == IK_PAD_BACK)) ui_capture_action = -1;
        else if (a >= 0 && (pad_slot ? edge_pad : edge_key) && !input_key_reserved(pad_slot ? edge_pad : edge_key)) {
            input_action_set(a, ui_capture_slot, pad_slot ? edge_pad : edge_key);
            input_bindings_save();
            ui_capture_action = -1;
        } else if (a < 0 && !ui_nav_busy && (edge_key == IK_ESCAPE || edge_key == IK_BACKSPACE || edge_pad == IK_PAD_B)) open_settings(0);
        else if (a < 0 && !ui_nav_busy && (edge_pad == IK_PAD_LB || edge_pad == IK_PAD_RB))
            ui_tab = (ui_tab + (edge_pad == IK_PAD_RB ? 1 : UI_TAB_COUNT - 1)) % UI_TAB_COUNT;
    }
    keys_to_ui(ui_settings_open && was_open && ui_capture_action < 0);
    pad_to_ui(ui_settings_open && was_open);
    // The open screen takes every key; keys held at the switch stay masked until released.
    for (int k = 1; k < IK_COUNT; k++) {
        if ((ui_settings_open || was_open || photo_active()) && P->down[k]) P->held_mask[k] = 1;
        else if (!P->down[k]) P->held_mask[k] = 0;
    }
    // While the pointer is on the PC Settings button, its clicks belong to the button.
    float px = (P->ptr[0] + 1) * 0.5f, py = (P->ptr[1] + 1) * 0.5f;
    ui_ptr_x = px;
    ui_ptr_y = py;
    ui_button_hover = ui_pause_button && !ui_settings_open && px >= UI_BTN_X0 && px < UI_BTN_X1 && py >= UI_BTN_Y0 && py < UI_BTN_Y1;
    if (ui_button_hover) {
        int click = (P->down[IK_MOUSE_LEFT] && !P->prev_key[IK_MOUSE_LEFT]) || (P->down[IK_MOUSE_RIGHT] && !P->prev_key[IK_MOUSE_RIGHT]);
        P->held_mask[IK_MOUSE_LEFT] |= P->down[IK_MOUSE_LEFT];
        P->held_mask[IK_MOUSE_RIGHT] |= P->down[IK_MOUSE_RIGHT];
        // pad keys of A and B click it too
        pthread_mutex_lock(&bind_mx);
        for (int i = 0; i < nbinds; i++) {
            int k = binds[i].key;
            if (!is_pad(k) || targets[binds[i].target].kind != T_BUTTON || !(targets[binds[i].target].arg & (W_A | W_B))) continue;
            click |= P->down[k] && !P->prev_key[k];
            P->held_mask[k] |= P->down[k];
        }
        pthread_mutex_unlock(&bind_mx);
        if (click) open_settings(1);
    }
    if (ui_settings_open) {
        if (P->host.mouse_abs && P->host.win_w > 0 && P->host.win_h > 0 && backend == &input_script_backend) {
            ui_event_mouse_pos((float)P->host.mouse_x / P->host.win_w, (float)P->host.mouse_y / P->host.win_h);
            for (int b = 0; b < 3; b++)
                if (P->down[IK_MOUSE_LEFT + b] != P->prev_key[IK_MOUSE_LEFT + b]) ui_event_mouse_button(b, P->down[IK_MOUSE_LEFT + b]);
        }
        P->host.mouse_dx = P->host.mouse_dy = 0;
    }
    pad_motion_live = inwm_cfg.motion && inwm_pad_motion_on() && active_dev != INPUT_DEV_KM && !coop_on;
    pad_motion_live |= test_gyro_shake();
    map_player(w, dt, 1);
    remote_and_motion(w, dt, km_act || pad_act);
    gesture_log();
    slam_log();
    ss_input_key(ui_settings_open ? 0 : edge_key);
    crash_note_input(w->hold, w->stick, w->pos, edge_key);
}

// P2..P4 of local co-op, after input_make_state in the same tick. Returns 1 when its device is there.
int input_make_state_pn(int p, input_wii_state *w)
{
    neutral(w);
    P = &pl[p];
    player_host(p);
    host_values();
    for (int k = 1; k < IK_COUNT; k++) if (!P->down[k]) P->held_mask[k] = 0;
    if (ui_settings_open) memcpy(P->prev_key, P->down, sizeof P->prev_key);
    else map_player(w, tick_dt, 0);
    int on = settings.coop_dev[p] == COOP_DEV_KM || P->host.pad_connected;
    P = &pl[0];
    return on;
}

int input_make_state_p2(input_wii_state *w) { return input_make_state_pn(1, w); }

// Mouse motion of the last t seconds in screen widths, +y down.
static void mouse_recent(float t, float *x, float *y)
{
    float s = 0;
    *x = *y = 0;
    for (int i = 0; i < 16 && s < t; i++) {
        const float *e = P->mwin[(P->mwi + 15 - i) & 15];
        *x += e[0], *y += e[1], s += e[2];
    }
}

// Slam code of a screen direction, +y down. 0 for no motion.
static int slam_code_of(float x, float y)
{
    if (x == 0 && y == 0) return 0;
    if (fabsf(x) >= fabsf(y)) return x < 0 ? 3 : 4;
    return y < 0 ? 1 : 2;
}

static void slam_start(int code)
{
    P->slam.start = polls, P->slam.code = code, P->slam_since = 0, P->slam_pend = 0;
}

// SLAM_STICK and the mouse flick. In a wrangle a press with no mouse motion waits for it while held.
static void slam_direction(float dt, float sx, float sy, int held, int km_key)
{
    float mx = P->host.mouse_dx * ptr_sens * 0.5f, my = P->host.mouse_dy * ptr_sens * 0.5f;
    // absolute pointer mode: the window position moves the pointer, as in map_player
    if (!ptr_relative && P->host.mouse_abs && P->host.win_w > 0) {
        mx = (P->host.mouse_x - P->abs_prev[0]) / P->host.win_w;
        my = (P->host.mouse_y - P->abs_prev[1]) / P->host.win_w;
    }
    P->abs_prev[0] = (float)P->host.mouse_x, P->abs_prev[1] = (float)P->host.mouse_y;
    float *e = P->mwin[P->mwi];
    e[0] = mx, e[1] = my, e[2] = dt;
    P->mwi = (P->mwi + 1) & 15;
    P->slam_since = P->slam.start == polls ? 0 : P->slam_since + dt;
    int ready = slam_ready((int)(P - pl)), stick = sy > 0 ? 1 : sy < 0 ? 2 : sx < 0 ? 3 : sx > 0 ? 4 : 0;
    float x, y;
    if (P->slam.start == polls && !P->slam.code) {
        mouse_recent(0.25f, &x, &y);
        // the mouse key takes only the mouse; a pad shake key takes the stick
        int c = !km_key ? stick : hypotf(x, y) >= 0.02f ? slam_code_of(x, y) : 0;
        if (!c && ready && km_key) P->slam.start = 0, P->slam_pend = 1;
        else P->slam.code = c ? c : 1;
    } else if (P->slam_pend) {
        mouse_recent(0.1f, &x, &y);
        if (!ready) P->slam_pend = 0;
        else if (hypotf(x, y) >= 0.02f) slam_start(slam_code_of(x, y));
        else if (!held) P->slam_pend = 0;
    } else if (ready && settings.slam_flick && !P->slam.start && P->slam_since >= 0.5f) {
        // 0.5 s is the game's Slam Min Wait; slower beam dragging stays under the speed
        mouse_recent(0.1f, &x, &y);
        if (hypotf(x, y) >= settings.slam_flick_speed * 0.1f) {
            slam_start(slam_code_of(x, y));
            memset(P->mwin, 0, sizeof P->mwin);
        }
    }
}

// Bindings to buttons, stick, pointer and motion. Only P1 (p1) has the PC camera and the settings screen.
static void map_player(input_wii_state *w, float dt, int p1)
{
    float stick[4] = { 0 }, cam[4] = { 0 };
    int walk = 0, shake = 0, nshake = 0, trap = 0, slam_held = 0, slam_km = 0;
    float tilt = 0;
    pthread_mutex_lock(&bind_mx);
    for (int i = 0; i < nbinds; i++) {
        int k = binds[i].key;
        if (P->held_mask[k]) continue;
        const target_t *t = &targets[binds[i].target];
        // sticks and the camera take the analog value, so they also run below PRESS
        if (t->kind == T_STICK && P->val[k] > stick[t->arg]) stick[t->arg] = P->val[k];
        if (t->kind == T_CAMERA && P->val[k] > cam[t->arg]) cam[t->arg] = P->val[k];
        if (t->kind == T_TILT && P->val[k] > tilt) tilt = P->val[k];
        if (!P->down[k]) continue;
        int edge = !P->prev_key[k];
        switch (t->kind) {
        case T_BUTTON: w->hold |= t->arg; break;
        case T_WALK: walk = 1; break;
        case T_SHAKE: shake = 1; break;
        case T_NSHAKE:
            nshake |= is_pad(k) ? 2 : 1;
            // a pad shake also slams toward the stick, as SLAM_STICK does: pads have no slam key by default
            if (is_pad(k) && (edge || (P->slam.start && polls - P->slam.start >= 18))) P->slam.start = polls, P->slam.code = 0;
            break;
        case T_TRAP: trap |= is_pad(k) ? 2 : 1; break;
        case T_CENTER: P->ptr[0] = P->ptr[1] = 0; break;
        case T_WEAPON:
            if (edge) P->weapon_slot = (P->weapon_slot + (int)t->arg) & 3, P->weapon_until = polls + 3;
            break;
        case T_SLAM:
            if (!t->arg) slam_held = 1, slam_km |= !is_pad(k);
            // a held key repeats after the game's 0.5 s Slam Min Wait
            if (edge || (P->slam.start && polls - P->slam.start >= 18)) P->slam.start = polls, P->slam.code = (int)t->arg;
            break;
        }
    }
    pthread_mutex_unlock(&bind_mx);
    memcpy(P->prev_key, P->down, sizeof P->prev_key);
    if (p1 && polls < inject_1) w->hold |= W_1;
    if (polls < P->weapon_until) w->hold |= weapon_dpad[P->weapon_slot];

    // keys give a unit vector, an analog stick keeps its length
    float sx = stick[3] - stick[2], sy = stick[0] - stick[1];
    float len = sqrtf(sx * sx + sy * sy), scale = walk ? walk_scale : 1.0f;
    if (len > 1) sx /= len, sy /= len;
    w->stick[0] = sx * scale;
    w->stick[1] = sy * scale;

    // camera stick: squared response for fine aim near the centre
    float cx = cam[3] - cam[2], cy = cam[0] - cam[1], cl = sqrtf(cx * cx + cy * cy);
    if (cl > 1) cx /= cl, cy /= cl, cl = 1;
    cx *= cl;
    cy *= cl;
    if (p1 && ui_settings_open) {
        // the pointer stays where the screen found it
    } else if (p1 && input_pointer_pinned()) {
        float dx = P->host.mouse_dx + cx * STICK_DEG * dt / CAMERA_DEG_PER_COUNT;
        float dy = P->host.mouse_dy - cy * STICK_DEG * dt / CAMERA_DEG_PER_COUNT;
        pthread_mutex_lock(&cam_mx);
        // KPADRead runs twice per game tick: a reader that stopped draining does not get a burst later
        if (++cam_unread > 8) cam_cnt[0] = cam_cnt[1] = 0, cam_unread = 1;
        cam_cnt[0] += dx;
        cam_cnt[1] += dy;
        pthread_mutex_unlock(&cam_mx);
        P->ptr[0] = P->ptr[1] = 0;
    } else {
        // unpinned: the camera gets nothing, and an old sum is dropped
        if (p1 && (cam_unread || cam_cnt[0] || cam_cnt[1])) { float x, y; cam_counts(&x, &y); }
        if (ptr_relative || !P->host.mouse_abs || P->host.win_w <= 0 || P->host.win_h <= 0) {
            P->ptr[0] += P->host.mouse_dx * ptr_sens;
            P->ptr[1] += P->host.mouse_dy * ptr_sens * (settings.widescreen ? 16.0f / 9.0f : 4.0f / 3.0f);
        } else if (P->host.mouse_abs) {
            int fr[4];
            gfx_fit_rect(P->host.win_w, P->host.win_h, settings.widescreen, fr);
            P->ptr[0] = 2.0f * (P->host.mouse_x - fr[0]) / fr[2] - 1.0f;
            P->ptr[1] = 2.0f * (P->host.mouse_y - fr[1]) / fr[3] - 1.0f;
        }
        P->ptr[0] += cx * PTR_STICK * dt;
        P->ptr[1] -= cy * PTR_STICK * dt;
    }
    for (int i = 0; i < 2; i++) P->ptr[i] = P->ptr[i] < -1 ? -1 : P->ptr[i] > 1 ? 1 : P->ptr[i];
    if (p1 && cam_log) {
        float dx, dy;
        input_camera_delta(&dx, &dy);
        printf("input: retrace %u camera %.3f %.3f pinned %d pointer %.3f %.3f stick %.3f %.3f\n", vi_retrace_count, (double)dx, (double)dy,
               input_pointer_pinned(), (double)P->ptr[0], (double)P->ptr[1], (double)w->stick[0], (double)w->stick[1]);
    }
    w->pos[0] = P->ptr[0];
    w->pos[1] = P->ptr[1];

    slam_direction(dt, sx, sy, slam_held, slam_km);
    if (P->slam.start) {
        uint32_t age = polls - P->slam.start;
        if (age < 2) spike(w->acc, P->slam.code, 1.0f);
        if (age >= 18) P->slam.start = 0;
    }
    // +3, 0, -3, 0 g: both the vector delta and acc_speed (magnitude change) swing
    static const float shake_x[4] = { 3.0f, 0.0f, -3.0f, 0.0f };
    if (shake) w->acc[0] = shake_x[polls & 3];
    if (nshake & 1) w->nacc[0] = shake_x[polls & 3];
    if (p1) pad_shake = nshake == 2;
    // a pad with live motion: Z only, the real tilt of the pad is the Nunchuk
    if (trap == 2 && p1 && pad_motion_live) w->hold |= W_Z, trap = 0;
    int tilting = 0;
    if (!trap && (tilt > 0.15f || P->tilt_after)) {
        // TRAP_TILT: the analog value is the tilt, 0..60 degrees, then the release frames of TRAP_THROW
        if (tilt > 0.15f) P->tilt_a = tilt, P->tilt_after = 4, w->hold |= W_Z;
        else P->tilt_after--;
        float a = P->tilt_a * 60 * 0.0174533f, m = tilt > 0.15f ? 1.0f : 2.5f;
        w->nacc[0] = 0;
        w->nacc[1] = -cosf(a) * m;
        w->nacc[2] = sinf(a) * m;
        tilting = 1;
    }
    // Trap toss: Z held while the Nunchuk tilts up to the 60 degree Trap Down Angle Max.
    if (trap) {
        P->trap_held++;
        P->trap_after = 4;
        w->hold |= W_Z;
    }
    if (trap || P->trap_after) {
        float a = (float)(P->trap_held * 15 > 60 ? 60 : P->trap_held * 15) * 0.0174533f, m = trap ? 1.0f : 2.5f;
        w->nacc[0] = 0;
        w->nacc[1] = -cosf(a) * m;
        w->nacc[2] = sinf(a) * m;
        if (!trap && --P->trap_after == 0) P->trap_held = 0;
    }
    if (p1) motion_keys = shake || (nshake & 1) || P->slam.start || trap || P->trap_after || tilting;
    if (p1 && ui_settings_open && rumble_now) rumble(0);
    if (p1 && P->host.dump) input_dump_controls();
}

// ---- HLE ----

static inline void wrf(uint32_t a, float v) { wr32(a, ppc_f2u(v)); }

static uint32_t prev_hold;
static float prev_pos[2], prev_av, prev_nav;

static float vlen(const float v[3]) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

// The older motion samples behind sample 0, as a real remote gives several per frame. Returns the count.
static int kpad_samples(uint32_t b, uint32_t len, float pav, float pnav)
{
    int n = mot_n < (int)len ? mot_n : (int)len;
    for (int i = n - 1; i >= 0; i--) {
        uint32_t p = b + 0xC0 * (uint32_t)i;
        const float *a = mot_acc[mot_n - 1 - i], *na = mot_nacc[mot_n - 1 - i];
        float av = vlen(a), nv = vlen(na);
        float pa = i + 1 < n ? vlen(mot_acc[mot_n - 2 - i]) : pav, pn = i + 1 < n ? vlen(mot_nacc[mot_n - 2 - i]) : pnav;
        if (i) {
            memcpy(gptr(p), gptr(b), 0xC0);
            wr32(p + 0x04, 0);
            wr32(p + 0x08, 0);
        }
        for (int k = 0; k < 3; k++) wrf(p + 0x0C + 4 * k, a[k]), wrf(p + 0x78 + 4 * k, na[k]);
        wrf(p + 0x18, av);
        wrf(p + 0x1C, av - pa);
        wrf(p + 0x84, nv);
        wrf(p + 0x88, nv - pn);
    }
    return n;
}

// KPADRead(chan, KPADStatus *buf, u32 len): one newest sample, 0xC0 bytes as wiicont.cpp copies it.
HLE(80373bc8)
{
    HLE_ENTER(80373bc8);
    input_init();
    uint32_t chan = ctx->r[3], b = ctx->r[4];
    if (mp_records) { ctx->r[3] = b && ctx->r[5] ? (uint32_t)mp_kpad_read(chan, b) : 0; return; }
    if (chan != 0 || !b || !ctx->r[5]) { ctx->r[3] = 0; return; }
    input_wii_state w;
    input_make_state(&w);
    float pav0 = prev_av, pnav0 = prev_nav;
    memset(gptr(b), 0, 0xC0);
    wr32(b + 0x00, w.hold);
    wr32(b + 0x04, w.hold & ~prev_hold);
    wr32(b + 0x08, prev_hold & ~w.hold);
    if (w.hold != prev_hold) printf("input: retrace %u poll %u hold %04x\n", vi_retrace_count, polls, w.hold);
    prev_hold = w.hold;
    float av = sqrtf(w.acc[0] * w.acc[0] + w.acc[1] * w.acc[1] + w.acc[2] * w.acc[2]);
    for (int i = 0; i < 3; i++) wrf(b + 0x0C + 4 * i, w.acc[i]);
    wrf(b + 0x18, av);
    wrf(b + 0x1C, av - prev_av);
    prev_av = av;
    float vx = w.pos[0] - prev_pos[0], vy = w.pos[1] - prev_pos[1];
    wrf(b + 0x20, w.pos[0]); wrf(b + 0x24, w.pos[1]);
    wrf(b + 0x28, vx); wrf(b + 0x2C, vy);
    wrf(b + 0x30, sqrtf(vx * vx + vy * vy));
    prev_pos[0] = w.pos[0]; prev_pos[1] = w.pos[1];
    wrf(b + 0x34, 1.0f);   // horizon: remote held level
    wrf(b + 0x48, 2.0f);   // dist: 2 m from the sensor bar
    wrf(b + 0x54, 1.0f);   // acc_vertical
    wr8(b + 0x5C, 1);      // dev_type: Nunchuk
    wr8(b + 0x5D, 0);      // wpad_err: none
    wr8(b + 0x5E, 2);      // dpd_valid_fg: two IR points
    wr8(b + 0x5F, 5);      // data_format: Nunchuk + acc + DPD
    wrf(b + 0x70, w.stick[0]); wrf(b + 0x74, w.stick[1]);
    float nav = sqrtf(w.nacc[0] * w.nacc[0] + w.nacc[1] * w.nacc[1] + w.nacc[2] * w.nacc[2]);
    for (int i = 0; i < 3; i++) wrf(b + 0x78 + 4 * i, w.nacc[i]);
    wrf(b + 0x84, nav);
    wrf(b + 0x88, nav - prev_nav);
    prev_nav = nav;
    if (wm_dpd >= 0) wr8(b + 0x5E, (uint8_t)wm_dpd);
    ctx->r[3] = mot_n > 1 ? (uint32_t)kpad_samples(b, ctx->r[5], pav0, pnav0) : 1;
}

static void to_pad(mp_pad *p, const input_wii_state *w)
{
    p->hold = w->hold;
    memcpy(p->acc, w->acc, sizeof p->acc);
    memcpy(p->nacc, w->nacc, sizeof p->nacc);
    memcpy(p->pos, w->pos, sizeof p->pos);
    memcpy(p->stick, w->stick, sizeof p->stick);
}

// Record path: the local players become the channels of the record for a later tick.
static void mp_source(mp_input_rec *r, uint32_t mask)
{
    static float env_sens = -1;
    input_wii_state w;
    input_make_state(&w);
    to_pad(&r->ch[0], &w);
    r->ch[0].flags = MP_CH_PRESENT | (active_dev != INPUT_DEV_KM ? MP_CH_GAMEPAD : 0);
    if (env_sens < 0) { const char *s = getenv("GBWII_SENS"); env_sens = s && *s ? (float)atof(s) : 0; }
    float x, y, k = env_sens > 0 ? env_sens : settings.camera_sens > 0 ? settings.camera_sens : 1.0f;
    cam_counts(&x, &y);
    r->cam[0] = x * k;
    r->cam[1] = y * k;
    r->cam_sens = k;
    r->cam_flags = settings.invert_y ? MP_CAM_INVERT : 0;
    for (int p = 1; coop_on && p < coop_n; p++) {
        static int was[4] = { -1, -1, -1, -1 };
        if (!(mask & 1u << p)) continue;
        int on = input_make_state_pn(p, &w);
        if (on != was[p]) printf("input: P%d device %s (retrace %u)\n", p + 1, on ? "connected" : "missing", vi_retrace_count);
        was[p] = on;
        to_pad(&r->ch[p], &w);
        r->ch[p].flags = (on ? MP_CH_PRESENT : 0) | (settings.coop_dev[p] != COOP_DEV_KM ? MP_CH_GAMEPAD : 0);
    }
}

// WPADProbe(chan, u32 *type): Remote + Nunchuk (type 1) on channel 0, nothing (0xFD) elsewhere.
HLE(80397268)
{
    HLE_ENTER(80397268);
    uint32_t chan = ctx->r[3], tp = ctx->r[4];
    int on = mp_records ? mp_wpad_present(chan) : chan == 0;
    if (tp) wr32(tp, on ? 1 : 0xFD);
    ctx->r[3] = on ? 0 : (uint32_t)-1;
}

// WPADGetInfoAsync(chan, WPADInfo *info, cb): wiicont.cpp counts a remote usable only after cb(chan, 0).
HLE(803975b0)
{
    HLE_ENTER(803975b0);
    uint32_t chan = ctx->r[3], info = ctx->r[4], cb = ctx->r[5];
    if (mp_records ? !mp_wpad_present(chan) : chan != 0) { ctx->r[3] = (uint32_t)-1; return; }
    if (info) {
        memset(gptr(info), 0, 0x18);
        wr32(info + 0x00, 1);  // dpd
        wr32(info + 0x08, 1);  // attach
        wr8(info + 0x14, 4);   // battery level
        wr8(info + 0x15, 1);   // led
    }
    rt_once(0x803975b0u, "WPADGetInfoAsync: battery 4, callback queued");
    if (cb) irq_post(cb, chan, 0);
    ctx->r[3] = 0;
}

HLE(80374428)
{
    HLE_ENTER(80374428);
    rt_once(0x80374428u, "KPADInit");
    input_init();
}

NOP(80370f98, "KPAD config 80370f98")
NOP(8037119c, "KPAD config 8037119c")
NOP(80374878, "KPAD config 80374878")
NOP(80374b84, "KPADDisableDPD")
NOP(80374ba0, "KPADEnableDPD")
NOP(80395f00, "WPADRegisterAllocator")
NOP(80395e84, "WPAD start-up (WUDInit, WPADInit)")
NOP(803971a8, "WPADDisconnect")

// WPADControlMotor(chan, cmd): cmd 1 starts the remote motor, 0 stops it. Goes to the host pad.
HLE(803977d0)
{
    HLE_ENTER(803977d0);
    uint32_t chan = ctx->r[3];
    if (coop_on && chan < (uint32_t)coop_n) coop_rumble((int)chan, ctx->r[4] == 1);
    else if (chan == 0) rumble(ctx->r[4] == 1);
}
STUB(80395f04, "WPADGetStatus", 3)
STUB(8039737c, "WPADSetConnectCallback", 0)
STUB(803893fc, "PADInit", 1)
STUB(803891e8, "PADReset", 1)
STUB(803892f0, "PADRecalibrate", 1)
NOP(80389a14, "PADControlMotor")

// PADRead(PADStatus[4]): no GameCube pad. Err byte at +10 = PAD_ERR_NO_CONTROLLER.
HLE(80389558)
{
    HLE_ENTER(80389558);
    for (int i = 0; i < 4; i++) {
        memset(gptr(ctx->r[3] + 12 * i), 0, 12);
        wr8(ctx->r[3] + 12 * i + 10, 0xFF);
    }
    ctx->r[3] = 0;
}

// ---- debug: the game's eControl -> Wii button table ----

static const char *const vbutton_names[0x38] = {
    "A", "B", "1", "2", "+", "-", "Home", "Z", "C", "DLEFT", "DRIGHT", "DUP", "DDOWN", "accX", "accY", "accZ",
    "cc L", "cc R", "cc <", "cc >", "cc ^", "cc v", "cc a", "cc b", "cc x", "cc y", "cc ZL", "cc ZR",
    "A'", "1'", "2'", "B'", 0, 0, 0, 0, 0, 0, 0, 0,
    "WiiUD", "WiiLR", "WiiShake", "WiiNUP", "WiiNShake", "WiiNBowl", "WiiN", "WiiWiimote", "WiiRevive",
    "AnalogUp", "AnalogRight", "AnalogDown", "AnalogLeft", "Analog", "AnalogPushed", "Arrow",
};

void input_dump_controls(void)
{
    uint32_t game = rd32(GAME_PTR);
    printf("input: control table, game %08x\n", game);
    if (game < 0x80000000u) return;
    for (int i = 0; i < CTRL_COUNT; i++) {
        uint32_t r = CTRL_TABLE + 0x18 * i, id = rd32(r), name = rd32(r + 4);
        uint32_t rec = game + CTRL_BINDS + 0x14 * id;
        uint32_t w0 = rd32(rec);
        const char *bn = w0 < 0x38 && vbutton_names[w0] ? vbutton_names[w0] : "?";
        printf("input:  %2u %-30s %s %08x %08x %08x %08x %08x  %s\n", id, (const char *)gptr(name), rd32(r + 0x10) ? "axis" : "btn ",
               w0, rd32(rec + 4), rd32(rec + 8), rd32(rec + 12), rd32(rec + 16), rd32(r + 0x10) ? "" : bn);
    }
}
