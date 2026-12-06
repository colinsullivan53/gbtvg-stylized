// game_prompts.c: button prompts for keyboard, Xbox, PlayStation or Wii: tag hooks, slot layout, atlases, text
// SPDX-License-Identifier: GPL-3.0-or-later
// The orig_ copies must count entries like the lifted bodies, or the interrupt timing shifts.
#define PPC_POLL 1
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "rt.h"
#include "funcs.h"
#include "input.h"
#include "input_wiimote.h"
#include "settings.h"
#include "ui_disc.h"
#include "gfx_int.h"
#include "game_prompts.h"
#include "game_prompts_text.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "../third_party/stb/stb_image.h"
#pragma GCC diagnostic pop

#define LR_TAG_CONTROL 0x8011D660u  // parseTag after the control lookup (vtable +0x100)
#define LR_TAG_GLYPH 0x8011D6DCu    // parseTag after the glyph name lookup (vtable +0x108)
#define LR_DB_RECORD 0x8013D734u    // CBaseDatabase::load, first line of a record
#define DB_PATH 0x220               // that frame's "world\<lang>\<file>.txt"
#define SLOT_TAG 0x40               // H1 and H2 return SLOT_TAG + slot; H3 knows it

static void orig_8019f9f8(ppc_ctx *ctx, uint8_t *mem);
static void orig_8019fb04(ppc_ctx *ctx, uint8_t *mem);
static void orig_8011dc04(ppc_ctx *ctx, uint8_t *mem);
static void orig_8014574c(ppc_ctx *ctx, uint8_t *mem);

// ---- slots ----

enum { K_BUTTON, K_AIM, K_MOVE, K_FIXED };
typedef struct {
    const char *name;
    int kind;
    const char *target[2];  // bind targets, the first wins
    const char *km, *pad;   // preferred key and pad code when the target has several
    int8_t wii;             // disc glyph of the Wii set, -1 for none
    uint8_t pulse, shake, anim;
    int8_t dir;             // K_MOVE: -1 all, 0 up, 1 right, 2 down, 3 left
} slot_def;

