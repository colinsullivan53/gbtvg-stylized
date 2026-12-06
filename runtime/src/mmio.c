// mmio.c: hardware register model: gather pipe into the PI FIFO and the GX parser, CP/PE/PI registers and events
// SPDX-License-Identifier: GPL-3.0-or-later
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "rt.h"
#include "sched.h"
#include "gfx_int.h"
#include "mp_det.h"
#include "settings.h"

uint64_t gx_fifo_bytes, gx_fifo_frame_bytes;

// Register files as 16-bit cells: 0xCC00xxxx, 0xCD00xxxx, 0xCD80xxxx.
static uint16_t cc[0x8000], cd[0x8000], cd8[0x8000];
static uint8_t cc_seen[0x8000], cd_seen[0x8000], cd8_seen[0x8000];

static uint16_t *cell(uint32_t a, uint8_t **seen)
{
    unsigned i = (a & 0xFFFF) >> 1;
    if ((a & 0xFFFF0000u) == 0xCC000000u) { *seen = &cc_seen[i]; return &cc[i]; }
    if ((a & 0xFFFF0000u) == 0xCD000000u) { *seen = &cd_seen[i]; return &cd[i]; }
    if ((a & 0xFFFF0000u) == 0xCD800000u) { *seen = &cd8_seen[i]; return &cd8[i]; }
    return 0;
}

static uint32_t pi_reg(unsigned off) { return (uint32_t)cc[(0x3000 + off) >> 1] << 16 | cc[(0x3002 + off) >> 1]; }
static void pi_set(unsigned off, uint32_t v) { cc[(0x3000 + off) >> 1] = (uint16_t)(v >> 16); cc[(0x3002 + off) >> 1] = (uint16_t)v; }
static uint32_t cp_pair(unsigned lo) { return ((uint32_t)cc[(lo + 2) >> 1] << 16 | cc[lo >> 1]) & 0x03FFFFFFu; }

// GX parser: it sees the bytes the GP would read, so the GP read pointer is the PI write pointer while linked.
// In deterministic mode with the worker, gxc parses on the guest for the events and gxw draws on the worker.
static gx_ctx *gxc, *gxw;
static uint32_t gp_rp;
uint32_t gx_drawdone_count, gx_token_count, gx_bp_count, gx_err_count;

static const uint8_t *gx_mem_rd(void *u, uint32_t addr, uint32_t size)
{
    (void)u;
    addr &= 0x1FFFFFFFu;    // the game's inline 0x40 calls pass virtual addresses; the GP ignores the top bits
    return (uint64_t)addr + size <= 0x20000000u ? gmem + addr : 0;
}

static void ev_draw(void *u, const gx_state *st, const gx_draw *d) { (void)u; gfx_draw(st, d); }

static __thread int on_worker;

int gx_on_worker(void) { return on_worker; }

static int gx_det;

// 0 on the worker in deterministic mode: the guest thread's parser makes the guest-visible effects there.
int gx_guest_side(void) { return !on_worker || !gx_det; }

// The worker does not hold the baton: the guest reads the current context when it takes the interrupt.
static void irq_gx(uint32_t fn, uint32_t a0)
{
    if (on_worker) irq_post_ctx(fn, a0);
    else irq_post(fn, a0, rd32(0x800000E4));
}

static void ev_token(void *u, uint16_t tok, int irq)
{
    (void)u;
    cc[0x100E >> 1] = tok;
    gx_token_count++;
    if (irq) irq_gx(0x8034B0A8u, 0x11);
}

static void ev_done(void *u)
{
    (void)u;
    if (!(gx_get_state(gxc)->bp[0x45] & 2)) return;
    gx_drawdone_count++;
    irq_gx(0x8034B170u, 0x12);
}

static void ev_bp(void *u, uint8_t reg, uint32_t val) { (void)u; gfx_bp(gx_get_state(gxw), reg, val); }

// The guest half of gfx_bp in deterministic mode: the hash skips each EFB copy destination at its guest time.
static void ev_scan_bp(void *u, uint8_t reg, uint32_t val)
{
    (void)u;
    gfx_copyinfo ci;
    if (reg == 0x52 && !(val >> 14 & 1) && gfx_copy_parse(gx_get_state(gxc), val, &ci))
        mp_hash_exclude(ci.dst, ci.stride * (uint32_t)ci.tiles_y);
}

