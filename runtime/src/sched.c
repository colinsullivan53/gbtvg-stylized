// sched.c: guest threads on host threads with one baton, plus the interrupt queue and alarms
// SPDX-License-Identifier: GPL-3.0-or-later
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "rt.h"
#include "prof_hitch.h"
#include "sched.h"
#include "audio.h"
#include "mp_det.h"
#include "savestate.h"
#ifdef _WIN32
#include <windows.h>
#endif

gthread threads[MAX_THREADS];
int nthreads;
gthread *self;
static gthread *cur;
static pthread_mutex_t big = PTHREAD_MUTEX_INITIALIZER;
static int in_irq, need_resched;

gthread *thread_of(uint32_t ga)
{
    for (int i = 0; i < nthreads; i++) if (threads[i].ga == ga) return &threads[i];
    return 0;
}

static void set_guest_state(gthread *t, uint16_t st) { if (t->ga) wr16(t->ga + 0x2C8, st); }

static __thread gthread *tme;

// Waits for the baton with the lock held. A save state load resumes a host thread here (savestate.c).
static __attribute__((noinline)) void park(gthread *me)
{
    if (__builtin_setjmp(me->park_jb)) me = tme;
    me->park_lo = ss_host_sp();
    for (;;) {
        while (cur != me) pthread_cond_wait(&me->cv, &big);
        if (!ss_wake(me)) break;
    }
}

static void *host_main(void *arg)
{
    gthread *t = arg;
    tme = t;
    t->stack_top = SCHED_STACK_TOP();
    pthread_mutex_lock(&big);
    park(t);
    self = t;
    pthread_mutex_unlock(&big);
    wr32(0x800000E4, t->ga);
    ppc_call(&t->ctx, gmem, t->entry);
    thread_exit(t->ctx.r[3]);
    return 0;
}

static void start_host(gthread *t)
{
    pthread_attr_t at;
    pthread_attr_init(&at);
#ifndef _WIN32
    // On Windows the link sets a 512 MB reserve: winpthreads would commit this size instead.
    pthread_attr_setstacksize(&at, 256u << 20);
#endif
    if (pthread_create(&t->host, &at, host_main, t)) rt_fatal(0, "pthread_create failed");
    t->started = 1;
}

static void hand_to(gthread *n, int wait_back)
{
    gthread *me = self;
    sched_switches++;
    pthread_mutex_lock(&big);
    cur = n;
    if (!n->started) start_host(n);
    pthread_cond_signal(&n->cv);
    if (wait_back) park(me);
    if (wait_back) self = me;
    pthread_mutex_unlock(&big);
    if (wait_back) { wr32(0x800000E4, me->ga); set_guest_state(me, 2); }
}

static int runnable(gthread *t) { return t->state == TS_READY && t->suspend <= 0; }

// Highest priority (lowest number) runnable thread; equal priority goes round-robin after self.
static gthread *pick(int skip_self)
{
    gthread *best = 0;
    int si = self ? (int)(self - threads) : 0;
    for (int k = 1; k <= nthreads; k++) {
        gthread *t = &threads[(si + k) % nthreads];
        if (!runnable(t) || (skip_self && t == self)) continue;
        if (!best || t->prio < best->prio) best = t;
    }
    return best;
}

uint64_t sched_idle_ns, sched_switches;
static uint64_t idle_since;

// winpthreads nanosleep rounds 200 us down to Sleep(0), which returns at once
int dvd_idle_wait(void);
int dvd_busy(void);

static void nap(void)
{
    if (mp_det) {
        // nothing scheduled: let 1 ms of guest time pass
        uint64_t e = sched_next_event();
        mp_det_skip_to(e ? e : rt_ticks() + 60750);
        return;
    }
    if (dvd_idle_wait()) return;
#ifdef _WIN32
    Sleep(1);
#else
    struct timespec ts = { 0, 200000 };
    nanosleep(&ts, 0);
#endif
}

void sched_run(void)
{
    for (;;) {
        gthread *n = pick(0);
        if (n == self) return;
        if (n) { idle_since = 0; hand_to(n, 1); if (runnable(self)) return; continue; }
        irq_check(&self->ctx, 1);
        if (pick(0)) { idle_since = 0; continue; }
        ss_poll();
        uint64_t t0 = rt_host_ns();
        if (!idle_since) idle_since = t0;
        sched_napping = 1;
        nap();
        sched_napping = 0;
        sched_idle_ns += rt_host_ns() - t0;
        if (rt_host_ns() - idle_since > 10000000000ull && !dvd_busy()) { sched_dump(); rt_fatal(&self->ctx, "all guest threads blocked for 10 s"); }
    }
}

