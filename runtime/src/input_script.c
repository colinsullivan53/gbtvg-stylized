// input_script.c: scripted input backend for offline runs ("at N press KEY for M", N in VI retraces)
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "input.h"

enum { E_PRESS, E_RELEASE, E_MOUSE, E_MOVE, E_DUMP, E_UI, E_AXIS, E_PAD };
typedef struct { uint32_t at, len; int op, key, x, y, pad; float v; char str[32]; } ev_t;

static ev_t *evs;
static int nev, next_ev;
static uint32_t key_end[IK_COUNT];
static uint8_t key_seen[IK_COUNT];
static int abs_x = 320, abs_y = 240, have_abs;
static int pad_on, pad_type;
static float axis[PAD_AXES];
static uint32_t axis_end[PAD_AXES];
static const char *const axis_names[PAD_AXES] = {"LX", "LY", "RX", "RY", "LT", "RT"};
// Gamepads 2..4 for local co-op tests: "at N pad3 press PAD_A for 4" takes any pad or key line.
static struct { int on, type; uint32_t key_end[IK_COUNT]; uint8_t seen[IK_COUNT]; float axis[PAD_AXES]; uint32_t axis_end[PAD_AXES]; } xp[4];
static uint32_t last_frame;

static int by_time(const void *a, const void *b)
{
    const ev_t *x = a, *y = b;
    return x->at < y->at ? -1 : x->at > y->at;
}

int input_script_load(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "input: cannot open script %s\n", path); return 0; }
    char line[256], op[32], arg[64];
    int no = 0, cap = 0;
    while (fgets(line, sizeof line, f)) {
        no++;
        char *h = strchr(line, '#');
        if (h) *h = 0;
        unsigned at, len = 4;
        int x = 0, y = 0, pad = 0, skip = 0;
        if (sscanf(line, " at %u pad%1d %n", &at, &pad, &skip) == 2 && skip && pad >= 2 && pad <= 4) {
            // drop the padK word, the rest is an ordinary line
            char *w = strstr(line, "pad");
            memmove(w, w + 4, strlen(w + 4) + 1);
        } else pad = 0;
        if (sscanf(line, " at %u %31s", &at, op) != 2) {
            if (strspn(line, " \t\r\n") != strlen(line)) fprintf(stderr, "input: %s:%d: bad line\n", path, no);
            continue;
        }
        ev_t e = { at, 0, -1, 0, 0, 0, pad ? pad - 1 : 0, 0, "" };
        if (!strcmp(op, "press") && sscanf(line, " at %*u %*s %63s for %u", arg, &len) >= 1) e.op = E_PRESS, e.key = input_key_from_name(arg), e.len = len;
        else if (!strcmp(op, "release") && sscanf(line, " at %*u %*s %63s", arg) == 1) e.op = E_RELEASE, e.key = input_key_from_name(arg);
        else if (!strcmp(op, "mouse") && sscanf(line, " at %*u %*s %d %d", &x, &y) == 2) e.op = E_MOUSE, e.x = x, e.y = y;
        else if (!strcmp(op, "move") && sscanf(line, " at %*u %*s %d %d", &x, &y) == 2) e.op = E_MOVE, e.x = x, e.y = y;
        else if (!strcmp(op, "dump")) e.op = E_DUMP;
        else if (!strcmp(op, "axis")) {
            // axis LX|LY|RX|RY|LT|RT VALUE [for M]: held until M runs out (0 = until changed)
            float v = 0;
            len = 0;
            if (sscanf(line, " at %*u %*s %63s %f for %u", arg, &v, &len) >= 2)
                for (int i = 0; i < PAD_AXES; i++)
                    if (!strcasecmp(arg, axis_names[i])) e.op = E_AXIS, e.key = i, e.v = v, e.len = len;
        } else if (!strcmp(op, "pad")) {
            // pad connect [xbox|ps|other] | pad disconnect
            char w[32] = "", t[32] = "xbox";
            sscanf(line, " at %*u %*s %31s %31s", w, t);
            int ty = !strcasecmp(t, "ps") ? INPUT_DEV_PAD_PS : !strcasecmp(t, "other") ? INPUT_DEV_PAD_OTHER : INPUT_DEV_PAD_XBOX;
            if (!strcmp(w, "connect")) e.op = E_PAD, e.key = ty;
            else if (!strcmp(w, "disconnect")) e.op = E_PAD, e.key = 0;
        } else if (!strcmp(op, "profile")) {
            // profile save NAME | switch NAME | load | reset
            char w[32] = "";
            arg[0] = 0;
            sscanf(line, " at %*u %*s %31s %63s", w, arg);
            int c = !strcmp(w, "save") ? UI_CMD_PROFILE_SAVE : !strcmp(w, "switch") ? UI_CMD_PROFILE_SWITCH
                  : !strcmp(w, "load") ? UI_CMD_PROFILE_LOAD : !strcmp(w, "reset") ? UI_CMD_PROFILE_RESET : 0;
            if (c) e.op = E_UI, e.key = c, snprintf(e.str, sizeof e.str, "%s", arg);
        } else if (!strcmp(op, "pin") || !strcmp(op, "camlog")) {
            // pin on|off: pointer pinned for the PC camera. camlog on|off: print input_camera_delta each poll
            char w[32] = "";
            sscanf(line, " at %*u %*s %31s", w);
            e.op = E_UI, e.key = op[0] == 'p' ? UI_CMD_PIN : UI_CMD_CAMLOG, e.x = !strcmp(w, "on");
        }
        else if (!strcmp(op, "ui")) {
            // ui open | close | tab N | capture TARGET SLOT
            char w[32] = "";
            int a = 0, s = 1;
            sscanf(line, " at %*u %*s %31s %63s %d", w, arg, &s);
            if (!strcmp(w, "open")) e.op = E_UI, e.key = UI_CMD_OPEN;
            else if (!strcmp(w, "close")) e.op = E_UI, e.key = UI_CMD_CLOSE;
            else if (!strcmp(w, "tab")) e.op = E_UI, e.key = UI_CMD_TAB, e.x = atoi(arg);
            else if (!strcmp(w, "capture")) {
                for (a = 0; a < input_action_count() && strcasecmp(input_action_get(a)->target, arg); a++) {}
                if (a < input_action_count()) e.op = E_UI, e.key = UI_CMD_CAPTURE, e.x = a, e.y = s - 1;
            }
        }
        if (e.op < 0 || ((e.op == E_PRESS || e.op == E_RELEASE) && !e.key)) {
            fprintf(stderr, "input: %s:%d: bad line\n", path, no);
            continue;
        }
        if (nev == cap) evs = realloc(evs, (cap = cap ? cap * 2 : 64) * sizeof *evs);
        evs[nev++] = e;
    }
    fclose(f);
    qsort(evs, nev, sizeof *evs, by_time);
    printf("input: script %s, %d events\n", path, nev);
    return 1;
}

