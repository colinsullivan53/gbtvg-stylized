// savestate.c: save states in host memory: guest RAM, guest threads with their host stacks, runtime state
// SPDX-License-Identifier: GPL-3.0-or-later
// Design and limits: SAVESTATE section of README.md. Only the baton holder runs here, at a safe point.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <malloc.h>
#else
#include <alloca.h>
#endif
#include "rt.h"
#include "sched.h"
#include "settings.h"
#include "gfx.h"
#include "input_host.h"
#include "mp_det.h"
#include "mp_session.h"
#include "savestate.h"
#include "crash.h"
#include "../../gx/gx_internal.h"

#define MEM1 0x01800000u
#define MEM2 0x04000000u
#define MEM2_BASE 0x10000000u
#define STACK_MAX (64u << 20)

// Other runtime files: the state they keep outside guest RAM.
void rt_ss_io(void (*io)(void *p, size_t n));
extern int64_t rt_tick_adj;
void *mmio_ss_io(void (*io)(void *p, size_t n));
void vi_set_next_event(uint64_t t);
void audio_set_next_event(uint64_t t);
extern uint32_t vi_xfb;
extern unsigned gfx_dump_from;

// Test mode: PNGs of the next 3 frames, so the frames after the save and after the load can be compared.
static void test_dump_next(void)
{
    gfx_dump_every = 1;
    gfx_dump_from = (unsigned)gfx_xfb_copies + 1;
    gfx_dump_max = (unsigned)gfx_dumped + 3;
}

typedef struct {
    void *jb[5];
    uintptr_t lo;
    size_t len;
    uint8_t *data;
    int big;        // 1: the jump target expects the baton lock held (a park point)
} ss_img;

typedef struct {
    uint32_t ga, entry, wait;
    int prio, suspend, state, started;
} ss_thr;

typedef struct {
    int used, nthreads, self_i, had_gx;
    uint8_t *ram;
    uint8_t *blob;
    size_t blob_n, blob_cap;
    ss_thr th[MAX_THREADS];
    ppc_ctx ctx[MAX_THREADS];
    ss_img img[MAX_THREADS];
    uint64_t ticks, det_skipped, vi_next, audio_next, hash;
    uint32_t retrace, xfb;
} ss_slot;

volatile int ss_req;
static int pending_op;          // 0, or 1 + slot (save), or 0x10 + 1 + slot (load)
static ss_slot *slots[SS_SLOTS];
static ss_img *pend[MAX_THREADS];
static char status[200];
static int test_on, test_save_at = -1, test_load_at = -1, test_saved, test_loaded, last_slot;
static uint32_t test_next;

static uint64_t ram_hash(void)
{
    uint64_t h[MP_HASH_BLOCKS], r = 0;
    mp_hash_ram(h);
    for (int i = 0; i < MP_HASH_BLOCKS; i++) r = (r ^ h[i]) * 0x100000001B3ull;
    return r;
}

static void say(const char *fmt, int a, int b)
{
    snprintf(status, sizeof status, fmt, a, b);
    printf("savestate: %s\n", status);
}

const char *ss_status(void) { return status; }
int ss_slot_used(int s) { return s >= 0 && s < SS_SLOTS && slots[s] && slots[s]->used; }

static void test_init(void)
{
    static int done;
    if (done) return;
    done = 1;
    const char *e = getenv("GBWII_TEST_SAVESTATE");
    if (!e || !*e) return;
    test_on = 1;
    if (sscanf(e, "%d,%d", &test_save_at, &test_load_at) != 2) test_save_at = test_load_at = -1;
    printf("savestate: test mode, save at retrace %d, load at retrace %d\n", test_save_at, test_load_at);
}

int ss_enabled(void)
{
    test_init();
    if (mp_local_player() >= 0) return 0;
    if (test_on) return 1;
    return settings.savestates && !mp_det;
}

static int request(int op)
{
    if (!ss_enabled()) {
        snprintf(status, sizeof status, "Save states are off (setting, online play or deterministic mode)");
        return 0;
    }
    __atomic_store_n(&pending_op, op, __ATOMIC_SEQ_CST);
    __atomic_store_n(&ss_req, 1, __ATOMIC_SEQ_CST);
    return 1;
}

