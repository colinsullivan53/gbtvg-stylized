// input_sdl.c: SDL3 gamepads and rumble for the host input state; SDL runs on its own thread
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <string.h>
#include "input_host.h"
#include "input_wiimote.h"
#include "settings.h"

#ifdef GBWII_SDL3
#include <pthread.h>
#include <SDL3/SDL.h>
#define SDL_MAIN_HANDLED   // main() is ours; this only declares SDL_SetMainReady
#include <SDL3/SDL_main.h>

#define MAX_PADS 4

// SDL is only touched on its own thread; poll() copies the snapshot under the lock.
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static struct { int connected, type; uint8_t btn[IK_PAD_BUTTONS]; float axis[PAD_AXES]; } snap, slot[MAX_PADS];
static char slot_name[MAX_PADS][64];
static volatile int rumble_want, rumble_slot[MAX_PADS], sdl_up;

// ---- Wii Remote over SDL's hidapi (WIIMOTE_DIRECT); the protocol is in input_wiimote.c ----

static SDL_hid_device *wmh;
static wm_dev wmd;
static double wm_retry;

static void wm_close(const char *why)
{
    printf("input: Wii Remote closed: %s\n", why);
    SDL_hid_close(wmh);
    wmh = 0;
    inwm_set_remote(&wmd, 0);
}

// The first remote that takes a write. A DolphinBar shows 4 remotes; its empty slots fail every write.
static void wm_open(void)
{
    static const unsigned short pids[2] = { WM_PID, WM_PID_TR };
    for (int p = 0; p < 2 && !wmh; p++) {
        SDL_hid_device_info *list = SDL_hid_enumerate(WM_VID, pids[p]);
        for (SDL_hid_device_info *i = list; i && !wmh; i = i->next) {
            SDL_hid_device *h = SDL_hid_open_path(i->path);
            static const uint8_t status[2] = { 0x15, 0x00 };
            if (!h) continue;
            if (SDL_hid_write(h, status, sizeof status) < 0) { SDL_hid_close(h); continue; }
            SDL_hid_set_nonblocking(h, 1);
            wmh = h;
            wm_dev_init(&wmd, settings.wiimote_ir != 0);
            printf("input: Wii Remote %04x:%04x open, IR %s\n", i->vendor_id, i->product_id, settings.wiimote_ir ? "on" : "off");
        }
        SDL_hid_free_enumeration(list);
    }
}

static void wm_poll(double now)
{
    if (settings.wiimote != WIIMOTE_DIRECT) return;
    if (!wmh) {
        if (now < wm_retry) return;
        wm_retry = now + 2.0;
        wm_open();
        if (!wmh) return;
    }
    if (wmd.ir_on != (settings.wiimote_ir != 0)) wm_dev_init(&wmd, settings.wiimote_ir != 0);
    wm_dev_set_rumble(&wmd, rumble_want > 0);
    uint8_t b[WM_REPORT + 2];
    int n, data = 0;
    while ((n = SDL_hid_read_timeout(wmh, b, sizeof b, 0)) > 0)
        if (wm_dev_input(&wmd, b, n)) {
            inwm_push(INWM_SRC_REMOTE, wmd.acc, wmd.nacc);
            data = 1;
        }
    if (n < 0) { wm_close("read failed"); return; }
    if (data) inwm_set_remote(&wmd, 1);
    uint8_t o[WM_REPORT];
    for (int len; (len = wm_dev_output(&wmd, o, now)) > 0;)
        if (SDL_hid_write(wmh, o, (size_t)len) < 0) { wm_close("write failed"); return; }
}

// ---- gyro pad motion: accelerometer samples to KPAD, gyro to the aim ----

static int sens_on[MAX_PADS][2];
static Uint64 gyro_ts[MAX_PADS];

static void pad_sensors(SDL_Gamepad **pads)
{
    int any = 0;
    for (int i = 0; i < MAX_PADS; i++) {
        if (!pads[i]) { sens_on[i][0] = sens_on[i][1] = 0; continue; }
        int want[2] = { inwm_cfg.motion, inwm_cfg.gyro_aim };
        static const SDL_SensorType t[2] = { SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO };
        for (int s = 0; s < 2; s++) {
            if (want[s] == sens_on[i][s] || !SDL_GamepadHasSensor(pads[i], t[s])) continue;
            SDL_SetGamepadSensorEnabled(pads[i], t[s], want[s]);
            sens_on[i][s] = want[s];
            gyro_ts[i] = 0;
            printf("input: gamepad %d %s %s\n", i, s ? "gyro" : "accelerometer", want[s] ? "on" : "off");
        }
        any |= sens_on[i][0];
    }
    inwm_pad_motion(any);
}