enum { S_MOVE = 24, S_MOVE_UP = 32, NSLOT = 38 };
static const slot_def slots[NSLOT] = {
    {"ok", K_BUTTON, {"A"}, "ENTER", "PAD_A", 0, 1, 0, 0, 0},
    {"cancel", K_BUTTON, {"B"}, "BACKSPACE", "PAD_B", 31, 1, 0, 0, 0},
    {"interact", K_BUTTON, {"A"}, "E", "PAD_A", 0, 1, 0, 0, 0},
    {"heal", K_BUTTON, {"A"}, "E", "PAD_A", 0, 1, 0, 0, 0},
    {"pickup_trap", K_BUTTON, {"A"}, "E", "PAD_A", 0, 1, 0, 0, 0},
    {"scan", K_BUTTON, {"A"}, "MOUSE_RIGHT", "PAD_LT", 0, 1, 0, 0, 0},
    {"fire", K_BUTTON, {"B"}, "MOUSE_LEFT", "PAD_RT", 1, 1, 0, 0, 0},
    {"fire2", K_BUTTON, {"A"}, "MOUSE_RIGHT", "PAD_LT", 0, 1, 0, 0, 0},
    {"torpedo", K_BUTTON, {"A"}, "MOUSE_RIGHT", "PAD_LT", 0, 1, 0, 0, 0},
    {"goggles", K_BUTTON, {"B"}, "MOUSE_LEFT", "PAD_RT", 1, 1, 0, 0, 0},
    {"deploy_trap", K_BUTTON, {"Z"}, "LSHIFT", "PAD_LB", 7, 1, 0, 0, 0},
    {"trap_throw", K_BUTTON, {"TRAP_THROW"}, "F", "PAD_Y", 45, 0, 0, 0, 0},
    {"camera_lock", K_BUTTON, {"C"}, "SPACE", "PAD_LS", 8, 1, 0, 0, 0},
    {"pause", K_BUTTON, {"1"}, "ESCAPE", "PAD_START", 2, 1, 0, 0, 0},
    {"field_guide", K_BUTTON, {"2"}, "TAB", "PAD_BACK", 3, 1, 0, 0, 0},
    {"next_pane", K_BUTTON, {"PLUS"}, "N", "PAD_RS", 4, 1, 0, 0, 0},
    {"prev_pane", K_BUTTON, {"MINUS"}, "M", 0, 5, 1, 0, 0, 0},
    {"weapon_left", K_BUTTON, {"DPAD_LEFT"}, "2", "PAD_LEFT", 9, 0, 0, 0, 0},
    {"weapon_right", K_BUTTON, {"DPAD_RIGHT"}, "3", "PAD_RIGHT", 10, 0, 0, 0, 0},
    {"weapon_up", K_BUTTON, {"DPAD_UP"}, "4", "PAD_UP", 11, 0, 0, 0, 0},
    {"weapon_down", K_BUTTON, {"DPAD_DOWN"}, "1", "PAD_DOWN", 12, 0, 0, 0, 0},
    {"aim", K_AIM, {"CAMERA_LEFT"}, 0, 0, 47, 0, 0, 0, 0},
    // SLAM_STICK slams toward the mouse motion. A pad has none by default: its Nunchuk shake key slams (input.c)
    {"slam", K_BUTTON, {"SLAM_STICK", "NUNCHUK_SHAKE"}, "MOUSE_MIDDLE", 0, 47, 1, 0, 0, 0},
    // the capture stream starts on a remote shake: on keys that is the slam spike
    {"shake", K_BUTTON, {"SLAM_STICK", "NUNCHUK_SHAKE"}, "MOUSE_MIDDLE", "PAD_X", 44, 0, 1, 0, 0},
    {"move", K_MOVE, {0}, 0, 0, 53, 0, 0, 3, -1},
    {"ghost_special1", K_BUTTON, {"B"}, "MOUSE_LEFT", "PAD_RT", 1, 1, 0, 0, 0},
    {"ghost_special2", K_BUTTON, {"A"}, "MOUSE_RIGHT", "PAD_A", 0, 1, 0, 0, 0},
    {"ghost_strafe", K_BUTTON, {"Z"}, "LSHIFT", "PAD_LB", 7, 1, 0, 0, 0},
    {"wrangle", K_BUTTON, {"B"}, "MOUSE_LEFT", "PAD_RT", 1, 1, 0, 0, 0},
    {"revive", K_FIXED, {0}, 0, 0, -1, 0, 0, 0, 0},
    {"home", K_BUTTON, {"HOME"}, 0, 0, 6, 1, 0, 0, 0},
    {"trap_action", K_BUTTON, {"A"}, "MOUSE_RIGHT", "PAD_LT", 0, 1, 0, 0, 0},
    {"move_up", K_MOVE, {0}, 0, 0, 49, 0, 0, 1, 0},
    {"move_right", K_MOVE, {0}, 0, 0, 50, 0, 0, 2, 1},
    {"move_down", K_MOVE, {0}, 0, 0, 51, 0, 0, 1, 2},
    {"move_left", K_MOVE, {0}, 0, 0, 52, 0, 0, 2, 3},
    {"move_pushed", K_BUTTON, {"WALK"}, "LCTRL", 0, 54, 0, 0, 0, 0},
    {"cycle_weapon", K_BUTTON, {"WEAPON_NEXT"}, "WHEEL_UP", "PAD_RB", 11, 1, 0, 0, 0},
};

// Disc glyph rects in texels of the 256 x 256 atlas, from 0x8011DC04 (x0, y0, x1, y1).
static const uint8_t wii_rect[0x38][4] = {
    [0] = {0, 0, 30, 30}, [1] = {30, 0, 53, 32}, [2] = {60, 69, 85, 95}, [3] = {34, 69, 59, 95},
    [4] = {79, 0, 103, 24}, [5] = {53, 0, 78, 24}, [6] = {104, 0, 129, 24}, [7] = {89, 66, 128, 95},
    [8] = {1, 70, 33, 95}, [9] = {96, 32, 128, 64}, [10] = {32, 32, 64, 64}, [11] = {0, 32, 32, 64},
    [12] = {64, 32, 96, 64}, [31] = {30, 0, 53, 32}, [44] = {166, 3, 254, 126}, [45] = {59, 137, 195, 252},
    [47] = {5, 130, 46, 252}, [49] = {1, 97, 32, 128}, [50] = {32, 97, 63, 128}, [51] = {64, 97, 95, 128},
    [52] = {97, 97, 128, 128}, [53] = {129, 97, 160, 128}, [54] = {128, 1, 161, 32},
};

// Raw glyph index to slot; -1 keeps the original rect (or its "???").
static const int8_t glyph_slot[0x38] = {
    2, 6, 13, 14, 15, 16, 30, 10, 12, 17, 18, 19, 20, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 1,
    -1, -1, -1, -1, -1, -1, -1, -1, 21, 21, 22, 11, 23, 11, 24, 21,
    29, 32, 33, 34, 35, 24, 36, -1,
};

