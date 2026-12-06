// game_tweaks.h: the game's tweak variable registry as a live table, with saved overrides in gbwii_tweaks.ini
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GAME_TWEAKS_H
#define GAME_TWEAKS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { TWK_INT = 1, TWK_FLOAT = 2, TWK_BOOL = 3 };    // registry entry +8
enum {
    TWK_F_FILE = 1,      // tweak.txt can set it
    TWK_F_SIM = 2,       // can change the simulation: netplay peers must agree on it
    TWK_F_LOCKED = 4,    // a runtime setting owns the variable: read only here
    TWK_F_USER = 8,      // a saved override applies
    TWK_F_FORCED = 16,   // a runtime layer (Extras, a netplay host) sets it, not saved
};

typedef struct {
    char cat[48], name[64];
    int type, flags;
    uint32_t var;
    float min, max, step;
    float def;           // the value before the first override: DOL value, then tweak.txt
    float cur;           // guest value at the last frame
    float want;          // the value that applies when USER or FORCED is set
} tweak_info;

// Guest thread only: after data\tweak.txt is loaded, and once per game frame.
void tweaks_boot(void);
void tweaks_tick(void);

// Any thread. The entries in registry order; returns the count (0 before the first frame).
int tweaks_snapshot(tweak_info *out, int max);
uint32_t tweaks_generation(void);   // changes when an entry, a value or an override changes

// User overrides in gbwii_tweaks.ini. The guest variable changes at the next game frame.
void tweaks_set(const char *cat, const char *name, float v);   // not saved: call tweaks_save when the edit ends
void tweaks_save(void);
void tweaks_reset(const char *cat, const char *name);   // back to the game value, saved
void tweaks_reset_all(void);
int tweaks_user_count(void);

// Runtime layer over the user overrides, never saved. on = 0 gives the variable back.
void tweaks_force(const char *cat, const char *name, int on, float v);
// The current guest value; 0 if the entry is not registered yet.
int tweaks_get(const char *cat, const char *name, float *v);
int tweaks_is_sim(const char *cat, const char *name);

// Netplay: the overrides that change the simulation, user and forced, in a stable order.
typedef struct { const char *cat, *name; float value; int forced; } tweak_override;
int tweaks_count_sim_overrides(void);
int tweaks_sim_override(int i, tweak_override *out);   // 0 when i is out of range; strings stay until the next call for i

#ifdef __cplusplus
}
#endif
#endif
