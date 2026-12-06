// settings.h: user settings in gbwii.ini, shared by the runtime, the PC Settings screen and the game layer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SETTINGS_H
#define SETTINGS_H
#ifdef __cplusplus
extern "C" {
#endif

enum { CAM_PC, CAM_WII };

// Live values. Any thread may read them. Only the menu and main.c write them.
typedef struct {
    int gfx_scale;      // GL internal resolution, 1..8 times 640x528
    int fullscreen;     // borderless fullscreen (Windows)
    int vsync;
    int frame_time;     // small frame time readout in a corner
    int camera_mode;    // CAM_PC or CAM_WII
    float camera_sens;  // PC camera multiplier, 1 = default turn speed
    int invert_y;
    int volume;         // master volume, 0..100
    int ov_fps, ov_frame, ov_render, ov_guest, ov_res, ov_gpu;   // Debug overlay rows
    int profiler;   // game thread samples in the hitch log
    // Stored and shown in the menu; other parts of the runtime read them. Keep the names stable.
    int widescreen;     // 16:9 game mode
    int ws_hud;         // in 16:9 the 2D keeps its 4:3 shape (rings stay round)
    int view_player;    // local split screen: 0 both halves, 1 or 2 that player's view in the full window
    int fps_cap;        // game frame rate: 30, 60, 120, or 0 for no cap
    int skip_logos;     // skip the start-up logo videos
    int msaa;           // 1 (off), 2, 4 or 8 samples
    int ssaa;           // 1 (off) to 4, supersampling on top of gfx_scale
    int aniso;          // 1 (off), 2, 4, 8 or 16
    int tex_filter;     // TEXF_GAME, TEXF_NEAREST or TEXF_LINEAR
    float gamma;        // 0.5 .. 2.0, 1 = no change
    int post_aa;        // AA_OFF, AA_FXAA or AA_SMAA
    int copy_res;       // COPYRES_FULL or COPYRES_NATIVE: box-filtered EFB copies (bloom, blur) at the render scale or at 1x
    int gpu_thread;     // GX parse and draw on their own thread (GL renderer); next start
    int det_gpu_thread; // also in deterministic mode and netplay, with guest-timed GX events
    int monitor;        // fullscreen monitor, 0 = the one that holds the window, 1.. = monitor number
    int frame_limit;    // host present limit in fps, 0 = none (vsync or fps_cap pace the game)
    int interpolation;  // GL: guest at 30 fps, frames in between drawn with blended matrices; fps_cap is the display rate
    int volume_music;   // 0..100, streamed sound-pod voices
    int volume_sfx;     // 0..100, the other sound-pod voices
    float deadzone_left, deadzone_right;  // gamepad stick dead zones, 0..0.9 of the full throw
    int rumble;         // gamepad rumble strength 0..100, 0 = off
    int wiimote;        // WIIMOTE_*: a real Wii Remote over HID; next start
    int wiimote_ir;     // direct mode: the IR camera of the remote gives the pointer
    float wiimote_ir_range; // IR pointer travel per camera offset
    int wiimote_ir_flip;    // bit 0 flips the IR pointer x, bit 1 flips y
    int camera_wrangle; // CAMERA_WRANGLE_* of game_camera.h
    int aim_assist;     // CAMERA_ASSIST_*
    int beam_aim;       // BEAM_AIM_*: where the proton stream ends
    int button_prompts; // PROMPTS_* of game_prompts.h: auto, keyboard, xbox, ps, wii
    char bind_profile[32];  // active bind profile, "" = input_bindings.txt
    int local_coop;     // two players on one PC: P2 is Wii Remote 2
    int coop_dev[4];    // device of P1..P4: COOP_DEV_*
    int hub_coop;       // co-op sessions: P2 also in the Firehouse, no Solo/Co-op screen (game_hub_coop.c)
    int coop_players;   // most players in a session, 1..4; 3 and 4 spawn more heroes (game_coop4.c)
    int coop_char[4];   // rookie per player slot: COOP_CHAR_*
    float fov;          // gameplay camera, horizontal degrees at 4:3; 0 = the game's value
    int language;       // LANG_*; the game reads it at boot
    int extras;         // master switch of the Extras tab: off ignores every extras_* value
    int extras_unlocks, extras_tv_replay, extras_tsg, extras_fieldguide;
    char texture_pack[260], texture_dump[260];  // folders of key-named PNGs (gfx_texpack.h); empty = off, read at start
    int savestates;     // F5 quick save, F7 quick load, slots 1..4 on the Game tab; this session only
    int crash_report, crash_ram_dump;   // crash/<date_time>/ folder on a fatal error; add guest RAM (88 MB)
    // ultrawide and quality options
    int aspect;         // ASPECT_*: in 16:9 mode, ASPECT_WINDOW fills a window of any shape (Hor+ above 16:9)
    int hud_area;       // HUD_AREA_*: the HUD anchors to the screen edges or to a centred 16:9 area
    int menu_bars;      // MENU_BARS_*: black bars beside the 4:3 menu screens
    float tex_lod_bias; // added to the game's mip LOD bias of textures from memory; below 0 is sharper, 0 = the game
    int volume_dialogue;    // 0..100, speech voices of the mixer
    int photo_mode;     // F9 holds the game and frees the camera (photo_mode.c)
    int net_max_players;    // online co-op: players in a session, 2..4 (mp_session.c)
    int net_character;      // online co-op: your rookie, COOP_CHAR_*; auto takes the host's pN_character
    int slam_flick;         // in a wrangle a fast mouse flick slams in its direction (input.c)
    float slam_flick_speed; // flick speed in screen widths per second
} gbwii_settings;

enum { ASPECT_16_9, ASPECT_WINDOW };
enum { HUD_AREA_SCREEN, HUD_AREA_16_9 };
enum { MENU_BARS_OFF, MENU_BARS_BLACK };

enum { TEXF_GAME, TEXF_NEAREST, TEXF_LINEAR };
enum { WIIMOTE_OFF, WIIMOTE_DIRECT, WIIMOTE_SDL };
enum { COOP_DEV_KM, COOP_DEV_PAD1, COOP_DEV_PAD2, COOP_DEV_PAD3, COOP_DEV_PAD4 };
enum { COOP_CHAR_AUTO, COOP_CHAR_MALE, COOP_CHAR_FEMALE };   // auto: P1 from the profile, P2 the other one
enum { AA_OFF, AA_FXAA, AA_SMAA };
enum { COPYRES_FULL, COPYRES_NATIVE };
enum { LANG_EN, LANG_FR, LANG_ES };
enum { BEAM_AIM_AUTO, BEAM_AIM_CLASSIC, BEAM_AIM_LOCKED };   // auto: locked with the PC camera, else classic

extern gbwii_settings settings;
extern const char *settings_path;   // --ini FILE; NULL means gbwii.ini next to the exe

// Command-line options change only the live values, so the ini keeps its own value for them.
void settings_load(void);
// The menu changed this field: copy it to the file values and write the ini.
void settings_commit(const void *field);

#ifdef __cplusplus
}
#endif
#endif