// Control tags (vtable +0x100) to slot. Tags without a row keep the control's own glyph.
static const struct { const char *tag; int slot; } tag_slots[] = {
    {"OkButtonName", 0}, {"CancelButtonName", 1}, {"InteractButtonName", 2}, {"HealActionButtonName", 3},
    {"PickupTrapButtonName", 4}, {"GBScanButtonName", 5}, {"RangedButtonName", 6}, {"GBShootButtonName", 6},
    {"Ranged2ButtonName", 7}, {"TorpedoActionButtonName", 8}, {"ToggleGogglesButtonName", 9},
    {"DeployTrapButtonName", 10}, {"CameraLockButtonName", 12}, {"GBDodgeName", 12}, {"GBStartButtonName", 13},
    {"GBFieldGuide", 14}, {"MenuNextPaneButtonName", 15}, {"MenuPrevPaneButtonName", 16},
    {"LeftActionButtonName", 17}, {"RightActionButtonName", 18}, {"UpActionButtonName", 19},
    {"DownActionButtonName", 20}, {"CameraHAxisName", 21}, {"CameraPAxisName", 21}, {"AxisAimPosX", 21},
    {"AxisAimPosY", 21}, {"SlamActionButtonName", 22}, {"MoveAxisName", 24}, {"StrafeAxisName", 24},
    {"TurnAxisName", 24}, {"GhostMPSpecial1ButtonName", 25}, {"GhostMPSpecial2ButtonName", 26},
    {"GhostStrafeButtonName", 27}, {"GBWrangleButtonName", 28}, {"HomeButtone", 30},
    {"TrapActionButtonName", 31}, {"GBCycleWeaponName", 37},
};

// Units of the 256-texel UV space. Each slot has a square and a 2:1 region with a 1-unit gap.
static void slot_region(int s, int wide, int r[4])
{
    int x = 62 * (s % 4), y = 21 * (s / 4);
    r[0] = wide ? x + 21 : x;
    r[1] = y;
    r[2] = wide ? 40 : 20;
    r[3] = 20;
}

// ---- setting ----

static const char *const set_names[PSET_COUNT] = {"km", "xbox", "ps", "wii"};

static const char *assets(void);

// GBWII_PROMPTS overrides the setting for test runs.
int prompts_mode(void)
{
    static int env = -2;
    if (env == -2) {
        static const char *const names[PROMPTS_MODES] = {"auto", "keyboard", "xbox", "ps", "wii"};
        const char *e = getenv("GBWII_PROMPTS");
        env = -1;
        for (int i = 0; e && i < PROMPTS_MODES; i++)
            if (!strcasecmp(e, names[i])) env = i;
        if (e && !strcasecmp(e, "playstation")) env = PROMPTS_PS;
    }
    // without the icon files only the Wii glyphs exist, so the text must stay original too
    if (!assets()) return PROMPTS_WII;
    if (env >= 0) return env;
    return settings.button_prompts >= 0 && settings.button_prompts < PROMPTS_MODES ? settings.button_prompts : PROMPTS_AUTO;
}

int prompts_set(void)
{
    static int last = -1;
    int m = prompts_mode(), s;
    if (m == PROMPTS_KEYBOARD) s = PSET_KM;
    else if (m == PROMPTS_XBOX) s = PSET_XBOX;
    else if (m == PROMPTS_PS) s = PSET_PS;
    else if (m == PROMPTS_WII) s = PSET_WII;
    else {
        int d = input_active_device();
        // an unknown pad gets Xbox glyphs: pad codes are named by Xbox positions
        s = d == INPUT_DEV_KM ? PSET_KM : d == INPUT_DEV_PAD_PS ? PSET_PS : PSET_XBOX;
        if (inwm_last_input()) s = PSET_WII;
    }
    if (s != last) {
        printf("prompts: icon set %s (retrace %u)\n", set_names[s], vi_retrace_count);
        last = s;
    }
    return s;
}

// ---- images ----

typedef struct { int w, h; uint8_t *px; } image;

static image wii_img;
static int wii_tried;