int ss_request_save(int s) { return s >= 0 && s < SS_SLOTS && request(1 + s); }
int ss_request_load(int s) { return s >= 0 && s < SS_SLOTS && request(0x11 + s); }

void ss_input_key(int key)
{
    if (key == IK_F5 && ss_enabled()) ss_request_save(0);
    if (key == IK_F7 && ss_enabled()) ss_request_load(0);
    test_init();
    if (!test_on) return;
    uint32_t r = vi_retrace_count;
    if (test_save_at >= 0 && !test_saved && r >= (uint32_t)test_save_at) { test_saved = 1; ss_request_save(0); }
    if (test_load_at >= 0 && !test_loaded && r >= (uint32_t)test_load_at) { test_loaded = 1; ss_request_load(0); }
    // RAM hashes between the save and the load, printed in both passes: a deterministic run must repeat them
    if (test_next && test_load_at >= 0 && r >= test_next && r <= (uint32_t)test_load_at) {
        test_next = r + 10;
        printf("savestate: test retrace %u hash %016llx\n", r, (unsigned long long)ram_hash());
    }
}

// ---- module state as one byte stream ----

static ss_slot *io_slot;
static int io_load;
static size_t io_pos;

static void io_fn(void *p, size_t n)
{
    ss_slot *S = io_slot;
    if (!n) return;
    if (io_load) {
        memcpy(p, S->blob + io_pos, n);
        io_pos += n;
        return;
    }
    if (S->blob_n + n > S->blob_cap) {
        size_t c = S->blob_cap ? S->blob_cap : (2u << 20);
        while (c < S->blob_n + n) c *= 2;
        uint8_t *b = realloc(S->blob, c);
        if (!b) rt_fatal(0, "savestate: out of memory");
        S->blob = b;
        S->blob_cap = c;
    }
    memcpy(S->blob + S->blob_n, p, n);
    S->blob_n += n;
}

// The GX parser state and the FIFO bytes it has not parsed yet.
static void gx_io(gx_ctx *g)
{
    io_fn(&g->st, sizeof g->st);
    io_fn(&g->need, sizeof g->need);
    io_fn(&g->rd_pos, sizeof g->rd_pos);
    io_fn(&g->wr_pos, sizeof g->wr_pos);
    io_fn(&g->bp_pos, sizeof g->bp_pos);
    io_fn(&g->bp_armed, sizeof g->bp_armed);
    io_fn(&g->bp_hit, sizeof g->bp_hit);
    size_t len = g->len;
    io_fn(&len, sizeof len);
    if (io_load && len > g->cap) {
        uint8_t *b = realloc(g->buf, len);
        if (!b) rt_fatal(0, "savestate: out of memory");
        g->buf = b;
        g->cap = len;
    }
    if (io_load) g->len = len;
    io_fn(g->buf, len);
}

static void state_io(ss_slot *S, int load)
{
    io_slot = S;
    io_load = load;
    io_pos = 0;
    if (!load) S->blob_n = 0;
    gx_ctx *g = mmio_ss_io(io_fn);
    if (g) gx_io(g);
    rt_ss_io(io_fn);
    sched_ss_io(io_fn);
}

// ---- save ----

static void img_free(ss_img *m)
{
    free(m->data);
    m->data = 0;
    m->len = 0;
}

static int img_take(ss_img *m, const void *jb, uintptr_t lo, uintptr_t top, int big)
{
    if (!top || lo >= top || top - lo > STACK_MAX) return -1;
    size_t n = top - lo;
    uint8_t *d = m->len == n ? m->data : realloc(m->data, n);
    if (!d) return -1;
    memcpy(m->jb, jb, sizeof m->jb);
    m->data = d;
    m->lo = lo;
    m->len = n;
    m->big = big;
    memcpy(d, (const void *)lo, n);
    return 0;
}

// A thread that has not run since the last load: its stack is still the loaded image.
static int img_dup(ss_img *m, const ss_img *p)
{
    uint8_t *d = m->len == p->len ? m->data : realloc(m->data, p->len);
    if (!d) return -1;
    *m = *p;
    m->data = d;
    memcpy(d, p->data, p->len);
    return 0;
}