static void ev_err(void *u, const char *what, uint32_t v)
{
    (void)u;
    if (gx_err_count++ < 20) fprintf(stderr, "[gx%s] %s %08x\n", on_worker ? " worker" : "", what, v);
}

static const gx_events ev_all = {0, ev_draw, ev_token, ev_done, 0, ev_bp, ev_err};

static gx_ctx *gx_new(const gx_events *ev)
{
    gx_ctx *c = gx_create();
    gx_set_mem_reader(c, gx_mem_rd, 0);
    gx_set_mem_flat(c, gmem, 0x1FFFFFFFu, 0x20000000u);
    gx_set_events(c, ev);
    return c;
}

// No draw callback: the parser then skips the vertex load.
static const gx_events ev_scan = {0, 0, ev_token, ev_done, 0, ev_scan_bp, ev_err};
static const gx_events ev_draw_only = {0, ev_draw, 0, 0, 0, ev_bp, ev_err};

// CP breakpoint as on hardware: it hits when GP read is on, the breakpoint is on and the read pointer is at
// its 32-byte line. The interrupt goes out on the rising edge of hit AND interrupt enable, so once per arm.
static int bp_line;
static pthread_mutex_t bp_mx = PTHREAD_MUTEX_INITIALIZER;

static void bp_eval(void)
{
    uint16_t ctl = cc[1];
    int hit = (ctl & 3) == 3 && (gp_rp & 0x03FFFFE0u) == (cp_pair(0x3C) & 0x03FFFFE0u);
    int line = hit && (ctl & 0x20);
    if (line && !bp_line) {
        gx_bp_count++;
        uint32_t cb = rd32(0x8076CDA0u - 0x41EC);
        if (cb) irq_post(cb, 0, 0);
    }
    bp_line = line;
    cc[0] = (uint16_t)(hit ? 0x10 : 0);
}

// ---- GX worker: the guest queues its gather pipe writes, a host thread parses and draws them (Dolphin's dual core) ----

typedef struct { uint32_t v, wp, size; } gw_ent;
#define GW_N (1u << 20)
static gw_ent *gw;
// One cache line each: the guest writes the head, the worker the tail.
static _Alignas(64) atomic_uint gw_head;
static _Alignas(64) atomic_uint gw_tail;
static _Alignas(64) atomic_uint gw_rp;
static atomic_int gw_sleep;
static int gx_async, gx_lockstep;
static void (*gw_present)(void);

// Deterministic mode: the worker writes guest memory only while the guest waits in gw_park for a ring index past it.
static atomic_uint gw_park_to;
static atomic_int gw_parked;
static uint32_t gw_cur, gw_parks;
static pthread_mutex_t gw_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gw_cv = PTHREAD_COND_INITIALIZER;

static void host_nap(void)
{
    struct timespec ts = {0, 100000};
    nanosleep(&ts, 0);
}

static void gw_feed(const gw_ent *e)
{
    if (!e->size) {
        if (e->wp == 1) gw_present();
        else gfx_lay_menu((int)e->v);
        return;
    }
    uint8_t b[4];
    for (uint32_t i = 0; i < e->size; i++) b[i] = (uint8_t)(e->v >> (8 * (e->size - 1 - i)));
    gx_fifo_write(gxw, b, e->size);
    if (gx_det) return;
    atomic_store_explicit(&gw_rp, e->wp, memory_order_relaxed);
    if ((cc[1] & 3) == 3) {
        pthread_mutex_lock(&bp_mx);
        gp_rp = e->wp;
        bp_eval();
        pthread_mutex_unlock(&bp_mx);
    }
}

static void *gw_main(void *arg)
{
    (void)arg;
    on_worker = 1;
    uint32_t t = 0;
    for (;;) {
        uint32_t h = atomic_load_explicit(&gw_head, memory_order_acquire);
        if (t == h) {
            pthread_mutex_lock(&gw_mx);
            atomic_store(&gw_sleep, 1);
            if (t == atomic_load(&gw_head)) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 1000000;
                if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
                pthread_cond_timedwait(&gw_cv, &gw_mx, &ts);
            }
            atomic_store(&gw_sleep, 0);
            pthread_mutex_unlock(&gw_mx);
            continue;
        }
        for (int n = 0; t != h && n < 4096; n++, t++) { gw_cur = t; gw_feed(&gw[t % GW_N]); }
        atomic_store_explicit(&gw_tail, t, memory_order_release);
    }
    return 0;
}