// The Wii set comes from the user's disc. No Nintendo art ships with the runtime.
static const image *wii_image(void)
{
    if (!wii_tried) {
        wii_tried = 1;
        static const char *const pods[2] = {"WIIART.POD", "WIIPKGART.POD"};
        for (int i = 0; i < 2 && !wii_img.px; i++) {
            size_t n = 0;
            uint8_t *t = disc_pod_read(pods[i], "art\\ui\\wii_controller.tex", &n);
            if (t) wii_img.px = disc_tex_rgba(t, n, &wii_img.w, &wii_img.h);
            free(t);
        }
        if (!wii_img.px || wii_img.w != 256 || wii_img.h != 256) {
            fprintf(stderr, "prompts: art\\ui\\wii_controller.tex not read from the disc, the Wii set stays empty\n");
            free(wii_img.px);
            wii_img.px = 0;
        }
    }
    return wii_img.px ? &wii_img : 0;
}

static char asset_dir[1024];

static int file_ok(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != 0;
}

// assets/prompts next to the exe, or one folder up for a dev build in build-*/; GBWII_ASSETS overrides.
static const char *assets(void)
{
    static int done;
    if (done) return asset_dir[0] ? asset_dir : 0;
    done = 1;
    char exe[900], p[1100];
    const char *env = getenv("GBWII_ASSETS");
    const char *cand[3] = {0};
    char c1[1024] = "", c2[1024] = "", c3[1024] = "";
    if (env && *env) snprintf(c1, sizeof c1, "%s/prompts", env), cand[0] = c1;
    if (!rt_exe_dir(exe, sizeof exe)) {
        snprintf(c2, sizeof c2, "%s/assets/prompts", exe), cand[1] = c2;
        snprintf(c3, sizeof c3, "%s/../assets/prompts", exe), cand[2] = c3;
    }
    for (int i = 0; i < 3; i++) {
        if (!cand[i]) continue;
        snprintf(p, sizeof p, "%s/common/160/revive.png", cand[i]);
        if (file_ok(p)) {
            snprintf(asset_dir, sizeof asset_dir, "%s", cand[i]);
            printf("prompts: icons from %s\n", asset_dir);
            return asset_dir;
        }
    }
    fprintf(stderr, "prompts: no assets/prompts folder found, every set shows the Wii glyphs\n");
    return 0;
}

#define NICON 192
static struct { char key[48]; image im; } icons[NICON];
static int nicons;

// One icon of the 160 px set, loaded on first use; NULL when the file is missing.
static const image *icon(const char *set, const char *name)
{
    char key[48];
    snprintf(key, sizeof key, "%s/%s", set, name);
    for (int i = 0; i < nicons; i++)
        if (!strcmp(icons[i].key, key)) return icons[i].im.px ? &icons[i].im : 0;
    if (nicons == NICON) return 0;
    image *im = &icons[nicons].im;
    snprintf(icons[nicons++].key, sizeof icons[0].key, "%s", key);
    const char *d = assets();
    if (!d) return 0;
    char p[1200];
    snprintf(p, sizeof p, "%s/%s/160/%s.png", d, set, name);
    int n;
    im->px = stbi_load(p, &im->w, &im->h, &n, 4);
    if (!im->px) fprintf(stderr, "prompts: %s: %s\n", p, stbi_failure_reason());
    return im->px ? im : 0;
}

// ---- bindings ----

static int action_of(const char *target)
{
    for (int i = 0, n = input_action_count(); target && i < n; i++)
        if (!strcmp(input_action_get(i)->target, target)) return i;
    return -1;
}

// A key (pad 0) or pad code (pad 1) bound to the targets: the preferred one, else the first bound.
static int pick(const char *const target[2], const char *pref, int pad)
{
    int s0 = pad ? INPUT_SLOTS : 0, s1 = pad ? INPUT_ALL_SLOTS : INPUT_SLOTS, want = pref ? input_key_from_name(pref) : 0;
    for (int pass = 0; pass < 2; pass++)
        for (int t = 0; t < 2 && target[t]; t++) {
            int a = action_of(target[t]);
            for (int s = s0; a >= 0 && s < s1; s++) {
                int k = input_action_key(a, s);
                if (k && (pass || k == want)) return k;
            }
        }
    return 0;
}

static int bound(const char *target, int key)
{
    int a = action_of(target);
    for (int s = 0; a >= 0 && s < INPUT_ALL_SLOTS; s++)
        if (input_action_key(a, s) == key) return 1;
    return 0;
}

static uint32_t sig, sig_retrace = ~0u;

// The bindings checksum, read at most once per retrace; a rebind or a profile switch changes it.
static uint32_t bind_sig(void)
{
    if (sig_retrace == vi_retrace_count) return sig;
    sig_retrace = vi_retrace_count;
    uint32_t h = 2166136261u;
    for (int a = 0, n = input_action_count(); a < n; a++)
        for (int s = 0; s < INPUT_ALL_SLOTS; s++) h = (h ^ (uint32_t)input_action_key(a, s)) * 16777619u;
    if (h != sig && sig) printf("prompts: bindings changed (retrace %u)\n", vi_retrace_count);
    return sig = h;
}