void sched_dump(void)
{
    static const char *sn[] = { "?", "ready", "wait", "done" };
    for (int i = 0; i < nthreads; i++) {
        gthread *t = &threads[i];
        fprintf(stderr, "thread %d guest %08x entry %08x prio %d suspend %d %s key %08x lr %08x%s\n", i, t->ga, t->entry,
                t->prio, t->suspend, sn[t->state], t->wait, t->ctx.lr, t == self ? " (self)" : "");
    }
}

void thread_block(uint32_t key)
{
    self->state = TS_WAIT;
    self->wait = key;
    set_guest_state(self, 4);
    sched_run();
}

void thread_wake(uint32_t key)
{
    int pre = 0;
    for (int i = 0; i < nthreads; i++) {
        gthread *t = &threads[i];
        if (t->state == TS_WAIT && t->wait == key) {
            t->state = TS_READY;
            t->wait = 0;
            set_guest_state(t, 1);
            if (runnable(t) && t->prio < self->prio) pre = 1;
        }
    }
    if (pre) thread_preempt();
}

void thread_preempt(void)
{
    if (in_irq) { need_resched = 1; return; }
    sched_run();
}

void thread_yield(void)
{
    gthread *n = pick(1);
    if (n && n->prio <= self->prio) hand_to(n, 1);
}

void thread_exit(uint32_t val)
{
    gthread *me = self;
    me->state = TS_DONE;
    if (me->ga) { wr32(me->ga + 0x2D8, val); set_guest_state(me, 8); }
    thread_wake(me->ga + 0x2E8);
    for (;;) {
        gthread *n = pick(0);
        if (n) { hand_to(n, 0); pthread_exit(0); }
        irq_check(&me->ctx, 1);
        nap();
    }
}

gthread *thread_new(uint32_t ga, uint32_t entry, int prio)
{
    if (nthreads >= MAX_THREADS) rt_fatal(0, "too many guest threads");
    gthread *t = &threads[nthreads++];
    memset(t, 0, sizeof *t);
    pthread_cond_init(&t->cv, 0);
    t->ga = ga;
    t->entry = entry;
    t->prio = prio;
    t->state = TS_READY;
    return t;
}

void sched_init_main(uint32_t ga)
{
    gthread *t = thread_new(ga, 0, 16);
    t->started = 1;
    t->host = pthread_self();
    tme = t;
    self = cur = t;
}

void sched_lock(void) { pthread_mutex_lock(&big); }
void sched_unlock(void) { pthread_mutex_unlock(&big); }
void sched_signal(gthread *t) { pthread_cond_signal(&t->cv); }

// Interrupt-context work: posted callbacks (DVD, GX) and alarms.
typedef struct { uint32_t fn, a0, a1, ctx; } irq_ent;
static irq_ent irq_q[256];
static unsigned irq_head, irq_tail;

// The GX worker posts from its own host thread, so the queue has a lock.
static pthread_mutex_t irq_mx = PTHREAD_MUTEX_INITIALIZER;

void irq_post(uint32_t fn, uint32_t a0, uint32_t a1)
{
    pthread_mutex_lock(&irq_mx);
    if (irq_tail - irq_head >= 256) rt_fatal(0, "irq queue full");
    irq_q[irq_tail++ % 256] = (irq_ent){ fn, a0, a1, 0 };
    pthread_mutex_unlock(&irq_mx);
}

void irq_post_ctx(uint32_t fn, uint32_t a0)
{
    pthread_mutex_lock(&irq_mx);
    if (irq_tail - irq_head >= 256) rt_fatal(0, "irq queue full");
    irq_q[irq_tail++ % 256] = (irq_ent){ fn, a0, 0, 1 };
    pthread_mutex_unlock(&irq_mx);
}

typedef struct { uint32_t ga, handler; uint64_t fire, period; int live; } alarm_t;
static alarm_t alarms[128];

void alarm_set(uint32_t ga, uint64_t fire, uint64_t period, uint32_t handler)
{
    int free_i = -1;
    for (int i = 0; i < 128; i++) {
        if (alarms[i].live && alarms[i].ga == ga) { free_i = i; break; }
        if (!alarms[i].live && free_i < 0) free_i = i;
    }
    if (free_i < 0) rt_fatal(0, "too many alarms");
    alarms[free_i] = (alarm_t){ ga, handler, fire, period, 1 };
    wr32(ga, handler);
}

