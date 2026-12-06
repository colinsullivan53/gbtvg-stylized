// game_extras.c: the Extras switches as forced tweak values, live only while "Enable extras" is on
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include "settings.h"
#include "game_tweaks.h"
#include "game_extras.h"

const extras_item extras_list[] = {
    { "All unlocks", "Gives all six Options > Unlocks rewards at the end of the next level that you complete.",
      &settings.extras_unlocks, "EndLevel", { "All Unlocks", 0 } },
    { "TV Replay: all levels", "The TV in the Firehouse lists every level, so you can start any level from it.",
      &settings.extras_tv_replay, "TV Replay", { "All Levels Unlocked", 0 } },
    { "Tobin's Spirit Guide: all entries", "Shows all ghost and artifact pages in Tobin's Spirit Guide.",
      &settings.extras_tsg, "TSG Book", { "All Unlocked", 0 } },
    { "Field Guide: all text and images", "Shows the text and the image of every Field Guide entry.",
      &settings.extras_fieldguide, "FieldGuide", { "Unlock Text", "Unlock Image" } },
};
const int extras_count = (int)(sizeof extras_list / sizeof extras_list[0]);

static int state[sizeof extras_list / sizeof extras_list[0]];

int extras_active(void)
{
    int n = 0;
    for (int i = 0; i < extras_count; i++) n += settings.extras && *extras_list[i].flag;
    return n;
}

void extras_tick(void)
{
    for (int i = 0; i < extras_count; i++) {
        int on = settings.extras && *extras_list[i].flag;
        if (on == state[i]) continue;
        state[i] = on;
        for (int k = 0; k < 2 && extras_list[i].name[k]; k++) tweaks_force(extras_list[i].cat, extras_list[i].name[k], on, 1.0f);
        printf("extras: %s %s\n", extras_list[i].label, on ? "on" : "off");
    }
}