static const char *km_file(int k, char *buf, size_t n)
{
    static const struct { int k; const char *f; } m[] = {
        {IK_MOUSE_LEFT, "mouse_left"}, {IK_MOUSE_RIGHT, "mouse_right"}, {IK_MOUSE_MIDDLE, "mouse_middle"},
        {IK_MOUSE_X1, "mouse_x1"}, {IK_MOUSE_X2, "mouse_x2"}, {IK_WHEEL_UP, "mouse_wheel_up"}, {IK_WHEEL_DOWN, "mouse_wheel_down"},
    };
    for (size_t i = 0; i < sizeof m / sizeof m[0]; i++)
        if (m[i].k == k) return m[i].f;
    if (k <= 0 || k >= IK_PAD_FIRST) return 0;
    snprintf(buf, n, "key_%s", input_key_name(k));
    for (char *p = buf; *p; p++) *p = (char)tolower((unsigned char)*p);
    return buf;
}

static const char *pad_file(int k)
{
    static const char *const f[IK_COUNT - IK_PAD_FIRST] = {
        "face_a", "face_b", "face_x", "face_y", "back", 0, "start", "ls_click", "rs_click",
        "lb", "rb", "dpad_up", "dpad_down", "dpad_left", "dpad_right",
        0, 0, 0, 0, 0, "touchpad", "lt", "rt",
        "ls_up", "ls_down", "ls_left", "ls_right", "rs_up", "rs_down", "rs_left", "rs_right",
    };
    return k >= IK_PAD_FIRST && k < IK_COUNT ? f[k - IK_PAD_FIRST] : 0;
}

static const image *key_icon(int set, int k)
{
    char b[48];
    if (k >= IK_PAD_FIRST) {
        const char *f = pad_file(k);
        return f && set != PSET_KM ? icon(set_names[set], f) : 0;
    }
    const char *f = km_file(k, b, sizeof b);
    return f ? icon("km", f) : 0;
}

// ---- slot resolution ----

typedef struct { const image *im; int x0, y0, x1, y1; } src_t;
static src_t res[PSET_COUNT][NSLOT];
static uint32_t res_sig[PSET_COUNT];
static int res_ok[PSET_COUNT], res_wii[PSET_COUNT];

static src_t whole(const image *im) { return im ? (src_t){im, 0, 0, im->w, im->h} : (src_t){0}; }

static src_t wii_src(int s)
{
    const image *w = wii_image();
    int g = slots[s].wii;
    if (s == 29) return whole(icon("common", "revive"));
    if (!w || g < 0 || !wii_rect[g][2]) return (src_t){0};
    return (src_t){w, wii_rect[g][0], wii_rect[g][1], wii_rect[g][2], wii_rect[g][3]};
}

// The stick or D-pad that carries a target: "ls", "rs", "dpad", or NULL.
static const char *cluster(int k)
{
    if (k >= IK_PAD_LSTICK_UP && k <= IK_PAD_LSTICK_RIGHT) return "ls";
    if (k >= IK_PAD_RSTICK_UP && k <= IK_PAD_RSTICK_RIGHT) return "rs";
    if (k >= IK_PAD_UP && k <= IK_PAD_RIGHT) return "dpad";
    return 0;
}

static const image *move_icon(int set, int dir)
{
    static const char *const tg[4] = {"STICK_UP", "STICK_RIGHT", "STICK_DOWN", "STICK_LEFT"};
    static const char *const sfx[4] = {"_up", "_right", "_down", "_left"};
    const char *t[2] = {tg[dir < 0 ? 0 : dir], 0};
    char f[32];
    if (set != PSET_KM) {
        int k = pick(t, 0, 1);
        const char *c = cluster(k);
        if (c) {
            snprintf(f, sizeof f, "%s%s", c, dir < 0 ? (strcmp(c, "dpad") ? "_move" : "") : sfx[dir]);
            return icon(set_names[set], f);
        }
        if (k) return key_icon(set, k);
    }
    if (bound("STICK_UP", IK_W) && bound("STICK_RIGHT", IK_D) && bound("STICK_DOWN", IK_S) && bound("STICK_LEFT", IK_A)) {
        snprintf(f, sizeof f, "move_wasd%s", dir < 0 ? "" : sfx[dir]);
        return icon("km", f);
    }
    return key_icon(PSET_KM, pick(t, 0, 0));
}

