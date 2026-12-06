// savestate.h: save states of the running game in host memory (quick slot and slots 1..4)
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SAVESTATE_H
#define SAVESTATE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SS_SLOTS 5          // 0 is the quick slot (F5 save, F7 load; F9 is photo mode), 1..4 are the menu slots

struct gthread;

// Called by the baton holder at points where a save or a load can run (ppc_poll, idle loop).
extern volatile int ss_req;
void ss_poll_slow(void);
static inline void ss_poll(void) { if (ss_req) ss_poll_slow(); }
// A parked thread got the baton: resumes it at its saved point when a load is pending. Else 0.
int ss_wake(struct gthread *t);
// Any thread: asks for a save or a load at the next safe point. Returns 0 when save states are off.
int ss_request_save(int slot);
int ss_request_load(int slot);
// Host key edges from the input poll (input.c).
void ss_input_key(int key);
int ss_enabled(void);
int ss_slot_used(int slot);
// Last result for the menu, e.g. "Saved slot 2".
const char *ss_status(void);

#if defined(__x86_64__)
static inline uintptr_t ss_host_sp(void)
{
    uintptr_t sp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
    return sp;
}
#else
#error "save states read the x86-64 stack pointer"
#endif

#ifdef __cplusplus
}
#endif
#endif
