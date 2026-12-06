// prof_hitch.h: game thread sampling profiler ([debug] profiler), reported with the hitch log
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PROF_HITCH_H
#define PROF_HITCH_H
#include <stdint.h>

// Set by the scheduler while no guest thread has work, so idle time is not sampled.
extern volatile int sched_napping;
// One "prof:" line with the top busiest functions sampled between host times t0 and t1 (ns).
void prof_report(const char *tag, uint64_t t0, uint64_t t1, int top);

#endif
