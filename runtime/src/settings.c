// settings.c: reads and writes gbwii.ini (section.key = value lines)
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "settings.h"

gbwii_settings settings = {
    .gfx_scale = 1, .vsync = 1, .camera_mode = CAM_PC, .camera_sens = 1.0f, .volume = 100,
    .widescreen = 1, .ws_hud = 1, .fps_cap = 60, .menu_bars = MENU_BARS_BLACK, .msaa = 1, .ssaa = 1, .aniso = 1, .tex_filter = TEXF_GAME, .gamma = 1.0f,
    .post_aa = AA_OFF, .gpu_thread = 1, .det_gpu_thread = 1, .volume_music = 100, .volume_sfx = 100, .volume_dialogue = 100,
    .deadzone_left = 0.15f, .deadzone_right = 0.15f, .rumble = 100, .wiimote_ir = 1, .wiimote_ir_range = 1.6f, .coop_dev = { 0, 1, 2, 3 }, .hub_coop = 1, .coop_players = 2,
    .crash_report = 1, .net_max_players = 2, .slam_flick = 1, .slam_flick_speed = 3.0f,
};
const char *settings_path;

static gbwii_settings file_vals;    // what the ini holds

enum { F_INT, F_BOOL, F_FLOAT, F_CAM, F_TEXF, F_AA, F_STR, F_LANG, F_RES, F_BEAM, F_PAIR };
static const struct { const char *sec, *key; int type; size_t off; float lo, hi; } fields[] = {
    { "graphics", "scale", F_INT, offsetof(gbwii_settings, gfx_scale), 1, 8 },
    { "graphics", "fullscreen", F_BOOL, offsetof(gbwii_settings, fullscreen), 0, 1 },
    { "graphics", "vsync", F_BOOL, offsetof(gbwii_settings, vsync), 0, 1 },
    { "graphics", "frame_time", F_BOOL, offsetof(gbwii_settings, frame_time), 0, 1 },
    { "controls", "camera_mode", F_CAM, offsetof(gbwii_settings, camera_mode), 0, 1 },
    { "controls", "sensitivity", F_FLOAT, offsetof(gbwii_settings, camera_sens), 0.1f, 5 },
    { "controls", "invert_y", F_BOOL, offsetof(gbwii_settings, invert_y), 0, 1 },
    { "controls", "deadzone_left", F_FLOAT, offsetof(gbwii_settings, deadzone_left), 0, 0.9f },
    { "controls", "deadzone_right", F_FLOAT, offsetof(gbwii_settings, deadzone_right), 0, 0.9f },
    { "controls", "rumble", F_INT, offsetof(gbwii_settings, rumble), 0, 100 },
    { "controls", "wiimote", F_INT, offsetof(gbwii_settings, wiimote), 0, 2 },
    { "controls", "wiimote_ir", F_BOOL, offsetof(gbwii_settings, wiimote_ir), 0, 1 },
    { "controls", "wiimote_ir_range", F_FLOAT, offsetof(gbwii_settings, wiimote_ir_range), 0.5f, 3 },
    { "controls", "wiimote_ir_flip", F_INT, offsetof(gbwii_settings, wiimote_ir_flip), 0, 3 },
    { "controls", "wrangle", F_INT, offsetof(gbwii_settings, camera_wrangle), 0, 1 },
    { "controls", "aim_assist", F_INT, offsetof(gbwii_settings, aim_assist), 0, 2 },
    { "controls", "beam_aim", F_BEAM, offsetof(gbwii_settings, beam_aim), 0, 2 },
    { "controls", "prompts", F_INT, offsetof(gbwii_settings, button_prompts), 0, 4 },
    { "controls", "profile", F_STR, offsetof(gbwii_settings, bind_profile), 0, 0 },
    { "controls", "slam_flick", F_BOOL, offsetof(gbwii_settings, slam_flick), 0, 1 },
    { "controls", "slam_flick_speed", F_FLOAT, offsetof(gbwii_settings, slam_flick_speed), 0.5f, 20 },
    { "controls", "local_coop", F_BOOL, offsetof(gbwii_settings, local_coop), 0, 1 },
    { "controls", "coop_p1_device", F_INT, offsetof(gbwii_settings, coop_dev[0]), 0, 4 },
    { "controls", "coop_p2_device", F_INT, offsetof(gbwii_settings, coop_dev[1]), 0, 4 },
    { "controls", "coop_p3_device", F_INT, offsetof(gbwii_settings, coop_dev[2]), 0, 4 },
    { "controls", "coop_p4_device", F_INT, offsetof(gbwii_settings, coop_dev[3]), 0, 4 },
    { "coop", "hub_coop", F_BOOL, offsetof(gbwii_settings, hub_coop), 0, 1 },
    { "coop", "players", F_INT, offsetof(gbwii_settings, coop_players), 1, 4 },
    { "coop", "p1_character", F_INT, offsetof(gbwii_settings, coop_char[0]), 0, 2 },
    { "coop", "p2_character", F_INT, offsetof(gbwii_settings, coop_char[1]), 0, 2 },
    { "coop", "p3_character", F_INT, offsetof(gbwii_settings, coop_char[2]), 0, 2 },
    { "coop", "p4_character", F_INT, offsetof(gbwii_settings, coop_char[3]), 0, 2 },
    { "netplay", "max_players", F_INT, offsetof(gbwii_settings, net_max_players), 2, 4 },
    { "netplay", "character", F_INT, offsetof(gbwii_settings, net_character), 0, 2 },
    { "audio", "volume", F_INT, offsetof(gbwii_settings, volume), 0, 100 },
    { "graphics", "widescreen", F_BOOL, offsetof(gbwii_settings, widescreen), 0, 1 },
    { "graphics", "ws_hud", F_BOOL, offsetof(gbwii_settings, ws_hud), 0, 1 },
    { "graphics", "view_player", F_INT, offsetof(gbwii_settings, view_player), 0, 2 },
    { "graphics", "fps_cap", F_INT, offsetof(gbwii_settings, fps_cap), 0, 240 },
    { "graphics", "frame_limit", F_INT, offsetof(gbwii_settings, frame_limit), 0, 1000 },
    { "graphics", "interpolation", F_BOOL, offsetof(gbwii_settings, interpolation), 0, 1 },
    { "graphics", "monitor", F_INT, offsetof(gbwii_settings, monitor), 0, 16 },
    { "graphics", "msaa", F_INT, offsetof(gbwii_settings, msaa), 1, 8 },
    { "graphics", "ssaa", F_INT, offsetof(gbwii_settings, ssaa), 1, 4 },
    { "graphics", "anisotropy", F_INT, offsetof(gbwii_settings, aniso), 1, 16 },
    { "graphics", "texture_filter", F_TEXF, offsetof(gbwii_settings, tex_filter), 0, 2 },
    { "graphics", "texture_pack", F_STR, offsetof(gbwii_settings, texture_pack), 0, 260 },
    { "graphics", "texture_dump", F_STR, offsetof(gbwii_settings, texture_dump), 0, 260 },
    { "graphics", "gamma", F_FLOAT, offsetof(gbwii_settings, gamma), 0.5f, 2 },
    { "graphics", "post_aa", F_AA, offsetof(gbwii_settings, post_aa), 0, 2 },
    { "graphics", "effects_res", F_RES, offsetof(gbwii_settings, copy_res), 0, 1 },
    { "graphics", "gpu_thread", F_BOOL, offsetof(gbwii_settings, gpu_thread), 0, 1 },
    { "graphics", "det_gpu_thread", F_BOOL, offsetof(gbwii_settings, det_gpu_thread), 0, 1 },
    { "game", "skip_logos", F_BOOL, offsetof(gbwii_settings, skip_logos), 0, 1 },
    { "game", "language", F_LANG, offsetof(gbwii_settings, language), 0, 2 },
    { "game", "fov", F_FLOAT, offsetof(gbwii_settings, fov), 0, 140 },
    { "game", "photo_mode", F_BOOL, offsetof(gbwii_settings, photo_mode), 0, 1 },
    { "extras", "enabled", F_BOOL, offsetof(gbwii_settings, extras), 0, 1 },
    { "extras", "all_unlocks", F_BOOL, offsetof(gbwii_settings, extras_unlocks), 0, 1 },
    { "extras", "tv_replay_all_levels", F_BOOL, offsetof(gbwii_settings, extras_tv_replay), 0, 1 },
    { "extras", "spirit_guide_all", F_BOOL, offsetof(gbwii_settings, extras_tsg), 0, 1 },
    { "extras", "field_guide_all", F_BOOL, offsetof(gbwii_settings, extras_fieldguide), 0, 1 },
    { "audio", "music", F_INT, offsetof(gbwii_settings, volume_music), 0, 100 },
    { "audio", "sfx", F_INT, offsetof(gbwii_settings, volume_sfx), 0, 100 },
    { "audio", "dialogue", F_INT, offsetof(gbwii_settings, volume_dialogue), 0, 100 },
    { "debug", "overlay_fps", F_BOOL, offsetof(gbwii_settings, ov_fps), 0, 1 },
    { "debug", "overlay_frame_time", F_BOOL, offsetof(gbwii_settings, ov_frame), 0, 1 },
    { "debug", "overlay_render_thread", F_BOOL, offsetof(gbwii_settings, ov_render), 0, 1 },
    { "debug", "overlay_game_thread", F_BOOL, offsetof(gbwii_settings, ov_guest), 0, 1 },
    { "debug", "overlay_resolution", F_BOOL, offsetof(gbwii_settings, ov_res), 0, 1 },
    { "debug", "overlay_gpu", F_BOOL, offsetof(gbwii_settings, ov_gpu), 0, 1 },
    { "debug", "profiler", F_BOOL, offsetof(gbwii_settings, profiler), 0, 1 },
    { "game", "savestates", F_BOOL, offsetof(gbwii_settings, savestates), 0, 1 },
    { "debug", "crash_report", F_BOOL, offsetof(gbwii_settings, crash_report), 0, 1 },
    { "debug", "crash_ram_dump", F_BOOL, offsetof(gbwii_settings, crash_ram_dump), 0, 1 },
    { "graphics", "aspect", F_PAIR, offsetof(gbwii_settings, aspect), 0, 1 },
    { "graphics", "hud_area", F_PAIR, offsetof(gbwii_settings, hud_area), 0, 1 },
    { "graphics", "menu_bars", F_PAIR, offsetof(gbwii_settings, menu_bars), 0, 1 },
    { "graphics", "texture_lod_bias", F_FLOAT, offsetof(gbwii_settings, tex_lod_bias), -3, 1 },
};