static ss_slot *slot_get(int s)
{
    if (!slots[s]) slots[s] = calloc(1, sizeof *slots[s]);
    ss_slot *S = slots[s];
    if (S && !S->ram) S->ram = malloc((size_t)MEM1 + MEM2);
    return S && S->ram ? S : 0;
}

static __attribute__((noinline)) void do_save(int s, void **jb_self, uintptr_t lo_self)
{
    ss_slot *S = slot_get(s);
    if (!S) { say("Save failed: out of memory", 0, 0); return; }
    S->used = 0;
    sched_lock();
    // Under the lock every other live thread waits inside park(), so its stack above park_lo holds still.
    for (int i = 0; i < MAX_THREADS; i++) {
        gthread *t = &threads[i];
        ss_img *m = &S->img[i];
        int r = 0;
        if (i >= nthreads || !t->started || t->state == TS_DONE) { img_free(m); continue; }
        if (pend[i]) r = img_dup(m, pend[i]);
        else if (t == self) r = img_take(m, jb_self, lo_self - 512, t->stack_top, 0);
        else r = img_take(m, t->park_jb, t->park_lo - 512, t->stack_top, 1);
        if (r) {
            sched_unlock();
            say("Save failed: no stack image of guest thread %d", i, 0);
            return;
        }
    }
    memcpy(S->ram, gmem, MEM1);
    memcpy(S->ram + MEM1, gmem + MEM2_BASE, MEM2);
    S->nthreads = nthreads;
    S->self_i = (int)(self - threads);
    for (int i = 0; i < nthreads; i++) {
        gthread *t = &threads[i];
        S->th[i] = (ss_thr){t->ga, t->entry, t->wait, t->prio, t->suspend, t->state, t->started};
        S->ctx[i] = t->ctx;
    }
    state_io(S, 0);
    S->had_gx = mmio_ss_io(0) != 0;
    S->ticks = rt_ticks();
    S->det_skipped = mp_det_skipped;
    S->vi_next = vi_next_event();
    S->audio_next = audio_next_event();
    S->retrace = vi_retrace_count;
    S->xfb = vi_xfb;
    S->used = 1;
    sched_unlock();
    size_t stk = 0;
    for (int i = 0; i < nthreads; i++) stk += S->img[i].len;
    if (test_on) S->hash = ram_hash();
    say(s ? "Saved slot %d" : "Quick save done", s, 0);
    printf("savestate: retrace %u, %d guest threads, %zu KB of host stacks, %zu KB of runtime state\n", S->retrace, nthreads,
           stk >> 10, S->blob_n >> 10);
    test_next = S->retrace + 10;
    if (test_on) test_dump_next();
    if (test_on) printf("savestate: test hash at save %016llx\n", (unsigned long long)S->hash);
}

// ---- load ----

static int compatible(const ss_slot *S, const gthread *me, char *why, size_t n)
{
    int top = nthreads > S->nthreads ? nthreads : S->nthreads;
    if (!S->had_gx && mmio_ss_io(0)) { snprintf(why, n, "Load refused: the save is from before the GPU started"); return 0; }
    for (int i = 0; i < top; i++) {
        const gthread *t = &threads[i];
        int cs = i < nthreads && t->started, cd = i < nthreads && t->state == TS_DONE;
        int ss = i < S->nthreads && S->th[i].started, sd = i < S->nthreads && S->th[i].state == TS_DONE;
        if ((ss && !sd && cs && !cd) || (!ss && !cs) || (sd && cd)) continue;
        snprintf(why, n, "Load refused: guest thread %d %s after the save", i, cd ? "ended" : "started");
        return 0;
    }
    if (me->state == TS_DONE) { snprintf(why, n, "Load refused: the running guest thread has ended"); return 0; }
    return 1;
}

// Restores the image of the calling host thread and jumps into it. Runs below the image, so the copy is safe.
static __attribute__((noinline, noreturn)) void resume_tail(gthread *t, int holding, volatile uint8_t *pad)
{
    int i = (int)(t - threads);
    ss_img *m = pend[i];
    void *jb[5];
    pend[i] = 0;
    pad[0] = 0;
    memcpy((void *)m->lo, m->data, m->len);
    memcpy(jb, m->jb, sizeof jb);
    int big = m->big;
    free(m->data);
    free(m);
    if (holding && !big) sched_unlock();
    if (!holding && big) sched_lock();
    __builtin_longjmp(jb, 1);
}