static const image *slot_icon(int set, int s)
{
    const slot_def *d = &slots[s];
    if (d->kind == K_FIXED) return icon("common", "revive");
    if (d->kind == K_MOVE) return move_icon(set, d->dir);
    if (d->kind == K_AIM) {
        const char *c = set != PSET_KM ? cluster(pick(d->target, 0, 1)) : 0;
        char f[16];
        if (!c) return icon("km", "mouse_move");
        snprintf(f, sizeof f, "%s%s", c, strcmp(c, "dpad") ? "_move" : "");
        return icon(set_names[set], f);
    }
    const image *im = 0;
    if (set != PSET_KM) im = key_icon(set, pick(d->target, d->pad, 1));
    if (!im) im = key_icon(PSET_KM, pick(d->target, d->km, 0));
    return im;
}

static void resolve(int set)
{
    uint32_t sg = bind_sig();
    if (res_ok[set] && res_sig[set] == sg) return;
    int nw = 0;
    for (int s = 0; s < NSLOT; s++) {
        src_t r = set == PSET_WII ? (src_t){0} : whole(slot_icon(set, s));
        if (!r.im) r = wii_src(s), nw += set != PSET_WII;
        res[set][s] = r;
    }
    res_sig[set] = sg;
    res_ok[set] = 1;
    res_wii[set] = nw;
}

static int slot_wide(int set, int s)
{
    if (set != PSET_WII && (s == S_MOVE || (s >= S_MOVE_UP && s < S_MOVE_UP + 4))) return 1;
    const src_t *r = &res[set][s];
    return r->im && (r->x1 - r->x0) * 2 >= (r->y1 - r->y0) * 3;
}

// ---- atlas ----

// Premultiplied bilinear tap, clamped to the source rect so neighbouring glyphs never bleed in.
static void tap(const src_t *r, float x, float y, float acc[4])
{
    x -= 0.5f, y -= 0.5f;
    int ix = (int)(x < 0 ? x - 1 : x), iy = (int)(y < 0 ? y - 1 : y);
    float fx = x - (float)ix, fy = y - (float)iy;
    for (int j = 0; j < 4; j++) {
        int px = ix + (j & 1), py = iy + (j >> 1);
        px = px < r->x0 ? r->x0 : px >= r->x1 ? r->x1 - 1 : px;
        py = py < r->y0 ? r->y0 : py >= r->y1 ? r->y1 - 1 : py;
        const uint8_t *p = r->im->px + 4 * ((size_t)py * r->im->w + px);
        float w = ((j & 1) ? fx : 1 - fx) * ((j >> 1) ? fy : 1 - fy) * p[3];
        acc[0] += p[0] * w, acc[1] += p[1] * w, acc[2] += p[2] * w, acc[3] += w;
    }
}

// Fits the source into the region (aspect kept, centred): box filter down, bilinear up.
static void blit_fit(uint8_t *dst, int stride, const src_t *r, int rx, int ry, int rw, int rh)
{
    if (!r->im) return;
    float sw = (float)(r->x1 - r->x0), sh = (float)(r->y1 - r->y0);
    float k = (float)rw / sw < (float)rh / sh ? (float)rw / sw : (float)rh / sh;
    int dw = (int)(sw * k + 0.5f), dh = (int)(sh * k + 0.5f);
    int ox = rx + (rw - dw) / 2, oy = ry + (rh - dh) / 2;
    float step = 1.0f / k;
    int n = (int)step + (step > (float)(int)step);
    if (n < 1) n = 1;
    if (n > 8) n = 8;
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++) {
            float acc[4] = {0};
            for (int j = 0; j < n; j++)
                for (int i = 0; i < n; i++)
                    tap(r, r->x0 + (x + (i + 0.5f) / n) * step, r->y0 + (y + (j + 0.5f) / n) * step, acc);
            uint8_t *o = dst + 4 * ((size_t)(oy + y) * stride + ox + x);
            float a = acc[3] / (float)(n * n);
            for (int c = 0; c < 3; c++) o[c] = acc[3] > 0 ? (uint8_t)(acc[c] / acc[3] + 0.5f) : 0;
            o[3] = (uint8_t)(a + 0.5f);
        }
}