// F_PAIR fields: the two names of values 0 and 1
static const struct { size_t off; const char *n[2]; } pair_names[] = {
    { offsetof(gbwii_settings, aspect), {"16:9", "window"} },
    { offsetof(gbwii_settings, hud_area), {"screen", "16:9"} },
    { offsetof(gbwii_settings, menu_bars), {"off", "black"} },
};

static const char *pair_name(size_t off, int v)
{
    for (unsigned i = 0; i < sizeof pair_names / sizeof pair_names[0]; i++)
        if (pair_names[i].off == off) return pair_names[i].n[v != 0];
    return "";
}

static const char *const texf_names[3] = {"game", "nearest", "linear"};
static const char *const aa_names[3] = {"off", "fxaa", "smaa"};
static const char *const lang_names[3] = {"en", "fr", "es"};
static const char *const res_names[2] = {"full", "native"};
static const char *const beam_names[3] = {"auto", "classic", "locked"};
#define NFIELDS (int)(sizeof fields / sizeof fields[0])

static const char *path(void)
{
    static char p[1100];
    if (settings_path) return settings_path;
    if (!p[0]) {
        char d[1024];
        if (rt_exe_dir(d, sizeof d)) snprintf(p, sizeof p, "gbwii.ini");
        else snprintf(p, sizeof p, "%s/gbwii.ini", d);
    }
    return p;
}