// Only the pad in use moves the remote.
static void pad_sensor_event(SDL_Gamepad **pads, int last, const SDL_GamepadSensorEvent *e)
{
    if (last < 0 || !pads[last] || SDL_GetGamepadID(pads[last]) != e->which) return;
    if (e->sensor == SDL_SENSOR_ACCEL && sens_on[last][0]) {
        float k[3];
        inwm_sdl_to_kpad(e->data, k);
        inwm_push(INWM_SRC_PAD, k, k);
    } else if (e->sensor == SDL_SENSOR_GYRO && sens_on[last][1]) {
        float dt = gyro_ts[last] && e->sensor_timestamp > gyro_ts[last] ? (float)((e->sensor_timestamp - gyro_ts[last]) * 1e-9) : 0;
        gyro_ts[last] = e->sensor_timestamp;
        if (dt > 0.05f) dt = 0.05f;
        // SDL: +y turns left, +x lifts the front
        inwm_gyro_add(-e->data[1] * dt * 57.29578f, e->data[0] * dt * 57.29578f);
    }
}

static int dev_type(SDL_GamepadType t)
{
    switch (t) {
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE: return INPUT_DEV_PAD_XBOX;
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5: return INPUT_DEV_PAD_PS;
    default: return INPUT_DEV_PAD_OTHER;
    }
}

static void *sdl_thread(void *arg)
{
    (void)arg;
    // our window is not an SDL window: SDL would count the game as in the background
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    // direct mode owns the remote; SDL mode uses SDL's own Wii driver (Bluetooth only, not the DolphinBar)
    if (settings.wiimote == WIIMOTE_DIRECT) SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_WII, "0");
    if (settings.wiimote == WIIMOTE_SDL) SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_WII, "1");
    SDL_SetMainReady();
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "input: SDL_Init failed: %s; no gamepad\n", SDL_GetError());
        return 0;
    }
    printf("input: SDL %d.%d.%d gamepads\n", SDL_VERSIONNUM_MAJOR(SDL_GetVersion()), SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
           SDL_VERSIONNUM_MICRO(SDL_GetVersion()));
    SDL_Gamepad *pads[MAX_PADS] = { 0 };
    int last = -1, rumble_set = 0, slot_set[MAX_PADS] = { 0 };
    Uint64 rumble_t = 0, slot_t[MAX_PADS] = { 0 };
    sdl_up = 1;
    for (;;) {
        SDL_Event e;
        int got = SDL_WaitEventTimeout(&e, 4);
        while (got) {
            if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
                for (int i = 0; i < MAX_PADS; i++)
                    if (!pads[i]) {
                        pads[i] = SDL_OpenGamepad(e.gdevice.which);
                        if (pads[i]) printf("input: gamepad %d \"%s\" connected, type %d\n", i, SDL_GetGamepadName(pads[i]),
                                            dev_type(SDL_GetGamepadType(pads[i])));
                        if (pads[i]) last = i;
                        break;
                    }
            } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) {
                for (int i = 0; i < MAX_PADS; i++)
                    if (pads[i] && SDL_GetGamepadID(pads[i]) == e.gdevice.which) {
                        printf("input: gamepad %d disconnected\n", i);
                        SDL_CloseGamepad(pads[i]);
                        pads[i] = 0;
                        if (last == i) last = -1;
                    }
            } else if (e.type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE) {
                pad_sensor_event(pads, last, &e.gsensor);
            }
            got = SDL_PollEvent(&e);
        }
        pad_sensors(pads);
        wm_poll(SDL_GetTicks() / 1000.0);
        uint8_t btn[IK_PAD_BUTTONS] = { 0 };
        float axis[PAD_AXES] = { 0 };
        int n = 0;
        pthread_mutex_lock(&mx);
        memset(slot, 0, sizeof slot);
        for (int i = 0; i < MAX_PADS; i++) {
            slot_name[i][0] = 0;
            if (!pads[i]) continue;
            slot[i].connected = 1;
            slot[i].type = dev_type(SDL_GetGamepadType(pads[i]));
            snprintf(slot_name[i], sizeof slot_name[i], "%s", SDL_GetGamepadName(pads[i]) ? SDL_GetGamepadName(pads[i]) : "Gamepad");
            for (int b = 0; b < IK_PAD_BUTTONS; b++) slot[i].btn[b] = SDL_GetGamepadButton(pads[i], (SDL_GamepadButton)b) != 0;
            for (int a = 0; a < PAD_AXES; a++) {
                float v = SDL_GetGamepadAxis(pads[i], (SDL_GamepadAxis)a) / 32767.0f;
                slot[i].axis[a] = v < -1 ? -1 : v;
            }
        }
        pthread_mutex_unlock(&mx);
        for (int i = 0; i < MAX_PADS; i++) {
            if (!pads[i]) continue;
            n++;
            int act = 0;
            for (int b = 0; b < IK_PAD_BUTTONS; b++)
                if (SDL_GetGamepadButton(pads[i], (SDL_GamepadButton)b)) btn[b] = 1, act = 1;
            // the stick or trigger with the larger throw wins when two pads are in use
            for (int a = 0; a < PAD_AXES; a++) {
                float v = SDL_GetGamepadAxis(pads[i], (SDL_GamepadAxis)a) / 32767.0f;
                if (v < -1) v = -1;
                if ((v < 0 ? -v : v) > (axis[a] < 0 ? -axis[a] : axis[a])) axis[a] = v;
                if ((v < 0 ? -v : v) > 0.5f) act = 1;
            }
            if (act) last = i;
        }
        if (last < 0)
            for (int i = 0; i < MAX_PADS && last < 0; i++)
                if (pads[i]) last = i;
        pthread_mutex_lock(&mx);
        snap.connected = n > 0;
        snap.type = last >= 0 ? dev_type(SDL_GetGamepadType(pads[last])) : 0;
        memcpy(snap.btn, btn, sizeof btn);
        memcpy(snap.axis, axis, sizeof axis);
        pthread_mutex_unlock(&mx);
        // the motor runs for 600 ms per call, so it is renewed while the game holds it on
        int want = rumble_want;
        Uint64 now = SDL_GetTicks();
        if (want != rumble_set || (want && now - rumble_t > 400)) {
            Uint16 lo = (Uint16)(want * 655), hi = (Uint16)(want * 400);
            for (int i = 0; i < MAX_PADS; i++)
                if (pads[i]) SDL_RumbleGamepad(pads[i], want ? lo : 0, want ? hi : 0, want ? 600 : 0);
            rumble_set = want;
            rumble_t = now;
        }
        // local co-op: each player's pad rumbles on its own
        for (int i = 0; i < MAX_PADS; i++) {
            int w = rumble_slot[i];
            if (!pads[i] || (w == slot_set[i] && (!w || now - slot_t[i] <= 400))) continue;
            SDL_RumbleGamepad(pads[i], w ? (Uint16)(w * 655) : 0, w ? (Uint16)(w * 400) : 0, w ? 600 : 0);
            slot_set[i] = w;
            slot_t[i] = now;
        }
    }
    return 0;
}

