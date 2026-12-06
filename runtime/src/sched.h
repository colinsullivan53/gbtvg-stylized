// sched.h: guest thread records and scheduler entry points
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SCHED_H
#define SCHED_H
#include <pthread.h>
#include <stddef.h>
#include "ppc_ctx.h"

enum { TS_READY = 1, TS_WAIT = 2, TS_DONE = 3 };
#define MAX_THREADS 32

typedef struct gthread {
    ppc_ctx ctx;
    uint32_t ga, entry, wait;
    int prio, suspend, state, started;
    pthread_t host;
    pthread_cond_t cv;
    // Save states: where the host thread waits for the baton, and the top of its stack.
    void *park_jb[5];
    uintptr_t park_lo, stack_top;
} gthread;

// Top of the host stack for save states: just above the frame of the thread's start function.
#define SCHED_STACK_TOP() ((uintptr_t)__builtin_frame_address(0) + 64)

extern gthread threads[MAX_THREADS];
extern int nthreads;
// The thread that holds the baton. Each host thread sets it when it takes the baton.
extern gthread *self;
extern uint64_t sched_idle_ns, sched_switches;

gthread *thread_of(uint32_t ga);
gthread *thread_new(uint32_t ga, uint32_t entry, int prio);
void sched_init_main(uint32_t ga);
void sched_run(void);
void thread_block(uint32_t key);
void thread_wake(uint32_t key);
void thread_preempt(void);
void thread_yield(void);
void thread_exit(uint32_t val) __attribute__((noreturn));
void alarm_set(uint32_t ga, uint64_t fire, uint64_t period, uint32_t handler);
void alarm_cancel(uint32_t ga);
void irq_check(ppc_ctx *ctx, int force);
void irq_enabled_again(ppc_ctx *ctx);
// AX frames only, for host waits on the render thread; nothing when EE is clear or in deterministic mode.
void irq_audio_poll(void);
void vi_tick(ppc_ctx *ctx, uint64_t now);
// Guest time of the next retrace, AX frame or alarm; 0 when none is set.
uint64_t sched_next_event(void);
uint64_t vi_next_event(void);
uint64_t audio_next_event(void);
void sched_dump(void);
void dvd_complete(ppc_ctx *ctx, uint32_t fi, uint32_t result);

// Save states (savestate.c). The baton lock, a wake-up of one thread, and the static scheduler state.
void sched_lock(void);
void sched_unlock(void);
void sched_signal(gthread *t);
int sched_quiet(void);
// Guest threads other than self that could run now; *prio gets the best (lowest) priority of them.
int sched_others_ready(int *prio);
int sched_in_irq(void);
void sched_ss_io(void (*io)(void *p, size_t n));

#endif