static int field_of(const void *f)
{
    for (int i = 0; i < NFIELDS; i++)
        if ((const char *)&settings + fields[i].off == (const char *)f) return i;
    return -1;
}

static void set_field(gbwii_settings *s, int i, const char *v)
{
    void *p = (char *)s + fields[i].off;
    if (fields[i].type == F_STR) { snprintf((char *)p, fields[i].hi > 0 ? (size_t)fields[i].hi : sizeof s->bind_profile, "%s", v); return; }
    if (fields[i].type == F_CAM) { *(int *)p = !strcasecmp(v, "wii") ? CAM_WII : CAM_PC; return; }
    if (fields[i].type == F_PAIR) {
        for (int k = 0; k < 2; k++)
            if (!strcasecmp(v, pair_name(fields[i].off, k))) *(int *)p = k;
        return;
    }
    if (fields[i].type == F_TEXF || fields[i].type == F_AA || fields[i].type == F_LANG || fields[i].type == F_RES || fields[i].type == F_BEAM) {
        int t = fields[i].type, nn = t == F_RES ? 2 : 3;
        const char *const *n = t == F_TEXF ? texf_names : t == F_AA ? aa_names : t == F_RES ? res_names : t == F_BEAM ? beam_names : lang_names;
        for (int k = 0; k < nn; k++)
            if (!strcasecmp(v, n[k])) { *(int *)p = k; return; }
        return;
    }
    float x = (float)atof(v);
    if (!strcasecmp(v, "on") || !strcasecmp(v, "true")) x = 1;
    if (x < fields[i].lo) x = fields[i].lo;
    if (x > fields[i].hi) x = fields[i].hi;
    if (fields[i].type == F_FLOAT) *(float *)p = x;
    else *(int *)p = (int)(x + 0.5f);
}

