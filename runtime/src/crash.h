// crash.h: crash report folder (crash/<date_time>/ next to the exe) on any fatal error
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CRASH_H
#define CRASH_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct ppc_ctx;

// main.c, after the settings load: signal handlers (Linux) or the unhandled exception filter (Windows).
void crash_init(void);
// Writes the report folder once. ctx is the guest context of the fault, or NULL.
void crash_report(const char *reason, const struct ppc_ctx *ctx);
// One record per input poll (guest thread): the recent inputs of the report.
void crash_note_input(uint32_t hold, const float stick[2], const float pos[2], int key);

#ifdef __cplusplus
}
#endif
#endif