void input_sdl_start(void)
{
    pthread_t t;
    if (pthread_create(&t, 0, sdl_thread, 0)) fprintf(stderr, "input: no SDL thread\n");
    else pthread_detach(t);
}

void input_sdl_poll(input_host_state *s)
{
    pthread_mutex_lock(&mx);
    s->pad_connected = snap.connected;
    s->pad_type = snap.type;
    memcpy(&s->key[IK_PAD_FIRST], snap.btn, sizeof snap.btn);
    memcpy(s->pad_axis, snap.axis, sizeof snap.axis);
    pthread_mutex_unlock(&mx);
}

void input_sdl_rumble(int strength) { rumble_want = strength < 0 ? 0 : strength > 100 ? 100 : strength; }

int input_sdl_pad(int i, input_host_state *s)
{
    if (!sdl_up) return -1;
    pthread_mutex_lock(&mx);
    int ok = i >= 0 && i < MAX_PADS && slot[i].connected;
    s->pad_connected = ok;
    s->pad_type = ok ? slot[i].type : 0;
    if (ok) {
        memcpy(&s->key[IK_PAD_FIRST], slot[i].btn, sizeof slot[i].btn);
        memcpy(s->pad_axis, slot[i].axis, sizeof slot[i].axis);
    } else {
        memset(&s->key[IK_PAD_FIRST], 0, IK_PAD_BUTTONS);
        memset(s->pad_axis, 0, sizeof s->pad_axis);
    }
    pthread_mutex_unlock(&mx);
    return 0;
}

int input_sdl_pad_name(int i, char *out, int n)
{
    if (!sdl_up || i < 0 || i >= MAX_PADS) return 0;
    pthread_mutex_lock(&mx);
    int ok = slot[i].connected;
    if (ok) snprintf(out, (size_t)n, "%s", slot_name[i]);
    pthread_mutex_unlock(&mx);
    return ok;
}

void input_sdl_rumble_pad(int i, int strength) { if (i >= 0 && i < MAX_PADS) rumble_slot[i] = strength < 0 ? 0 : strength > 100 ? 100 : strength; }

#else
int input_sdl_pad(int i, input_host_state *s) { (void)i; (void)s; return -1; }
int input_sdl_pad_name(int i, char *out, int n) { (void)i; (void)out; (void)n; return 0; }
void input_sdl_rumble_pad(int i, int strength) { (void)i; (void)strength; }
void input_sdl_start(void) {}
void input_sdl_poll(input_host_state *s) { (void)s; }
void input_sdl_rumble(int strength) { (void)strength; }
#endif
