// lcore.h: portable launcher logic (ini text edit, gbwii.exe argument builder, host list)
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef LCORE_H
#define LCORE_H
#include <stddef.h>

enum { LC_PLAY, LC_HOST, LC_JOIN, LC_LOCAL };

typedef struct {
    int mode;
    int port;           // host port, or the default for a join address with no port
    char addr[96];      // join address, host or host:port
    char name[40];      // player name, empty for the game default
    char root[1024];    // game folder (UTF-8)
} lc_run;

// Reads [sec] key from ini text. Returns 1 and fills out when found.
int lc_ini_get(const char *text, const char *sec, const char *key, char *out, size_t n);
// Writes text with [sec] key = val set. Other lines stay as they are. Returns the length, or -1 if out is too small.
int lc_ini_set(const char *text, const char *sec, const char *key, const char *val, char *out, size_t n);

// NULL when the value is acceptable, else a message for the user.
const char *lc_check_port(const char *s, int *port);
const char *lc_check_addr(const char *s);
const char *lc_check_name(const char *s);

// Builds the arguments after the exe path. Returns NULL, or an error message.
const char *lc_args(const lc_run *r, char *out, size_t n);
// Log file name for a mode, as the .bat files use.
const char *lc_log_name(int mode);

// Fills line k (0 based) of a hosts text. Returns 1 when it exists.
int lc_hosts_line(const char *text, int k, char *out, size_t n);

#endif
