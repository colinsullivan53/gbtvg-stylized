// hle_dvd.c: DVD HLE: the SDK FST code runs translated, reads come from extracted/files
// SPDX-License-Identifier: GPL-3.0-or-later
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "rt.h"
#include "sched.h"
#include "audio.h"
#include "mp_det.h"
#include "settings.h"

#define R13 0x8076CDA0u
const char *dvd_root;
uint64_t dvd_bytes, dvd_reads, dvd_ns;
static int dvd_inflight;

static int nent;
static char **paths;
static uint32_t *offs, fst_base;

static void build_paths(void)
{
    fst_base = rd32(0x80000038);
    nent = (int)rd32(fst_base + 8);
    uint32_t strs = fst_base + 12u * (uint32_t)nent;
    paths = calloc((size_t)nent, sizeof *paths);
    offs = calloc((size_t)nent, sizeof *offs);
    int stack_end[64], stack_len[64], sp = 0;
    char cur[1024] = "";
    stack_end[0] = nent;
    stack_len[0] = 0;
    for (int i = 1; i < nent; i++) {
        while (sp > 0 && i >= stack_end[sp]) { sp--; cur[stack_len[sp]] = 0; }
        uint32_t w0 = rd32(fst_base + 12u * i), w1 = rd32(fst_base + 12u * i + 4), w2 = rd32(fst_base + 12u * i + 8);
        char name[256];
        int k = 0;
        for (uint32_t p = strs + (w0 & 0xFFFFFF); k < 255 && rd8(p); p++) name[k++] = (char)rd8(p);
        name[k] = 0;
        char full[1024];
        snprintf(full, sizeof full, "%s/%s", cur, name);
        paths[i] = strdup(full);
        offs[i] = w1;
        if (w0 >> 24) {
            sp++;
            stack_end[sp] = (int)w2;
            stack_len[sp] = (int)strlen(cur);
            snprintf(cur, sizeof cur, "%s", full);
            stack_len[sp] = (int)strlen(full);
            stack_len[sp - 1] = stack_len[sp - 1];
        }
    }
    printf("dvd: FST %d entries\n", nent);
}

static int entry_of(uint32_t start)
{
    for (int i = 1; i < nent; i++)
        if (!(rd32(fst_base + 12u * i) >> 24) && offs[i] == start) return i;
    return -1;
}

// The files stay open: an open per read let a virus scanner look at a 400 MB POD each time.
static FILE **files;
static pthread_mutex_t file_mx = PTHREAD_MUTEX_INITIALIZER;

static int host_read(int e, uint32_t addr, uint32_t len, uint32_t off)
{
    uint64_t t0 = rt_host_ns();
    pthread_mutex_lock(&file_mx);
    if (!files) files = calloc((size_t)nent, sizeof *files);
    if (!files[e]) {
        char p[2048];
        snprintf(p, sizeof p, "%s%s", dvd_root, paths[e]);
        files[e] = fopen(p, "rb");
        if (!files[e]) { pthread_mutex_unlock(&file_mx); fprintf(stderr, "dvd: cannot open %s\n", p); return -1; }
    }
    FILE *f = files[e];
    fseek(f, off, SEEK_SET);
    size_t n = fread(gptr(addr), 1, len, f);
    dvd_bytes += n;
    static int last_e = -1;
    if (dvd_reads++ < 40 || rt_verbose || e != last_e)
        printf("dvd: read %s off %x len %x -> %08x (%zu)\n", paths[e], off, len, addr, n);
    last_e = e;
    pthread_mutex_unlock(&file_mx);
    dvd_ns += rt_host_ns() - t0;
    return (int)n;
}

// Reads run on a worker as the drive does on the Wii, so the game thread never waits for the disk.
// Deterministic play reads in place: the completion must come at the same guest point on every peer.
typedef struct { uint32_t fi, addr, len, off; int e; } dvd_req;
#define NREQ 64
static dvd_req rq[NREQ];
static unsigned rq_head, rq_tail;       // rq_head moves on when a read is done and posted
static pthread_mutex_t rq_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t rq_work = PTHREAD_COND_INITIALIZER, rq_done = PTHREAD_COND_INITIALIZER;
static int rq_mode = -1;                // 1 = worker reads, 0 = in place (GBWII_DVD_SYNC=1)