// GBWII_PROMPTS_DUMP=DIR writes each new atlas over grey as DIR/prompts_<set>_<px>.png.
static void dump_atlas(int set, const uint8_t *px, int n)
{
    const char *d = getenv("GBWII_PROMPTS_DUMP");
    uint8_t *rgb = d ? malloc((size_t)n * n * 3) : 0;
    if (!rgb) return;
    for (size_t i = 0; i < (size_t)n * n; i++)
        for (int c = 0; c < 3; c++) rgb[3 * i + c] = (uint8_t)((px[4 * i + c] * px[4 * i + 3] + 96 * (255 - px[4 * i + 3])) / 255);
    char p[1100];
    snprintf(p, sizeof p, "%s/prompts_%s_%d.png", d, set_names[set], n);
    gfx_png_write(p, rgb, n, n);
    free(rgb);
}

// One atlas per set and scale: --gfx both draws soft at 1x and GL at the render scale.
static struct { uint8_t *px; uint32_t sig, serial; } atl[PSET_COUNT][9];
static uint32_t serial_next = 1;

const uint8_t *prompts_atlas(int set, int scale, uint32_t *serial)
{
    if (set < 0 || set >= PSET_COUNT || scale < 1 || scale > 8) return 0;
    resolve(set);
    if (!atl[set][scale].px || atl[set][scale].sig != res_sig[set]) {
        int n = 256 * scale;
        uint8_t *px = calloc((size_t)n * n, 4);
        if (!px) return 0;
        for (int s = 0; s < NSLOT; s++)
            for (int wide = 0; wide < 2; wide++) {
                int g[4];
                slot_region(s, wide, g);
                blit_fit(px, n, &res[set][s], g[0] * scale, g[1] * scale, g[2] * scale, g[3] * scale);
            }
        free(atl[set][scale].px);
        atl[set][scale].px = px;
        atl[set][scale].sig = res_sig[set];
        atl[set][scale].serial = serial_next++;
        printf("prompts: %s atlas at %dx (%d px), %d slots from the Wii set\n", set_names[set], scale, n,
               set == PSET_WII ? NSLOT : res_wii[set]);
        dump_atlas(set, px, n);
    }
    *serial = atl[set][scale].serial;
    return atl[set][scale].px;
}

// ---- hooks ----

// GBWII_PROMPTS_LOG=1 prints each tag that parseTag resolves and each string record read.
static int plog(void)
{
    static int v = -1;
    if (v < 0) v = getenv("GBWII_PROMPTS_LOG") != 0;
    return v;
}

static void guest_str(uint32_t a, char *out, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n; i++)
        if (!(out[i] = (char)rd8(a + (uint32_t)i))) break;
    out[i] = 0;
}

static int tag_slot(uint32_t a)
{
    char t[80];
    guest_str(a, t, sizeof t);
    size_t n = strlen(t);
    if (n < 5 || strncmp(t, "@@", 2) || strcmp(t + n - 2, "@@")) return -1;
    t[n - 2] = 0;
    for (size_t i = 0; i < sizeof tag_slots / sizeof tag_slots[0]; i++)
        if (!strcasecmp(t + 2, tag_slots[i].tag)) return tag_slots[i].slot;
    return -1;
}

// H1 control lookup by "@@tag@@": parseTag gets the action's slot, every other caller the control record.
HLE(8019f9f8)
{
    HLE_ENTER(8019f9f8);
    uint32_t lr = ctx->lr, tag = ctx->r[4];
    orig_8019f9f8(ctx, mem);
    if (lr != LR_TAG_CONTROL) return;
    int s = tag_slot(tag);
    if (s >= 0) ctx->r[3] = SLOT_TAG + (uint32_t)s;
    if (plog()) {
        char t[80];
        guest_str(tag, t, sizeof t);
        printf("prompts: tag %s -> %s %d\n", t, s >= 0 ? slots[s].name : "control glyph", (int32_t)ctx->r[3]);
    }
}

// H2 glyph lookup by "{name}": parseTag gets the slot of the raw glyph.
HLE(8019fb04)
{
    HLE_ENTER(8019fb04);
    uint32_t lr = ctx->lr;
    orig_8019fb04(ctx, mem);
    int32_t g = (int32_t)ctx->r[3];
    if (lr != LR_TAG_GLYPH) return;
    if (g >= 0 && g < 0x38 && glyph_slot[g] >= 0) ctx->r[3] = SLOT_TAG + (uint32_t)glyph_slot[g];
    if (plog() && g >= 0) printf("prompts: glyph %d -> %s\n", g, g < 0x38 && glyph_slot[g] >= 0 ? slots[glyph_slot[g]].name : "original");
}

