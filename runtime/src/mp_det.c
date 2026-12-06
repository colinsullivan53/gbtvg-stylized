// mp_det.c: deterministic mode: guest clock from guest work, host pacer, guest RAM hashes
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include "rt.h"
#include "sched.h"
#include "mp_det.h"

int mp_det;
uint64_t mp_det_k = 1, mp_det_skipped;

static const char *hash_path;
static unsigned hash_every = 1;
static int hash_at_tick;
static long dump_at = -1;
static uint64_t max_lag_ns = 200000000ull;
static uint64_t pace_ns0, pace_g0, lag_dropped_ns, slept_ns, sleeps;

int mp_arg(int argc, char **argv, int *i)
{
    const char *a = argv[*i];
    if (!strcmp(a, "--deterministic")) { mp_det = 1; return 1; }
    if (*i + 1 >= argc) return 0;
    if (!strcmp(a, "--det-k")) { mp_det_k = strtoull(argv[++*i], 0, 10); return 1; }
    if (!strcmp(a, "--det-hash")) { hash_path = argv[++*i]; return 1; }
    return 0;
}

static const char *env(const char *n) { const char *s = getenv(n); return s && *s ? s : 0; }

void mp_det_init(void)
{
    const char *s;
    if ((s = env("GBWII_DET"))) mp_det |= atoi(s) != 0;
    if ((s = env("GBWII_DET_K"))) mp_det_k = strtoull(s, 0, 10);
    if (!mp_det_k) mp_det_k = 1;
    if (!hash_path) hash_path = env("GBWII_HASH");
    if ((s = env("GBWII_HASH_EVERY")) && atoi(s) > 0) hash_every = (unsigned)atoi(s);
    if ((s = env("GBWII_HASH_AT"))) hash_at_tick = !strcmp(s, "tick");
    if ((s = env("GBWII_HASH_DUMP"))) dump_at = atol(s);
    if ((s = env("GBWII_DET_MAXLAG_MS"))) max_lag_ns = strtoull(s, 0, 10) * 1000000ull;
    if (!mp_det) return;
    printf("mp: deterministic mode, %llu guest ticks per entry, pacer %s, hash %s every %u %s\n", (unsigned long long)mp_det_k,
           rt_speed ? "on" : "off", hash_path ? hash_path : "off", hash_every, hash_at_tick ? "input ticks" : "retraces");
    atexit(mp_det_report);
}

void mp_det_report(void)
{
    static int done;
    if (done || !mp_det) return;
    done = 1;
    fprintf(stderr, "mp: guest ticks %llu, skipped %llu, pacer slept %llu ms in %llu sleeps, dropped %llu ms of lag\n",
            (unsigned long long)(rt_ticks() - RT_TB_START), (unsigned long long)mp_det_skipped,
            (unsigned long long)(slept_ns / 1000000), (unsigned long long)sleeps, (unsigned long long)(lag_dropped_ns / 1000000));
}

static void host_sleep(uint64_t ns)
{
#ifdef _WIN32
    // timeBeginPeriod(1) is set by the platform layer
    Sleep((DWORD)(ns / 1000000));
#else
    struct timespec ts = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
    nanosleep(&ts, 0);
#endif
}

// Wall time for guest tick g is the anchor plus g at 60.75 MHz times --speed. --speed 0 runs unpaced.
static void pace_to(uint64_t g)
{
    if (!rt_speed) return;
    uint64_t now = rt_host_ns();
    if (!pace_ns0) { pace_ns0 = now; pace_g0 = g; return; }
    uint64_t want = pace_ns0 + (g - pace_g0) * 4000u / (243u * rt_speed);
    if (want + max_lag_ns < now) {
        // A long host stall: keep max_lag of catch-up and drop the rest, so no long fast-forward follows.
        uint64_t drop = now - want - max_lag_ns;
        pace_ns0 += drop;
        lag_dropped_ns += drop;
        return;
    }
#ifdef _WIN32
    uint64_t slack = 1000000;
#else
    uint64_t slack = 200000;
#endif
    if (want > now + slack) {
        host_sleep(want - now);
        uint64_t t = rt_host_ns();
        slept_ns += t - now;
        sched_idle_ns += t - now;
        sleeps++;
    }
}

void mp_det_pace(void) { pace_to(rt_ticks()); }

void mp_det_skip_to(uint64_t t)
{
    uint64_t now = rt_ticks();
    if (t <= now) return;
    pace_to(t);
    mp_det_skipped += t - now;
}

// ---- hashes ----

typedef struct { uint32_t lo, hi; } range;
static range excl[256];
static int nexcl;