static void gw_wake(void)
{
    atomic_thread_fence(memory_order_seq_cst);
    if (atomic_load(&gw_sleep)) {
        pthread_mutex_lock(&gw_mx);
        pthread_cond_signal(&gw_cv);
        pthread_mutex_unlock(&gw_mx);
    }
}

// Guest thread: waits until the worker has parsed every entry below ring index to.
static void gw_park(uint32_t to)
{
    atomic_store(&gw_park_to, to);
    atomic_store(&gw_parked, 1);
    gw_wake();
    while ((int32_t)(atomic_load_explicit(&gw_tail, memory_order_acquire) - to) < 0) host_nap();
    atomic_store(&gw_parked, 0);
    gw_parks++;
}

// Worker: a guest memory write waits for a park, so it lands at the same guest time on every run.
void gx_guest_write_begin(void)
{
    if (!gx_det || !on_worker) return;
    uint32_t need = gw_cur + 1;
    while (!atomic_load(&gw_parked) || (int32_t)(atomic_load(&gw_park_to) - need) < 0) host_nap();
}

static void gw_push(uint32_t v, uint32_t wp, int size)
{
    uint32_t h = atomic_load_explicit(&gw_head, memory_order_relaxed);
    if (gx_det && h - atomic_load_explicit(&gw_tail, memory_order_acquire) >= GW_N) {
        rt_once(0, "gx: worker ring full in deterministic mode");
        gw_park(h - GW_N + 1);
    }
    while (h - atomic_load_explicit(&gw_tail, memory_order_acquire) >= GW_N) { irq_audio_poll(); host_nap(); }
    gw[h % GW_N] = (gw_ent){v, wp, (uint32_t)size};
    if (gx_det) {
        // a wake per write costs more than the parse it moves; the worker naps 1 ms at most, and a park wakes it
        atomic_store_explicit(&gw_head, h + 1, memory_order_release);
        if (!((h + 1) & 255)) gw_wake();
        return;
    }
    // sequentially consistent, so the head store and the sleep flag read do not pass each other
    atomic_store(&gw_head, h + 1);
    if (atomic_load(&gw_sleep)) {
        pthread_mutex_lock(&gw_mx);
        pthread_cond_signal(&gw_cv);
        pthread_mutex_unlock(&gw_mx);
    }
    // test mode 2: the guest waits for each write, so events keep their guest timing and runs stay deterministic
    while (gx_lockstep && atomic_load(&gw_tail) != h + 1) {}
}

// A layout mark rides the ring as an entry of size 0, so the worker sees it between the same draws as the guest.
void gx_lay_mark(int on)
{
    if (gx_async) gw_push((uint32_t)on, 0, 0);
    else gfx_lay_menu(on);
}

static int gw_idle(void) { return atomic_load(&gw_tail) == atomic_load(&gw_head); }

// Once per game frame: the guest runs at most one frame of GX work ahead of the worker.
void gx_frame_mark(void)
{
    static uint32_t prev;
    if (!gx_async) return;
    if (gx_det) gw_park(prev);
    while ((int32_t)(atomic_load_explicit(&gw_tail, memory_order_acquire) - prev) < 0) { irq_audio_poll(); host_nap(); }
    prev = atomic_load_explicit(&gw_head, memory_order_relaxed);
}

// The CPU renderer keeps the parse on the guest thread: it writes EFB copies into guest memory at copy time.
// Deterministic mode uses the worker only with det_gpu_thread (see GFX_V2.md).
static int want_async(void)
{
    const char *e = getenv("GBWII_GPU_THREAD"), *d = getenv("GBWII_DET_GPU_THREAD");
    if (gfx_backend != GFX_GL) return 0;
    if (e && atoi(e) == 2) return gx_lockstep = 1;
    int on = e ? atoi(e) != 0 : settings.gpu_thread != 0;
    if (mp_det) on = gx_det = on && (d ? atoi(d) != 0 : settings.det_gpu_thread != 0);
    return on;
}

static void gx_start(void)
{
    gx_async = want_async();
    if (gx_async && !(gw = calloc(GW_N, sizeof *gw))) gx_async = 0;
    gx_det &= gx_async;
    gxc = gx_new(gx_det ? &ev_scan : &ev_all);
    gxw = gx_det ? gx_new(&ev_draw_only) : gxc;
    pthread_t th;
    if (gx_async && pthread_create(&th, 0, gw_main, 0)) {
        gx_async = gx_det = 0;
        gx_set_events(gxc, &ev_all);
    }
    printf("gx: %s\n", gx_det ? "events on the guest thread, parse and draw on the GX thread" :
           gx_async ? "parse and draw on the GX thread" : "parse and draw on the guest thread");
}