// H3 glyphRect(glyph, &u0, &v0, &u1, &v1, &pulse, &shake, &ovl3, then on the stack ovl0..2, &scale, text, &anim).
HLE(8011dc04)
{
    HLE_ENTER(8011dc04);
    uint32_t g = ctx->r[3];
    int s = g >= SLOT_TAG && g < SLOT_TAG + NSLOT ? (int)(g - SLOT_TAG) : g < 0x38 ? glyph_slot[g] : -1;
    if (s < 0) {
        orig_8011dc04(ctx, mem);
        return;
    }
    int set = prompts_set(), r[4];
    resolve(set);
    slot_region(s, slot_wide(set, s), r);
    wr32(ctx->r[4], ppc_f2u((float)r[0] / 256.0f));
    wr32(ctx->r[5], ppc_f2u((float)r[1] / 256.0f));
    wr32(ctx->r[6], ppc_f2u((float)(r[0] + r[2]) / 256.0f));
    wr32(ctx->r[7], ppc_f2u((float)(r[1] + r[3]) / 256.0f));
    wr8(ctx->r[8], slots[s].pulse);
    wr8(ctx->r[9], slots[s].shake);
    wr8(ctx->r[10], 0);
    uint32_t sp = ctx->r[1];
    for (int i = 0; i < 3; i++) wr8(rd32(sp + 8 + 4 * (uint32_t)i), 0);
    wr32(rd32(sp + 0x14), ppc_f2u(1.0f));
    wr8(rd32(sp + 0x18), 0);
    wr32(rd32(sp + 0x1C), slots[s].anim);
}

// ---- text ----

static int text_line_continues(const char *l)
{
    size_t n = strlen(l), k = 0;
    while (n && (l[n - 1] == ' ' || l[n - 1] == '\t' || l[n - 1] == '\r' || l[n - 1] == '\n')) n--;
    while (n > k && l[n - 1 - k] == '\\') k++;
    return k & 1;
}

static void read_line(uint32_t buf, uint32_t max, char *out, size_t n)
{
    guest_str(buf, out, n < max ? n : max);
}

static uint8_t text_seen[sizeof prompt_texts / sizeof prompt_texts[0]];

// getLine(stream, buf, max): the first line of a record whose text names a Wii motion is replaced.
// A replaced record also drops its continuation lines, so both passes of the loader count the same.
HLE(8014574c)
{
    HLE_ENTER(8014574c);
    uint32_t lr = ctx->lr, stream = ctx->r[3], buf = ctx->r[4], max = ctx->r[5], sp = ctx->r[1];
    orig_8014574c(ctx, mem);
    int32_t ret = (int32_t)ctx->r[3];
    if (lr != LR_DB_RECORD || ret < 0 || max < 2 || prompts_mode() == PROMPTS_WII) return;
    char line[0x800], path[128], lang[8] = "";
    read_line(buf, max, line, sizeof line);
    char *comma = strchr(line, ',');
    if (!comma) return;
    char *id = line, *e = comma;
    while (*id == ' ' || *id == '\t') id++;
    while (e > id && (e[-1] == ' ' || e[-1] == '\t')) e--;
    *e = 0;
    guest_str(sp + DB_PATH, path, sizeof path);
    if (plog()) printf("prompts: record %s in %s\n", id, path);
    const char *w = strstr(path, "world\\");
    if (w) sscanf(w + 6, "%7[^\\]", lang);
    size_t i = 0, nt = sizeof prompt_texts / sizeof prompt_texts[0];
    while (i < nt && (strcasecmp(prompt_texts[i].lang, lang) || strcmp(prompt_texts[i].id, id))) i++;
    if (i == nt) return;
    char cont[0x800];
    read_line(buf, max, cont, sizeof cont);
    while (text_line_continues(cont)) {
        ctx->r[3] = stream, ctx->r[4] = buf, ctx->r[5] = max;
        orig_8014574c(ctx, mem);
        if ((int32_t)ctx->r[3] < 0) break;
        read_line(buf, max, cont, sizeof cont);
    }
    char out[0x800];
    int n = snprintf(out, sizeof out, "%s, %s", id, prompt_texts[i].text);
    if (n >= (int)max) n = (int)max - 1;
    for (int k = 0; k < n; k++) wr8(buf + (uint32_t)k, (uint8_t)out[k]);
    wr8(buf + (uint32_t)n, 0);
    ctx->r[3] = (uint32_t)ret;
    if (!text_seen[i]) text_seen[i] = 1, printf("prompts: text %s %s rewritten (%s)\n", lang, id, path);
}

// Generated by tools/extract_orig.py from lifter/out/v3rt. Do not edit by hand.
// BEGIN ORIG 8019f9f8 8019fb04 8011dc04 8014574c
// END ORIG
