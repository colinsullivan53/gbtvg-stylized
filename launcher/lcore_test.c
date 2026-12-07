// lcore_test.c: unit tests of lcore.c, built natively
// SPDX-License-Identifier: GPL-3.0-or-later
#include "lcore.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define STREQ(a, b) do { if (strcmp((a), (b))) { printf("FAIL line %d: \"%s\" != \"%s\"\n", __LINE__, (a), (b)); fails++; } } while (0)

int main(void)
{
    const char *ini = "# head\n[graphics]\nscale = 2\nfullscreen = 1 ; c\n\n[controls]\nbeam_aim = auto\n\n[game]\nfov = 76.000";
    char o[1024], v[64];
    CHECK(lc_ini_get(ini, "graphics", "scale", v, sizeof v) && !strcmp(v, "2"));
    CHECK(lc_ini_get(ini, "GRAPHICS", "Fullscreen", v, sizeof v) && !strcmp(v, "1"));
    CHECK(!lc_ini_get(ini, "controls", "scale", v, sizeof v));
    CHECK(lc_ini_get(ini, "game", "fov", v, sizeof v) && !strcmp(v, "76.000"));

    CHECK(lc_ini_set(ini, "graphics", "scale", "4", o, sizeof o) > 0);
    CHECK(lc_ini_get(o, "graphics", "scale", v, sizeof v) && !strcmp(v, "4"));
    CHECK(lc_ini_get(o, "graphics", "fullscreen", v, sizeof v) && !strcmp(v, "1"));
    CHECK(strstr(o, "# head\n") == o);
    CHECK(lc_ini_set(ini, "graphics", "post_aa", "smaa", o, sizeof o) > 0);
    CHECK(lc_ini_get(o, "graphics", "post_aa", v, sizeof v) && !strcmp(v, "smaa"));
    CHECK(strstr(o, "post_aa") < strstr(o, "[controls]"));   // lands inside its own section
    CHECK(lc_ini_get(o, "controls", "beam_aim", v, sizeof v) && !strcmp(v, "auto"));
    CHECK(lc_ini_set(ini, "game", "language", "fr", o, sizeof o) > 0);
    CHECK(lc_ini_get(o, "game", "language", v, sizeof v) && !strcmp(v, "fr"));
    CHECK(lc_ini_get(o, "game", "fov", v, sizeof v) && !strcmp(v, "76.000"));
    CHECK(lc_ini_set(ini, "new", "a", "b", o, sizeof o) > 0);
    CHECK(lc_ini_get(o, "new", "a", v, sizeof v) && !strcmp(v, "b"));
    CHECK(lc_ini_set("", "s", "k", "1", o, sizeof o) > 0);
    STREQ(o, "[s]\nk = 1\n");
    CHECK(lc_ini_set("[s]\nk = 1\nk = 2\n", "s", "k", "3", o, sizeof o) > 0);
    STREQ(o, "[s]\nk = 3\n");
    CHECK(lc_ini_set(ini, "graphics", "scale", "4", o, 10) == -1);
    char o2[1024];
    lc_ini_set(ini, "graphics", "scale", "4", o, sizeof o);
    lc_ini_set(o, "graphics", "scale", "2", o2, sizeof o2);
    CHECK(lc_ini_get(o2, "graphics", "scale", v, sizeof v) && !strcmp(v, "2"));

    int port = 0;
    CHECK(!lc_check_port("27015", &port) && port == 27015);
    CHECK(lc_check_port("0", NULL) && lc_check_port("65536", NULL) && lc_check_port("", NULL) && lc_check_port("12a", NULL));
    CHECK(!lc_check_addr("203.0.113.5:27015") && !lc_check_addr("host-1.example.com"));
    CHECK(lc_check_addr("") && lc_check_addr("a b") && lc_check_addr("a\"b") && lc_check_addr("a&b"));
    CHECK(!lc_check_name("") && !lc_check_name("Ray S_1") && lc_check_name("a\"b") && lc_check_name("a&b"));

    char a[512];
    lc_run r = { LC_PLAY, 27015, "", "", "C:\\gb" };
    CHECK(!lc_args(&r, a, sizeof a));
    STREQ(a, "--root \"C:\\gb\"");
    r.mode = LC_HOST; strcpy(r.name, "Ray");
    CHECK(!lc_args(&r, a, sizeof a));
    STREQ(a, "--root \"C:\\gb\" --lobby --host 27015 --name \"Ray\"");
    r.mode = LC_JOIN; r.name[0] = 0; strcpy(r.addr, "1.2.3.4");
    CHECK(!lc_args(&r, a, sizeof a));
    STREQ(a, "--root \"C:\\gb\" --lobby --join 1.2.3.4:27015");
    strcpy(r.addr, "1.2.3.4:9");
    CHECK(!lc_args(&r, a, sizeof a));
    STREQ(a, "--root \"C:\\gb\" --lobby --join 1.2.3.4:9");
    strcpy(r.addr, "x y");
    CHECK(lc_args(&r, a, sizeof a));
    r.mode = LC_LOCAL;
    CHECK(!lc_args(&r, a, sizeof a));
    STREQ(a, "--root \"C:\\gb\" --local-coop");
    strcpy(r.name, "a\" --evil");
    CHECK(lc_args(&r, a, sizeof a));
    r.name[0] = 0; strcpy(r.root, "C:\\a\"b");
    CHECK(lc_args(&r, a, sizeof a));
    strcpy(r.root, "C:\\gb");
    CHECK(lc_args(&r, a, 10));
    r.mode = LC_HOST; r.port = 0;
    CHECK(lc_args(&r, a, sizeof a));
    STREQ(lc_log_name(LC_HOST), "gbwii_host.log");

    char h[512] = "1.1.1.1:1\n127.0.0.1:27015\r\n\n", l[96];
    CHECK(lc_hosts_line(h, 0, l, sizeof l) && !strcmp(l, "1.1.1.1:1"));
    CHECK(lc_hosts_line(h, 1, l, sizeof l) && !strcmp(l, "127.0.0.1:27015") && !lc_hosts_line(h, 2, l, sizeof l));

    printf(fails ? "lcore_test: %d FAILED\n" : "lcore_test: all passed\n", fails);
    return fails != 0;
}