// mp_session's stall picture: GL commands come only from the thread that parses.
void gx_present_call(void (*fn)(void))
{
    if (!gx_async || on_worker) { fn(); return; }
    gw_present = fn;
    gw_push(0, 1, 0);
}

static uint8_t dl_pipe[32];
static int dl_n;

// PI FIFO base 0x0C, end 0x10, write pointer 0x14 (bit 26 is the wrap flag), all physical.
static void fifo_put(uint32_t v, int size)
{
    uint32_t base = pi_reg(0x0C) & 0x1FFFFFE0u, end = pi_reg(0x10) & 0x1FFFFFE0u;
    uint32_t w = pi_reg(0x14);
    uint32_t wp = w & 0x1FFFFFFFu & ~0x04000000u;
    uint8_t b[4];
    for (int i = size - 1; i >= 0; i--) b[size - 1 - i] = (uint8_t)(v >> (8 * i));
    if (base != (cp_pair(0x20) & 0x1FFFFFE0u)) {
        // A display list gets only whole 32-byte bursts. Byte-exact writes put the 32 zeros of GXFlush
        // past the list, over the skinned vertices that the game copies in behind it (stretched faces).
        for (int i = 0; i < size; i++) {
            dl_pipe[dl_n++] = b[i];
            if (dl_n < 32) continue;
            for (int k = 0; k < 32; k++) {
                gmem[wp & 0x1FFFFFFFu] = dl_pipe[k];
                wp++;
                if (end && wp >= end) { wp = base; w ^= 0x04000000u; }
            }
            dl_n = 0;
        }
        pi_set(0x14, (w & 0x04000000u) | wp);
        gx_fifo_bytes += (unsigned)size;
        gx_fifo_frame_bytes += (unsigned)size;
        return;
    }
    if ((!end || wp + (uint32_t)size < end) && wp + (uint32_t)size <= 0x20000000u) {
        // constant-size copies: a variable memcpy is a libc call per gather pipe write
        if (size == 4) memcpy(gmem + wp, b, 4);
        else if (size == 2) memcpy(gmem + wp, b, 2);
        else for (int i = 0; i < size; i++) gmem[wp + (uint32_t)i] = b[i];
        wp += (uint32_t)size;
    } else {
        for (int i = 0; i < size; i++) {
            gmem[wp & 0x1FFFFFFFu] = b[i];
            wp++;
            if (end && wp >= end) { wp = base; w ^= 0x04000000u; }
        }
    }
    pi_set(0x14, (w & 0x04000000u) | wp);
    if (!gxc) gx_start();
    if (gx_det) {
        uint32_t ev = gx_token_count + gx_drawdone_count + gx_bp_count;
        gx_fifo_write(gxc, b, (size_t)size);
        gp_rp = wp;
        bp_eval();
        gw_push(v, wp, size);
        // the guest saw the GP reach this point, so the worker must be there before the guest goes on
        if (ev != gx_token_count + gx_drawdone_count + gx_bp_count) gw_park(atomic_load(&gw_head));
    } else if (gx_async) gw_push(v, wp, size);
    else {
        gx_fifo_write(gxc, b, (size_t)size);
        gp_rp = wp;
        bp_eval();
    }
    gx_fifo_bytes += (unsigned)size;
    gx_fifo_frame_bytes += (unsigned)size;
}

static void log_first(uint32_t a, int size, int write, uint32_t v)
{
    uint8_t *seen;
    uint16_t *c = cell(a, &seen);
    if (c && (*seen & (write ? 2 : 1))) return;
    if (c) *seen |= write ? 2 : 1;
    if (!rt_verbose && write) return;
    fprintf(stderr, "[mmio] first %s%d %08x = %08x\n", write ? "write" : "read", size * 8, a, v);
}

