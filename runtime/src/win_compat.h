// win_compat.h: maps the POSIX calls of gfx_soft.c for mingw; build_win.sh force-includes it
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef WIN_COMPAT_H
#define WIN_COMPAT_H
#ifdef _WIN32
#include <direct.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "present.h"
#define mkdir(p, m) _mkdir(p)
#endif
#endif