static void *dvd_worker(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&rq_mx);
    for (;;) {
        while (rq_head == rq_tail) pthread_cond_wait(&rq_work, &rq_mx);
        dvd_req r = rq[rq_head % NREQ];
        pthread_mutex_unlock(&rq_mx);
        int n = host_read(r.e, r.addr, r.len, r.off);
        irq_post(0, r.fi, (uint32_t)n);
        pthread_mutex_lock(&rq_mx);
        rq_head++;
        pthread_cond_broadcast(&rq_done);
    }
    return 0;
}

int dvd_busy(void)
{
    pthread_mutex_lock(&rq_mx);
    int b = rq_head != rq_tail;
    pthread_mutex_unlock(&rq_mx);
    return b;
}

// Waits until the worker has nothing left, so an in-place read cannot pass a queued one.
static void dvd_drain(void)
{
    pthread_mutex_lock(&rq_mx);
    while (rq_head != rq_tail) pthread_cond_wait(&rq_done, &rq_mx);
    pthread_mutex_unlock(&rq_mx);
}

// 1 = the worker has not done the read of command block fi yet, so its completion is still to come.
static int dvd_pending(uint32_t fi)
{
    pthread_mutex_lock(&rq_mx);
    unsigned i = rq_head;
    while (i != rq_tail && rq[i % NREQ].fi != fi) i++;
    pthread_mutex_unlock(&rq_mx);
    return i != rq_tail;
}

// Wake keys for a thread that waits for the disc. Guest wait queues are 0x80xxxxxx, so these do not clash.
#define DVD_KEY(fi) ((fi) | 1u)
#define DVD_KEY_ANY 3u

// The idle loop waits here while reads are out. 1 = it waited, up to 1 ms or until a read was done.
int dvd_idle_wait(void)
{
    pthread_mutex_lock(&rq_mx);
    int out = rq_head != rq_tail;
    if (out) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 1000000;
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        unsigned h = rq_head;
        while (rq_head == h && rq_head != rq_tail)
            if (pthread_cond_timedwait(&rq_done, &rq_mx, &ts)) break;
    }
    pthread_mutex_unlock(&rq_mx);
    return out;
}

static int dvd_async(void)
{
    if (rq_mode < 0) {
        const char *s = getenv("GBWII_DVD_SYNC");
        pthread_t t;
        rq_mode = !(s && *s == '1') && !pthread_create(&t, 0, dvd_worker, 0);
        if (rq_mode) pthread_detach(t);
        printf("dvd: reads %s\n", rq_mode ? "on a worker thread" : "in place");
    }
    return rq_mode && !mp_det;
}

// DVDInit: hardware set-up is skipped, the FST globals come from __DVDFSInit as on hardware.
HLE(8033bedc)
{
    HLE_ENTER(8033bedc);
    if (rd32(R13 - 0x4304)) return;
    wr32(R13 - 0x4304, 1);
    extern void fn_8033b45c(ppc_ctx *, uint8_t *);
    fn_8033b45c(ctx, mem);
    wr32(R13 - 0x4308, 0);
    memcpy(gptr(0x80752A40), gptr(0x80000000), 4);
    wr8(0x80752A44, rd8(0x80000006));
    wr8(0x80752A45, rd8(0x80000007));
    build_paths();
    printf("dvd: DVDInit done, FST %08x\n", rd32(R13 - 0x4358));
}

// DVDReadAsyncPrio(fileInfo, addr, length, offset, callback, prio)
HLE(8033bcd8)
{
    HLE_ENTER(8033bcd8);
    uint32_t fi = ctx->r[3], addr = ctx->r[4], len = ctx->r[5], off = ctx->r[6], cb = ctx->r[7];
    int e = entry_of(rd32(fi + 0x30));
    if (e < 0) rt_fatal(ctx, "DVDReadAsyncPrio: no FST entry for start %08x", rd32(fi + 0x30));
    wr32(fi + 0x38, cb);
    wr32(fi + 0x08, 1);
    wr32(fi + 0x0C, 1);
    wr32(fi + 0x10, rd32(fi + 0x30) + (off >> 2));
    wr32(fi + 0x14, len);
    wr32(fi + 0x18, addr);
    wr32(fi + 0x20, 0);
    dvd_inflight++;
    if (dvd_async()) {
        pthread_mutex_lock(&rq_mx);
        while (rq_tail - rq_head >= NREQ) pthread_cond_wait(&rq_done, &rq_mx);
        rq[rq_tail++ % NREQ] = (dvd_req){fi, addr, len, off, e};
        pthread_cond_signal(&rq_work);
        pthread_mutex_unlock(&rq_mx);
    } else {
        dvd_drain();
        irq_post(0, fi, (uint32_t)host_read(e, addr, len, off));
    }
    ctx->r[3] = 1;
}

