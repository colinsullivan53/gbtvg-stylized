// prof_hitch.c: samples the guest thread that holds the baton and names the busiest functions in the hitch log
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef _WIN32
#define _GNU_SOURCE 1
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <ucontext.h>
#endif
#include "rt.h"
#include "sched.h"
#include "settings.h"
#include "prof_hitch.h"

struct ppc_tab_ent { uint32_t a; ppc_func f; };
extern const struct ppc_tab_ent ppc_dispatch_tab[];
extern const unsigned ppc_dispatch_count;
ppc_func ppc_lookup(uint32_t addr);

enum { K_RUNTIME = 1, K_SYSTEM = 2, K_COLD = 3 };
typedef struct { uint64_t t; uint32_t fn, from; } sample;
#define NSAMP 32768
static sample ring[NSAMP];
static atomic_uint head;
static uintptr_t lift_lo, lift_hi, exe_lo, exe_hi;
static struct ppc_tab_ent *rev;
static int started;
volatile int sched_napping;

static int rev_cmp(const void *a, const void *b)
{
    uintptr_t x = (uintptr_t)((const struct ppc_tab_ent *)a)->f, y = (uintptr_t)((const struct ppc_tab_ent *)b)->f;
    return x < y ? -1 : x > y;
}

// The guest function that holds guest address a (the table is sorted by guest address).
static uint32_t guest_fn_of(uint32_t a)
{
    unsigned lo = 0, hi = ppc_dispatch_count;
    while (lo < hi) {
        unsigned m = (lo + hi) / 2;
        if (ppc_dispatch_tab[m].a <= a) lo = m + 1; else hi = m;
    }
    return lo ? ppc_dispatch_tab[lo - 1].a : 0;
}

// Lifted chunks link first, then lookup.o, then the runtime: so [lift_lo, ppc_lookup) is lifted code.
static uint32_t fn_of_pc(uintptr_t pc)
{
    if (pc < exe_lo || pc >= exe_hi) return K_SYSTEM;
    if (pc >= lift_hi) return K_RUNTIME;
    if (pc < lift_lo) return K_COLD;
    unsigned lo = 0, hi = ppc_dispatch_count;
    while (lo < hi) {
        unsigned m = (lo + hi) / 2;
        if ((uintptr_t)rev[m].f <= pc) lo = m + 1; else hi = m;
    }
    return lo ? rev[lo - 1].a : K_COLD;
}

static void put(uintptr_t pc, gthread *t)
{
    sample s = { rt_host_ns(), fn_of_pc(pc), 0 };
    if (s.fn < 0x80000000u) s.from = guest_fn_of(t->ctx.lr);
    unsigned h = atomic_load_explicit(&head, memory_order_relaxed);
    ring[h % NSAMP] = s;
    atomic_store_explicit(&head, h + 1, memory_order_release);
}

#ifndef _WIN32
static void on_prof(int sig, siginfo_t *si, void *uc)
{
    (void)sig; (void)si;
    gthread *t = self;
    if (!t || sched_napping || !pthread_equal(t->host, pthread_self())) return;
    put((uintptr_t)((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP], t);
}
#endif

static void *sampler(void *arg)
{
    (void)arg;
    for (;;) {
#ifdef _WIN32
        Sleep(1);
        gthread *t = self;
        if (!settings.profiler || !t || sched_napping) continue;
        HANDLE h = pthread_gethandle(t->host);
        if (!h || SuspendThread(h) == (DWORD)-1) continue;
        CONTEXT c;
        memset(&c, 0, sizeof c);
        c.ContextFlags = CONTEXT_CONTROL;
        if (self == t && GetThreadContext(h, &c)) put((uintptr_t)c.Rip, t);
        ResumeThread(h);
#else
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, 0);
        gthread *t = self;
        if (settings.profiler && t && !sched_napping) pthread_kill(t->host, SIGPROF);
#endif
    }
    return 0;
}

static void start(void)
{
    rev = malloc(sizeof *rev * ppc_dispatch_count);
    memcpy(rev, ppc_dispatch_tab, sizeof *rev * ppc_dispatch_count);
    qsort(rev, ppc_dispatch_count, sizeof *rev, rev_cmp);
    lift_lo = (uintptr_t)rev[0].f;
    lift_hi = (uintptr_t)ppc_lookup;
#ifdef _WIN32
    HMODULE m = GetModuleHandleA(0);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((char *)m + ((IMAGE_DOS_HEADER *)m)->e_lfanew);
    exe_lo = (uintptr_t)m;
    exe_hi = exe_lo + nt->OptionalHeader.SizeOfImage;
#else
    extern char __executable_start[], etext[];
    exe_lo = (uintptr_t)__executable_start;
    exe_hi = (uintptr_t)etext;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, 0);
#endif
    pthread_t th;
    if (pthread_create(&th, 0, sampler, 0)) return;
    pthread_detach(th);
    started = 1;
    printf("prof: sampling the game thread every 1 ms (lifted code %zu KB)\n", (size_t)((lift_hi - lift_lo) >> 10));
}

static void name(char *b, size_t n, uint32_t fn, uint32_t from)
{
    static const char *const kind[] = { "", "runtime", "system", "cold" };
    if (fn >= 0x80000000u) snprintf(b, n, "%08x", fn);
    else if (from) snprintf(b, n, "%s from %08x", kind[fn], from);
    else snprintf(b, n, "%s", kind[fn]);
}

// The busiest functions in the samples from host time t0 to t1.
void prof_report(const char *tag, uint64_t t0, uint64_t t1, int top)
{
    if (!settings.profiler) return;
    if (!started) { start(); return; }
    enum { NB = 1024 };
    static struct { uint32_t fn, from, n; } b[NB];
    memset(b, 0, sizeof b);
    unsigned h = atomic_load_explicit(&head, memory_order_acquire), total = 0;
    for (unsigned i = 0; i < NSAMP && i < h; i++) {
        const sample *s = &ring[(h - 1 - i) % NSAMP];
        if (s->t < t0) break;
        if (s->t > t1) continue;
        total++;
        unsigned k = (s->fn * 2654435761u ^ s->from) % NB;
        for (int p = 0; p < NB; p++, k = (k + 1) % NB)
            if (!b[k].n || (b[k].fn == s->fn && b[k].from == s->from)) { b[k].fn = s->fn; b[k].from = s->from; b[k].n++; break; }
    }
    if (!total) return;
    char line[1024];
    int o = snprintf(line, sizeof line, "prof: %s, %u samples", tag, total);
    for (int r = 0; r < top; r++) {
        int best = -1;
        for (int k = 0; k < NB; k++) if (b[k].n && (best < 0 || b[k].n > b[best].n)) best = k;
        if (best < 0) break;
        char nm[48];
        name(nm, sizeof nm, b[best].fn, b[best].from);
        if (o < (int)sizeof line) o += snprintf(line + o, sizeof line - o, " | %s %.0f%%", nm, 100.0 * b[best].n / total);
        b[best].n = 0;
    }
    printf("%s\n", line);
}