static void xpad_event(const ev_t *e, uint32_t frame)
{
    __typeof__(xp[0]) *x = &xp[e->pad];
    if (e->op == E_PRESS) x->key_end[e->key] = e->at + e->len, x->seen[e->key] = 0;
    else if (e->op == E_RELEASE) x->key_end[e->key] = 0, x->seen[e->key] = 1;
    else if (e->op == E_AXIS) x->axis[e->key] = e->v, x->axis_end[e->key] = e->len ? e->at + e->len : 0;
    else if (e->op == E_PAD) { x->on = e->key != 0; if (x->on) x->type = e->key; }
    printf("input: script retrace %u: pad%d event %d\n", frame, e->pad + 1, e->op);
}

// Scripted gamepad slot i (1..3): 0 when the script drives it, -1 when not.
int input_script_pad(int i, input_host_state *s)
{
    if (i < 1 || i > 3) return -1;
    __typeof__(xp[0]) *x = &xp[i];
    s->pad_connected = x->on;
    s->pad_type = x->type;
    for (int k = IK_PAD_FIRST; k < IK_COUNT; k++) {
        s->key[k] = x->on && x->key_end[k] && (last_frame < x->key_end[k] || !x->seen[k]);
        if (s->key[k]) x->seen[k] = 1;
    }
    for (int a = 0; a < PAD_AXES; a++) {
        if (x->axis_end[a] && last_frame >= x->axis_end[a]) x->axis[a] = 0, x->axis_end[a] = 0;
        s->pad_axis[a] = x->on ? x->axis[a] : 0;
    }
    return 0;
}

static void poll(input_host_state *s, uint32_t frame)
{
    last_frame = frame;
    for (; next_ev < nev && evs[next_ev].at <= frame; next_ev++) {
        ev_t *e = &evs[next_ev];
        if (e->pad) { xpad_event(e, frame); continue; }
        // one ui command per poll: a second one waits for the next poll
        if (e->op == E_UI && s->ui_cmd) break;
        switch (e->op) {
        case E_PRESS:
            key_end[e->key] = e->at + e->len;
            key_seen[e->key] = 0;
            printf("input: script retrace %u: press %s for %u\n", frame, input_key_name(e->key), e->len);
            break;
        case E_RELEASE: key_end[e->key] = 0; key_seen[e->key] = 1; break;
        case E_MOUSE: abs_x = e->x; abs_y = e->y; have_abs = 1; break;
        case E_MOVE: s->mouse_dx += e->x; s->mouse_dy += e->y; break;
        case E_DUMP: s->dump = 1; break;
        case E_UI:
            s->ui_cmd = e->key; s->ui_arg = e->x; s->ui_arg2 = e->y;
            snprintf(s->ui_str, sizeof s->ui_str, "%s", e->str);
            printf("input: script retrace %u: ui command %d %d %d %s\n", frame, e->key, e->x, e->y, e->str);
            break;
        case E_AXIS:
            axis[e->key] = e->v;
            axis_end[e->key] = e->len ? e->at + e->len : 0;
            printf("input: script retrace %u: axis %s %.2f\n", frame, axis_names[e->key], (double)e->v);
            break;
        case E_PAD:
            pad_on = e->key != 0;
            if (pad_on) pad_type = e->key;
            printf("input: script retrace %u: pad %s\n", frame, pad_on ? "connected" : "disconnected");
            break;
        }
    }
    // a press stays down until at least one poll has seen it
    for (int k = 1; k < IK_COUNT; k++) {
        s->key[k] = key_end[k] && (frame < key_end[k] || !key_seen[k]);
        if (s->key[k]) key_seen[k] = 1;
    }
    s->mouse_x = abs_x;
    s->mouse_y = abs_y;
    s->mouse_abs = have_abs;
    s->win_w = 640;
    s->win_h = 480;
    for (int i = 0; i < PAD_AXES; i++)
        if (axis_end[i] && frame >= axis_end[i]) axis[i] = 0, axis_end[i] = 0;
    s->pad_connected = pad_on;
    s->pad_type = pad_type;
    memcpy(s->pad_axis, axis, sizeof axis);
}

const input_backend input_script_backend = { "script", poll };
