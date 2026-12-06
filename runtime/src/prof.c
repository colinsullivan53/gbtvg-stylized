// prof.c: sampling CPU profiler for headless Linux runs (GBWII_PROF=FILE), off by default
// SPDX-License-Identifier: GPL-3.0-or-later
// GBWII_PROF_FROM and GBWII_PROF_TO are retrace numbers. tools/prof_report.py reads FILE.
#if defined(__linux__)
#define _GNU_SOURCE
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

extern uint32_t vi_retrace_count;

#define DEPTH 8
#define MAXS (1u << 20)
typedef struct { uint32_t tid, n; uintptr_t pc[DEPTH]; } sample;
static sample *buf;
static volatile uint32_t nsamp;

static void on_prof(int sig, siginfo_t *si, void *uc)
{
    (void)sig; (void)si;
    uint32_t i = __atomic_fetch_add(&nsamp, 1, __ATOMIC_RELAXED);
    if (i >= MAXS) return;
    sample *s = &buf[i];
    s->tid = (uint32_t)syscall(SYS_gettid);
    s->pc[0] = (uintptr_t)((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP];
    void *bt[DEPTH + 2];
    // backtrace() frames 0 and 1 are this handler and the signal trampoline
    int n = backtrace(bt, DEPTH + 2);
    s->n = 1;
    for (int k = 3; k < n && s->n < DEPTH; k++) s->pc[s->n++] = (uintptr_t)bt[k];
}

static void *prof_thread(void *arg)
{
    const char *path = arg;
    const char *e = getenv("GBWII_PROF_FROM"), *f = getenv("GBWII_PROF_TO");
    uint32_t from = e ? (uint32_t)atoi(e) : 0, to = f ? (uint32_t)atoi(f) : 0xFFFFFFFFu;
    struct timespec ts = { 0, 20000000 };
    while (vi_retrace_count < from) nanosleep(&ts, 0);
    struct itimerval it = { { 0, 1000 }, { 0, 1000 } };
    struct timespec c0, c1;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c0);
    setitimer(ITIMER_PROF, &it, 0);
    fprintf(stderr, "prof: on at retrace %u\n", vi_retrace_count);
    while (vi_retrace_count < to && nsamp < MAXS) nanosleep(&ts, 0);
    memset(&it, 0, sizeof it);
    setitimer(ITIMER_PROF, &it, 0);
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c1);
    // the kernel rounds the 1 ms timer to its tick, so the file keeps the real CPU time
    uint64_t cpu_ns = (uint64_t)(c1.tv_sec - c0.tv_sec) * 1000000000ull + (uint64_t)(c1.tv_nsec - c0.tv_nsec);
    nanosleep(&ts, 0);
    FILE *o = fopen(path, "wb");
    if (!o) return 0;
    // The address of main gives the load base for the symbol map.
    extern int main(int, char **);
    uintptr_t m = (uintptr_t)main;
    uint32_t n = nsamp < MAXS ? nsamp : MAXS;
    fwrite(&m, sizeof m, 1, o);
    fwrite(&n, 4, 1, o);
    fwrite(&cpu_ns, 8, 1, o);
    fwrite(buf, sizeof *buf, n, o);
    fclose(o);
    fprintf(stderr, "prof: %u samples to %s at retrace %u\n", n, path, vi_retrace_count);
    return 0;
}

__attribute__((constructor)) static void prof_init(void)
{
    char *path = getenv("GBWII_PROF");
    if (!path || !*path) return;
    buf = calloc(MAXS, sizeof *buf);
    void *tmp[4];
    backtrace(tmp, 4);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, 0);
    sigset_t ss, old;
    sigemptyset(&ss);
    sigaddset(&ss, SIGPROF);
    pthread_sigmask(SIG_BLOCK, &ss, &old);
    pthread_t t;
    pthread_create(&t, 0, prof_thread, path);
    pthread_detach(t);
    pthread_sigmask(SIG_SETMASK, &old, 0);
}
#endif