void alarm_cancel(uint32_t ga)
{
    for (int i = 0; i < 128; i++) if (alarms[i].live && alarms[i].ga == ga) alarms[i].live = 0;
}

uint64_t sched_next_event(void)
{
    uint64_t t = vi_next_event(), a = audio_next_event();
    if (a && (!t || a < t)) t = a;
    for (int i = 0; i < 128; i++) if (alarms[i].live && (!t || alarms[i].fire < t)) t = alarms[i].fire;
    return t;
}

static int irq_missed;

// Run pending interrupt work. force = run even with the current thread's EE bit clear (idle loop).
void irq_check(ppc_ctx *ctx, int force)
{
    if (in_irq) return;
    if (!force && !(ctx->msr & 0x8000)) { irq_missed = 1; return; }
    in_irq = 1;
    irq_missed = 0;
    uint64_t now = rt_ticks();
    vi_tick(ctx, now);
    audio_tick(ctx, now);
    for (int i = 0; i < 128; i++) {
        alarm_t *a = &alarms[i];
        if (!a->live || a->fire > now) continue;
        if (a->period) { while (a->fire <= now) a->fire += a->period; }
        else a->live = 0;
        guest_call(ctx, a->handler, a->ga, self->ga);
    }
    while (irq_head != irq_tail) {
        pthread_mutex_lock(&irq_mx);
        irq_ent e = irq_q[irq_head++ % 256];
        pthread_mutex_unlock(&irq_mx);
        if (e.ctx) e.a1 = rd32(0x800000E4);
        if (e.fn == 0) dvd_complete(ctx, e.a0, e.a1);
        else guest_call(ctx, e.fn, e.a0, e.a1);
    }
    in_irq = 0;
    if (need_resched) { need_resched = 0; sched_run(); }
}

// No interrupt work runs or waits: a save state can capture the scheduler.
int sched_others_ready(int *prio)
{
    int n = 0;
    *prio = 99;
    for (int i = 0; i < nthreads; i++) {
        gthread *t = &threads[i];
        if (t == self || !runnable(t)) continue;
        n++;
        if (t->prio < *prio) *prio = t->prio;
    }
    return n;
}

int sched_in_irq(void) { return in_irq; }
int sched_quiet(void) { return !in_irq && irq_head == irq_tail && !dvd_busy(); }

void sched_ss_io(void (*io)(void *p, size_t n))
{
    int ci = cur ? (int)(cur - threads) : -1;
    io(&ci, sizeof ci);
    cur = ci >= 0 ? &threads[ci] : 0;
    pthread_mutex_lock(&irq_mx);
    io(irq_q, sizeof irq_q);
    io(&irq_head, sizeof irq_head);
    io(&irq_tail, sizeof irq_tail);
    pthread_mutex_unlock(&irq_mx);
    io(alarms, sizeof alarms);
    io(&in_irq, sizeof in_irq);
    io(&need_resched, sizeof need_resched);
    io(&irq_missed, sizeof irq_missed);
    idle_since = 0;
}

// EE set again: run what a poll skipped or what was posted meanwhile. Later work waits for the next poll.
void irq_enabled_again(ppc_ctx *ctx)
{
    if (irq_missed || irq_head != irq_tail) irq_check(ctx, 0);
}

// The other interrupt sources wait for the next poll: their callbacks can call GX, which is busy here.
void irq_audio_poll(void)
{
    if (mp_det || in_irq || !self || !(self->ctx.msr & 0x8000)) return;
    in_irq = 1;
    audio_tick(&self->ctx, rt_ticks());
    in_irq = 0;
}

// Call guest code from the runtime with a fresh frame; the caller's registers survive.
// The copy stays on the host stack, so a save state holds it.
void guest_call(ppc_ctx *ctx, uint32_t fn, uint32_t a0, uint32_t a1)
{
    ppc_ctx save, *s = &save;
    memcpy(s, ctx, sizeof *s);
    uint32_t sp = (ctx->r[1] - 0x400) & ~0xFu;
    wr32(sp, ctx->r[1]);
    ctx->r[1] = sp;
    ctx->r[3] = a0;
    ctx->r[4] = a1;
    ctx->lr = 0;
    ppc_call(ctx, gmem, fn);
    memcpy(ctx, s, sizeof *s);
}