void settings_load(void)
{
    file_vals = settings;
    FILE *f = fopen(path(), "r");
    if (!f) { printf("settings: no %s, defaults\n", path()); return; }
    char line[256], sec[64] = "";
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        char *h = strpbrk(line, "#;");
        if (h) *h = 0;
        char a[64], b[300];
        if (sscanf(line, " [%63[^]]]", a) == 1) { snprintf(sec, sizeof sec, "%s", a); continue; }
        if (sscanf(line, " %63[^= \t] = %299[^\r\n]", a, b) != 2) continue;
        for (size_t k = strlen(b); k && (b[k - 1] == ' ' || b[k - 1] == '\t'); k--) b[k - 1] = 0;
        int i;
        for (i = 0; i < NFIELDS; i++)
            if (!strcasecmp(sec, fields[i].sec) && !strcasecmp(a, fields[i].key)) break;
        if (i == NFIELDS) { fprintf(stderr, "settings: %s: unknown key [%s] %s\n", path(), sec, a); continue; }
        set_field(&file_vals, i, b);
        n++;
    }
    fclose(f);
    settings = file_vals;
    printf("settings: %d values from %s\n", n, path());
}

static void put(FILE *f, int i)
{
    const void *p = (const char *)&file_vals + fields[i].off;
    switch (fields[i].type) {
    case F_CAM: fprintf(f, "%s = %s\n", fields[i].key, *(const int *)p == CAM_WII ? "wii" : "pc"); break;
    case F_FLOAT: fprintf(f, "%s = %.3f\n", fields[i].key, (double)*(const float *)p); break;
    case F_TEXF: fprintf(f, "%s = %s\n", fields[i].key, texf_names[*(const int *)p]); break;
    case F_AA: fprintf(f, "%s = %s\n", fields[i].key, aa_names[*(const int *)p]); break;
    case F_LANG: fprintf(f, "%s = %s\n", fields[i].key, lang_names[*(const int *)p]); break;
    case F_RES: fprintf(f, "%s = %s\n", fields[i].key, res_names[*(const int *)p]); break;
    case F_BEAM: fprintf(f, "%s = %s\n", fields[i].key, beam_names[*(const int *)p]); break;
    case F_STR: fprintf(f, "%s = %s\n", fields[i].key, (const char *)p); break;
    case F_PAIR: fprintf(f, "%s = %s\n", fields[i].key, pair_name(fields[i].off, *(const int *)p)); break;
    default: fprintf(f, "%s = %d\n", fields[i].key, *(const int *)p); break;
    }
}

static void save(void)
{
    FILE *f = fopen(path(), "w");
    if (!f) { fprintf(stderr, "settings: cannot write %s\n", path()); return; }
    fprintf(f, "# gbwii.ini: settings of gbwii, written by the PC Settings screen\n");
    // one block per section, in the order the sections first appear in the table
    for (int j = 0; j < NFIELDS; j++) {
        int first = 1;
        for (int k = 0; k < j; k++) first &= strcmp(fields[k].sec, fields[j].sec) != 0;
        if (!first) continue;
        fprintf(f, "\n[%s]\n", fields[j].sec);
        for (int i = j; i < NFIELDS; i++)
            if (!strcmp(fields[i].sec, fields[j].sec)) put(f, i);
    }
    fclose(f);
}

void settings_commit(const void *field)
{
    int i = field_of(field);
    if (i < 0) return;
    memcpy((char *)&file_vals + fields[i].off, (const char *)&settings + fields[i].off,
           fields[i].type == F_STR ? (fields[i].hi > 0 ? (size_t)fields[i].hi : sizeof settings.bind_profile) : 4);
    save();
    printf("settings: %s.%s changed, wrote %s\n", fields[i].sec, fields[i].key, path());
}
