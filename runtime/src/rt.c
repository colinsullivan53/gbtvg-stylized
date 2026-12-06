// rt.c: runtime hooks for lifted code: interrupt poll, indirect calls, faults, timebase, call trace
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include "rt.h"
#include "sched.h"
#include "mp_det.h"
#include "savestate.h"
#include "crash.h"

struct ppc_tab_ent { uint32_t a; ppc_func f; };
extern const struct ppc_tab_ent ppc_dispatch_tab[];
extern const unsigned ppc_dispatch_count;

unsigned long ppc_fault_count;
int rt_trace_print;
uint64_t rt_calls;

// Host function address to guest address, sorted by host address.
static struct ppc_tab_ent *rev;
static unsigned rev_n;

static int rev_cmp(const void *a, const void *b)
{
    uintptr_t x = (uintptr_t)((const struct ppc_tab_ent *)a)->f, y = (uintptr_t)((const struct ppc_tab_ent *)b)->f;
    return x < y ? -1 : x > y;
}

void rt_init_trace(void)
{
    rev = malloc(sizeof *rev * ppc_dispatch_count);
    memcpy(rev, ppc_dispatch_tab, sizeof *rev * ppc_dispatch_count);
    rev_n = ppc_dispatch_count;
    qsort(rev, rev_n, sizeof *rev, rev_cmp);
}

uint32_t rt_guest_of(void *fn)
{
    unsigned lo = 0, hi = rev_n;
    while (lo < hi) {
        unsigned m = (lo + hi) / 2;
        if ((void *)rev[m].f == fn) return rev[m].a;
        if ((uintptr_t)rev[m].f < (uintptr_t)fn) lo = m + 1; else hi = m;
    }
    return 0;
}

// Lifted entries and HLE entries count down this budget. Plain globals: one guest thread runs at a time.
// rt_calls counts lifted entries only, and it is late by up to POLL_N.
#define POLL_N 20000
int32_t ppc_poll_budget = POLL_N;
static uint32_t hle_since;
static uint64_t entries_done;

// OSThread stack end (+0x308). A runaway recursion would otherwise go on over .bss and fail far away.
// The main thread's record is never filled here: its stack is 0x8076EC90 (DOL bss end) to 0x8077EC90.
static void stack_check(void)
{
    uint32_t ga = self->ga, end = ga ? rd32(ga + 0x308) : 0, sp = self->ctx.r[1];
    if (ga == 0x80746E58u && !end) end = 0x8076EC90u;
    if (!end || ((end >> 28) != 8 && (end >> 28) != 9)) return;
    if (sp < end && end - sp < 0x01000000u)
        rt_fatal(&self->ctx, "guest stack overflow: r1 %08x is below the stack end %08x of thread %08x", sp, end, ga);
}

void ppc_poll(ppc_ctx *ctx, uint8_t *mem)
{
    (void)ctx; (void)mem;
    entries_done += (uint64_t)(POLL_N - ppc_poll_budget);
    rt_calls += (uint64_t)(POLL_N - ppc_poll_budget) - hle_since;
    ppc_poll_budget = POLL_N;
    hle_since = 0;
    // Interrupts can land at any function entry, as on hardware.
    if (self) { stack_check(); irq_check(&self->ctx, 0); ss_poll(); }
    if (mp_det) mp_det_pace();
}

// Save states: the poll budget and the entry counts, which the deterministic clock reads.
void rt_ss_io(void (*io)(void *p, size_t n))
{
    io(&ppc_poll_budget, sizeof ppc_poll_budget);
    io(&hle_since, sizeof hle_since);
    io(&entries_done, sizeof entries_done);
    io(&rt_calls, sizeof rt_calls);
}

// Recent HLE entries of all guest threads, for crash reports.
#define RING_MAX 256
static uint32_t hle_ring[RING_MAX];
static unsigned hle_pos;

// The last n HLE entries, oldest first, for the crash report.
unsigned rt_hle_recent(uint32_t *out, unsigned n)
{
    if (n > RING_MAX) n = RING_MAX;
    for (unsigned k = 0; k < n; k++) out[k] = hle_ring[(hle_pos - n + k) % RING_MAX];
    return n;
}

// DEBUG=1 builds: per host thread, a shadow call stack and a ring of recent entries, from -finstrument-functions.
#define SHADOW_MAX 4096
typedef struct { void *shadow[SHADOW_MAX]; int depth; uint32_t ring[RING_MAX]; unsigned ring_pos; int reg; } tstate;
static __thread tstate ts;
static tstate *all_ts[64];
static int n_ts, rt_instrumented;

static void ts_register(void)
{
    ts.reg = 1;
    rt_instrumented = 1;
    if (n_ts < 64) all_ts[__atomic_fetch_add(&n_ts, 1, __ATOMIC_SEQ_CST)] = &ts;
}

