// game_extras.h: the Extras tab: unlocks that the game keeps behind its own tweak switches
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GAME_EXTRAS_H
#define GAME_EXTRAS_H
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *label, *help;   // menu text
    int *flag;                  // field of settings
    const char *cat, *name[2];  // the tweak variables it sets to 1
} extras_item;

extern const extras_item extras_list[];
extern const int extras_count;

// Guest thread, once per game frame: sets or gives back the tweak variables. They change the simulation.
void extras_tick(void);
int extras_active(void);    // items in effect now (0 while the master switch is off)

#ifdef __cplusplus
}
#endif
#endif