static __attribute__((noinline, noreturn, optimize("no-optimize-sibling-calls"))) void resume(gthread *t, int holding)
{
    ss_img *m = pend[t - threads];
    uintptr_t sp = ss_host_sp();
    size_t need = (sp > m->lo ? sp - m->lo : 0) + 16384;
    volatile uint8_t *pad = alloca(need);
    resume_tail(t, holding, pad);
}

int ss_wake(gthread *t)
{
    if (!pend[t - threads]) return 0;
    resume(t, 1);
}

static __attribute__((noinline)) void do_load(int s)
{
    ss_slot *S = s >= 0 && s < SS_SLOTS ? slots[s] : 0;
    gthread *me = self;
    char why[160];
    if (!S || !S->used) { say(s ? "Slot %d is empty" : "No quick save yet", s, 0); return; }
    if (!compatible(S, me, why, sizeof why)) { snprintf(status, sizeof status, "%s", why); printf("savestate: %s\n", why); return; }
    sched_lock();
    // Drain the GX worker before guest RAM changes under it.
    gx_ctx *g = mmio_ss_io(0);
    memcpy(gmem, S->ram, MEM1);
    memcpy(gmem + MEM2_BASE, S->ram + MEM1, MEM2);
    for (int i = 0; i < S->nthreads; i++) {
        gthread *t = &threads[i];
        const ss_thr *h = &S->th[i];
        t->ga = h->ga; t->entry = h->entry; t->wait = h->wait;
        t->prio = h->prio; t->suspend = h->suspend; t->state = h->state;
        t->ctx = S->ctx[i];
    }
    nthreads = S->nthreads;
    state_io(S, 1);
    mp_det_skipped = S->det_skipped;
    rt_tick_adj += (int64_t)(S->ticks - rt_ticks());
    if (S->vi_next) vi_set_next_event(S->vi_next);
    if (S->audio_next) audio_set_next_event(S->audio_next);
    vi_retrace_count = S->retrace;
    vi_xfb = S->xfb;
    self = &threads[S->self_i];
    // BP 0x66 is the texture cache invalidate: both renderers drop what they decoded from guest RAM.
    if (g) gfx_bp(&g->st, 0x66, 0);
    for (int i = 0; i < nthreads; i++) {
        free(pend[i] ? pend[i]->data : 0);
        free(pend[i]);
        pend[i] = 0;
        const ss_img *m = &S->img[i];
        if (!m->data) continue;
        ss_img *c = malloc(sizeof *c);
        uint8_t *d = malloc(m->len);
        if (!c || !d) rt_fatal(0, "savestate: out of memory during a load");
        *c = *m;
        c->data = d;
        memcpy(d, m->data, m->len);
        pend[i] = c;
    }
    last_slot = s;
    gthread *a = self;
    // The saver resumes at its save point; this thread goes back to its park point and waits.
    if (a != me) sched_signal(a);
    resume(me, 1);
}

void ss_poll_slow(void)
{
    static void *jb[5];
    static int op;
    if (!self || self->state == TS_DONE || !sched_quiet()) return;
    op = __atomic_exchange_n(&pending_op, 0, __ATOMIC_SEQ_CST);
    ss_req = 0;
    if (!op) return;
    if (op >= 0x11) { do_load(op - 0x11); return; }
    if (!__builtin_setjmp(jb)) { do_save(op - 1, jb, ss_host_sp()); return; }
    // A load resumed this thread here.
    ss_slot *S = slots[last_slot];
    say(last_slot ? "Loaded slot %d" : "Quick load done", last_slot, 0);
    printf("savestate: back at retrace %u\n", vi_retrace_count);
    if (test_on) {
        uint64_t h = ram_hash();
        printf("savestate: test hash after load %016llx, at save %016llx: %s\n", (unsigned long long)h,
               (unsigned long long)S->hash, h == S->hash ? "equal" : "DIFFERENT");
        test_next = S->retrace + 10;
        test_dump_next();
    }
}