void rt_trace_guest(uint32_t a)
{
    hle_ring[hle_pos++ % RING_MAX] = a;
    hle_since++;
    if (rt_instrumented) {
        if (!ts.reg) ts_register();
        ts.ring[ts.ring_pos++ % RING_MAX] = a;
    }
    if (rt_trace_print) fprintf(stderr, "T %*s%08x hle\n", rt_instrumented ? (ts.depth > 40 ? 40 : ts.depth) : 0, "", a);
    if (--ppc_poll_budget < 0) ppc_poll(0, gmem);
}

// Watched functions print their entry with r3..r5; a string at r3 or r4 is shown.
static void *watch_fn[16];
static uint32_t watch_ga[16];
static int n_watch;
unsigned long rt_watch_limit = 50;

void rt_watch(uint32_t ga)
{
#ifndef RT_DEBUG
    fprintf(stderr, "--watch %08x: needs a DEBUG=1 build\n", ga);
#endif
    ppc_func f = ppc_lookup(ga);
    if (f && n_watch < 16) { watch_fn[n_watch] = (void *)f; watch_ga[n_watch++] = ga; }
}

static void str_at(char *out, uint32_t a)
{
    int i = 0;
    out[0] = 0;
    if ((a >> 28) != 8 && (a >> 28) != 9) return;
    for (; i < 79; i++) { uint8_t c = rd8(a + i); if (c < 32 || c > 126) break; out[i] = (char)c; }
    out[i < 3 ? 0 : i] = 0;
}

static unsigned long watch_count[16];

void rt_watch_report(void)
{
    for (int i = 0; i < n_watch; i++) fprintf(stderr, "watch %08x entered %lu times\n", watch_ga[i], watch_count[i]);
}

static void watch_hit(int i)
{
    static unsigned long hits;
    watch_count[i]++;
    if (hits++ >= rt_watch_limit) return;
    ppc_ctx *c = &self->ctx;
    char s3[80], s4[80];
    str_at(s3, c->r[3]);
    str_at(s4, c->r[4]);
    printf("watch %08x r3 %08x r4 %08x r5 %08x lr %08x %s%s%s\n", watch_ga[i], c->r[3], c->r[4], c->r[5], c->lr,
           s3[0] ? "r3=\"" : "", s3, s3[0] ? "\" " : "");
    if (s4[0]) printf("  r4=\"%s\"\n", s4);
}

// Called only by chunks built with -finstrument-functions (DEBUG=1). Those chunks have no PPC_POLL.
__attribute__((no_instrument_function)) void __cyg_profile_func_enter(void *fn, void *site)
{
    (void)site;
    for (int i = 0; i < n_watch; i++) if (watch_fn[i] == fn && self) watch_hit(i);
    if (!ts.reg) ts_register();
    if (ts.depth < SHADOW_MAX) ts.shadow[ts.depth] = fn;
    ts.depth++;
    ts.ring[ts.ring_pos++ % RING_MAX] = (uint32_t)(uintptr_t)fn | 1u;
    if (rt_trace_print) fprintf(stderr, "T %*s%08x\n", ts.depth > 40 ? 40 : ts.depth, "", rt_guest_of(fn));
    if (--ppc_poll_budget < 0) ppc_poll(0, gmem);
}

__attribute__((no_instrument_function)) void __cyg_profile_func_exit(void *fn, void *site)
{
    (void)fn; (void)site;
    ts.depth--;
}

// Ring entries hold either a guest address or the low 32 bits of a host pointer tagged with bit 0.
static uint32_t ring_resolve(uint32_t v)
{
    if (!(v & 1)) return v;
    for (unsigned i = 0; i < rev_n; i++)
        if (((uint32_t)(uintptr_t)rev[i].f | 1u) == v) return rev[i].a;
    return 0;
}

static void dump_one(tstate *t, int k)
{
    fprintf(stderr, "host thread %d: guest call stack (innermost last):\n", k);
    int d = t->depth < SHADOW_MAX ? t->depth : SHADOW_MAX;
    for (int i = d > 40 ? d - 40 : 0; i < d; i++) fprintf(stderr, "  %3d %08x\n", i, rt_guest_of(t->shadow[i]));
    fprintf(stderr, "  last entries:");
    unsigned pos = t->ring_pos;
    for (unsigned k = 48; k > 0; k--) fprintf(stderr, " %08x", ring_resolve(t->ring[(pos - k) % RING_MAX]));
    fprintf(stderr, "\n");
}

static int stack_ok(uint32_t a)
{
    if ((a >> 28) == 8) return PPC_PHYS(a) < 0x01800000u;
    return (a >> 28) == 9 && PPC_PHYS(a) - 0x10000000u < 0x04000000u;
}

// Guest frames hold the back chain at 0(r1) and the caller's saved LR at 4 of the frame above.
static void dump_back_chain(ppc_ctx *c)
{
    fprintf(stderr, "guest back chain (innermost first): lr %08x", c->lr);
    uint32_t sp = c->r[1];
    for (int i = 0; i < 32; i++) {
        if (!stack_ok(sp) || (sp & 7)) break;
        uint32_t up = rd32(sp);
        if (up <= sp || !stack_ok(up)) break;
        fprintf(stderr, " %08x", rd32(up + 4));
        sp = up;
    }
    fprintf(stderr, "\n");
}