uint32_t mmio_read(uint32_t a, int size)
{
    uint32_t v = 0;
    uint8_t *seen;
    uint16_t *c;
    switch (a & ~1u) {
    // CP status: GP idle (with the worker, only when it has no bytes left), plus the breakpoint bit
    case 0xCC000000: v = (gx_async && !gx_det && !gw_idle() ? 0 : 0x000C) | cc[0]; goto out;
    case 0xCC000030: case 0xCC000032: v = 0; goto out;  // CP read-write distance: the GP drained it all
    case 0xCC000038: case 0xCC00003A: {
        uint32_t rp = gx_async && !gx_det ? atomic_load(&gw_rp) : gp_rp;
        v = (a & 2) ? (rp & 0xFFFF) : ((rp >> 16) & 0x3FF);
        goto out;
    }
    }
    c = cell(a, &seen);
    if (!c) { rt_once(a, "mmio read outside the register files"); return 0; }
    if (size == 4) v = (uint32_t)c[0] << 16 | c[1];
    else if (size == 2) v = c[0];
    else v = (a & 1) ? (c[0] & 0xFF) : (c[0] >> 8);
    log_first(a, size, 0, v);
    return v;
out:
    if (size == 4) v = v << 16 | (mmio_read(a + 2, 2) & 0xFFFF);
    log_first(a, size, 0, v);
    return v;
}

void mmio_write(uint32_t a, uint32_t v, int size)
{
    if ((a & 0xFFFFFFF8u) == 0xCC008000u) {
        fifo_put(v, size);
        return;
    }
    uint8_t *seen;
    uint16_t *c = cell(a, &seen);
    if (!c) { rt_once(a, "mmio write outside the register files"); return; }
    log_first(a, size, 1, v);
    if (a == 0xCC000000u) return;   // CP status is read-only here
    if (a >= 0xCC00300Cu && a < 0xCC003018u) dl_n = 0;   // GXSetCPUFifo resets the gather pipe
    if (size == 4) { c[0] = (uint16_t)(v >> 16); c[1] = (uint16_t)v; }
    else if (size == 2) c[0] = (uint16_t)v;
    else if (a & 1) c[0] = (uint16_t)((c[0] & 0xFF00) | (v & 0xFF));
    else c[0] = (uint16_t)((c[0] & 0x00FF) | (v & 0xFF) << 8);
    if (a == 0xCC000002u) {
        uint32_t n = gx_bp_count;
        pthread_mutex_lock(&bp_mx);
        if (gx_async && !gx_det) gp_rp = atomic_load(&gw_rp);
        bp_eval();
        pthread_mutex_unlock(&bp_mx);
        if (gx_det && n != gx_bp_count) gw_park(atomic_load(&gw_head));
    }
}

// Save states: drains the GX worker, then passes the register files to io (none: drain only). Returns the parser.
void *mmio_ss_io(void (*io)(void *p, size_t n))
{
    while (gx_async && !gw_idle()) host_nap();
    if (!io) return gxc;
    io(cc, sizeof cc);
    io(cd, sizeof cd);
    io(cd8, sizeof cd8);
    io(dl_pipe, sizeof dl_pipe);
    io(&dl_n, sizeof dl_n);
    io(&gp_rp, sizeof gp_rp);
    io(&bp_line, sizeof bp_line);
    uint32_t rp = atomic_load(&gw_rp);
    io(&rp, sizeof rp);
    atomic_store(&gw_rp, rp);
    return gxc;
}

void mmio_report(void)
{
    fprintf(stderr, "gx fifo: %llu bytes total, PI base %08x end %08x wptr %08x\n",
            (unsigned long long)gx_fifo_bytes, pi_reg(0x0C), pi_reg(0x10), pi_reg(0x14));
    if (gxc) {
        const gx_stats *s = gx_get_stats(gxc);
        fprintf(stderr, "gx parse: %llu cmds, %llu draws, %llu verts, %llu dl calls, %llu bp, %llu unknown, %llu mem miss, %zu pending\n",
                (unsigned long long)s->cmds, (unsigned long long)s->draws, (unsigned long long)s->verts,
                (unsigned long long)s->dl_calls, (unsigned long long)s->bp, (unsigned long long)s->unknown,
                (unsigned long long)s->mem_miss, gx_fifo_pending(gxc));
    }
    fprintf(stderr, "gfx: %llu draws, %llu tris, %llu pixels, %llu xfb copies, %llu tex copies, %llu frames dumped, bp %u, tokens %u, draw-done %u\n",
            (unsigned long long)gfx_draws, (unsigned long long)gfx_tris, (unsigned long long)gfx_pixels,
            (unsigned long long)gfx_xfb_copies, (unsigned long long)gfx_tex_copies, (unsigned long long)gfx_dumped,
            gx_bp_count, gx_token_count, gx_drawdone_count);
    if (gx_det) fprintf(stderr, "gx: %u parks of the guest for the GX thread\n", gw_parks);
}