void mp_hash_exclude(uint32_t addr, uint32_t len)
{
    uint32_t lo = PPC_PHYS(addr), hi = lo + len;
    if (!len) return;
    for (int i = 0; i < nexcl; i++)
        if (lo <= excl[i].hi && excl[i].lo <= hi) {
            if (lo >= excl[i].lo && hi <= excl[i].hi) return;
            excl[i].lo = lo < excl[i].lo ? lo : excl[i].lo;
            excl[i].hi = hi > excl[i].hi ? hi : excl[i].hi;
            printf("mp: hash skips %08x..%08x\n", excl[i].lo, excl[i].hi);
            return;
        }
    if (nexcl == 256) { rt_once(0, "mp: hash exclusion list full"); return; }
    excl[nexcl++] = (range){ lo, hi };
    printf("mp: hash skips %08x..%08x\n", lo, hi);
}

static uint64_t hash_bytes(const uint64_t *p, size_t n)
{
    uint64_t h0 = 0x9E3779B97F4A7C15ull, h1 = 1, h2 = 2, h3 = 3;
    for (size_t i = 0; i < n / 8; i += 4) {
        h0 = (h0 ^ p[i]) * 0x100000001B3ull;
        h1 = (h1 ^ p[i + 1]) * 0x100000001B3ull;
        h2 = (h2 ^ p[i + 2]) * 0x100000001B3ull;
        h3 = (h3 ^ p[i + 3]) * 0x100000001B3ull;
    }
    return h0 ^ (h1 * 3) ^ (h2 * 5) ^ (h3 * 7);
}

static uint32_t block_phys(int b) { return b < 24 ? (uint32_t)b << 20 : 0x10000000u + ((uint32_t)(b - 24) << 20); }

void mp_hash_ram(uint64_t out[MP_HASH_BLOCKS]) { mp_hash_blocks(out, 0, MP_HASH_BLOCKS); }

void mp_hash_blocks(uint64_t out[MP_HASH_BLOCKS], int first, int count)
{
    static uint64_t tmp[(1u << 20) / 8];
    for (int b = first; b < first + count && b < MP_HASH_BLOCKS; b++) {
        uint32_t lo = block_phys(b), hi = lo + (1u << 20);
        const uint64_t *p = (const uint64_t *)(gmem + lo);
        int copied = 0;
        for (int i = 0; i < nexcl; i++) {
            if (excl[i].hi <= lo || excl[i].lo >= hi) continue;
            if (!copied) { memcpy(tmp, p, sizeof tmp); copied = 1; p = tmp; }
            uint32_t a = excl[i].lo > lo ? excl[i].lo : lo, e = excl[i].hi < hi ? excl[i].hi : hi;
            memset((uint8_t *)tmp + (a - lo), 0, e - a);
        }
        out[b] = hash_bytes(p, 1u << 20);
    }
}

// File: "GBWH", version, block count, block shift; then per point: retrace, input tick, guest ticks, calls, hashes.
static FILE *hf;
static uint32_t cur_tick;

static void dump(uint32_t n)
{
    char p[1200];
    snprintf(p, sizeof p, "%s.%u.mem", hash_path ? hash_path : "gbwii_hash", n);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fwrite(gmem, 1, 0x1800000, f);
    fwrite(gmem + 0x10000000, 1, 0x4000000, f);
    fclose(f);
    printf("mp: wrote %s (MEM1 then MEM2)\n", p);
}

static void hash_point(uint32_t n)
{
    if ((long)n == dump_at) dump(n);
    if (!hash_path || n % hash_every) return;
    if (!hf) {
        static int failed;
        if (failed) return;
        if (!(hf = fopen(hash_path, "wb"))) { failed = 1; fprintf(stderr, "mp: cannot write %s\n", hash_path); return; }
        uint32_t h[4] = { 0x48574247u, 1, MP_HASH_BLOCKS, 20 };
        fwrite(h, sizeof h, 1, hf);
    }
    uint64_t rec[4 + MP_HASH_BLOCKS];
    rec[0] = vi_retrace_count;
    rec[1] = cur_tick;
    rec[2] = rt_ticks();
    rec[3] = rt_calls;
    mp_hash_ram(rec + 4);
    fwrite(rec, sizeof rec, 1, hf);
    static unsigned recs;
    if (++recs % 60 == 0) fflush(hf);
}

void mp_det_retrace(uint32_t n) { if (mp_det && !hash_at_tick) hash_point(n); }

void mp_det_tick(uint32_t tick)
{
    cur_tick = tick;
    if (mp_det && hash_at_tick) hash_point(tick);
}