void rt_dump_trace(void)
{
    if (self) dump_back_chain(&self->ctx);
    fprintf(stderr, "last HLE entries:");
    for (unsigned k = 32; k > 0; k--) fprintf(stderr, " %08x", hle_ring[(hle_pos - k) % RING_MAX]);
    fprintf(stderr, "\n");
    if (ts.reg) dump_one(&ts, -1);
    for (int i = 0; i < n_ts; i++) if (all_ts[i] != &ts) dump_one(all_ts[i], i);
}

void rt_fatal(ppc_ctx *ctx, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FATAL: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    if (ctx) fprintf(stderr, "lr %08x r1 %08x r3 %08x r4 %08x r5 %08x\n", ctx->lr, ctx->r[1], ctx->r[3], ctx->r[4], ctx->r[5]);
    rt_dump_trace();
    fflush(stdout);
    char msg[300];
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    crash_report(msg, ctx);
    exit(2);
}

void ppc_call(ppc_ctx *ctx, uint8_t *mem, uint32_t target)
{
    ppc_func f = ppc_lookup(target);
    if (f) { f(ctx, mem); return; }
    ppc_dispatch_fault(ctx, mem, target);
}

void ppc_dispatch_fault(ppc_ctx *ctx, uint8_t *mem, uint32_t target)
{
    (void)mem;
    rt_fatal(ctx, "indirect call to unlifted %08x from %08x", target, ctx->lr - 4);
}

void ppc_unknown(ppc_ctx *ctx, uint8_t *mem, uint32_t pc, uint32_t word)
{
    (void)mem;
    rt_fatal(ctx, "unknown instruction %08x at %08x", word, pc);
}

void ppc_trap(ppc_ctx *ctx, uint8_t *mem, uint32_t pc) { (void)mem; rt_fatal(ctx, "trap at %08x", pc); }
void ppc_rfi(ppc_ctx *ctx, uint8_t *mem, uint32_t pc) { (void)mem; rt_fatal(ctx, "rfi at %08x", pc); }

// The three sc sites are cache syncs in DCFlushRange, DCStoreRange and PPCSync.
void ppc_syscall(ppc_ctx *ctx, uint8_t *mem, uint32_t pc) { (void)ctx; (void)mem; (void)pc; }

void ppc_dcbz_l(ppc_ctx *ctx, uint8_t *mem, uint32_t ea) { (void)ctx; ppc_dcbz(mem, ea); }

static struct timespec t0;
unsigned rt_speed = 1;
// Added to the timebase. A save state load sets it so guest time goes on from the saved time.
int64_t rt_tick_adj;

void rt_clock_init(void) { clock_gettime(CLOCK_MONOTONIC, &t0); mp_det_init(); }

uint64_t rt_host_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

// Timebase runs at bus/4 = 60.75 MHz.
// Deterministic mode: one entry is mp_det_k ticks, plus the time skipped while all threads waited.
uint64_t rt_ticks(void)
{
    if (mp_det) return RT_TB_START + (entries_done + (uint64_t)(POLL_N - ppc_poll_budget)) * mp_det_k + mp_det_skipped + (uint64_t)rt_tick_adj;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    uint64_t ns = (uint64_t)(t.tv_sec - t0.tv_sec) * 1000000000ull + (uint64_t)(t.tv_nsec - t0.tv_nsec);
    // 60.75 MHz / 1 GHz = 243 / 4000. At --speed 16 the product fits 64 bits for 54 days.
    return ns * rt_speed * 243u / 4000u + RT_TB_START + (uint64_t)rt_tick_adj;
}

uint64_t ppc_timebase(ppc_ctx *ctx) { (void)ctx; return rt_ticks(); }

// Log a name once per address.
void rt_once(uint32_t addr, const char *what)
{
    static uint32_t seen[4096];
    static unsigned n;
    for (unsigned i = 0; i < n; i++) if (seen[i] == addr) return;
    if (n < 4096) seen[n++] = addr;
    fprintf(stderr, "[once] %08x %s\n", addr, what);
}

// Folder of the running executable with '/' separators. Returns 0 on success.
int rt_exe_dir(char *out, size_t n)
{
#ifdef _WIN32
    DWORD k = GetModuleFileNameA(NULL, out, (DWORD)n);
    if (!k || k >= n) return -1;
    for (char *p = out; *p; p++) if (*p == '\\') *p = '/';
#else
    ssize_t k = readlink("/proc/self/exe", out, n - 1);
    if (k <= 0) return -1;
    out[k] = 0;
#endif
    char *s = strrchr(out, '/');
    if (!s) return -1;
    *s = 0;
    return 0;
}