// Completion, run from the interrupt queue: state END, then the user callback(result, fileInfo).
void dvd_complete(ppc_ctx *ctx, uint32_t fi, uint32_t result)
{
    dvd_inflight--;
    int e = entry_of(rd32(fi + 0x30));
    if (e > 0 && (int32_t)result > 0) audio_note_read(paths[e], rd32(fi + 0x18), result);
    wr32(fi + 0x0C, 0);
    wr32(fi + 0x20, result);
    uint32_t cb = rd32(fi + 0x38);
    if (cb) guest_call(ctx, cb, result, fi);
    thread_wake(DVD_KEY(fi));
    thread_wake(DVD_KEY_ANY);
}

// With the profiler on, a guest wait for the disc of over 20 ms goes to the log: who waits, and who else ran.
static void wait_log(const char *what, uint64_t t0, uint32_t r0, uint32_t lr)
{
    static int lines;
    if (!settings.profiler) return;
    double ms = (rt_host_ns() - t0) / 1e6;
    if (ms < 20 || lines >= 400) return;
    lines++;
    int bp, n = sched_others_ready(&bp);
    printf("dvdwait: %.1f ms %s, thread %08x prio %d (main %08x prio %d), %d other threads ready, best prio %d, from %08x, %u frames meanwhile\n",
           ms, what, self->ga, self->prio, threads[0].ga, threads[0].prio, n, n ? bp : 0, lr, vi_retrace_count - r0);
}

HLE(8033ff48)
{
    HLE_ENTER(8033ff48);
    uint32_t cb = ctx->r[3];
    // A game that polls its read sleeps 3 ms when it is busy. Here the thread sleeps until the read is done,
    // and lower priority threads run meanwhile, as on the Wii.
    if (rd32(cb + 0xC) == 1) {
        uint64_t t0 = rt_host_ns();
        uint32_t r0 = vi_retrace_count;
        irq_check(ctx, 1);
        if (rd32(cb + 0xC) == 1 && dvd_async() && !sched_in_irq() && dvd_pending(cb)) {
            thread_block(DVD_KEY(cb));
            int e = entry_of(rd32(cb + 0x30));
            char what[300];
            snprintf(what, sizeof what, "for a read of %s", e >= 0 ? paths[e] : "?");
            wait_log(what, t0, r0, ctx->lr);
        } else {
            thread_yield();
        }
    }
    int32_t st = (int32_t)rd32(cb + 0xC);
    ctx->r[3] = st == 3 ? 1 : (uint32_t)st;
}

HLE(80340470)
{
    HLE_ENTER(80340470);
    ctx->r[3] = 0;
}

// DVDGetDriveStatus: busy while a read waits for its completion interrupt.
HLE(80340010)
{
    HLE_ENTER(80340010);
    // only a poll loop counts: a gap of 5 ms between polls starts the count again
    static uint64_t busy_t0, last;
    static uint32_t busy_r0;
    static gthread *last_t;
    uint64_t now = rt_host_ns();
    if (dvd_inflight) irq_check(ctx, 1);
    // a second poll from the same thread inside 5 ms is a wait loop: sleep until the next read is done
    if (dvd_inflight && last_t == self && now - last <= 5000000 && dvd_async() && !sched_in_irq() && dvd_busy()) {
        thread_block(DVD_KEY_ANY);
        now = last = rt_host_ns();
    }
    last_t = self;
    ctx->r[3] = dvd_inflight ? 1 : 0;
    if (now - last > 5000000) busy_t0 = 0;
    last = now;
    if (dvd_inflight && !busy_t0) { busy_t0 = now; busy_r0 = vi_retrace_count; }
    if (!dvd_inflight && busy_t0) { wait_log("for an idle drive", busy_t0, busy_r0, ctx->lr); busy_t0 = 0; }
}
