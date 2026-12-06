// hle_os.c: HLE of the OS layer: boot, interrupts, time, report, cache, threads, mutexes, messages, alarms
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "rt.h"
#include "sched.h"
#include "mp_det.h"

// ---- boot: hardware set-up that has no host meaning ----
NOP(80006594, "__init_hardware")
NOP(8033a814, "DBInit")
NOP(800062b4, "__check_pad3")
NOP(8037a990, "OSExceptionInit")
NOP(80383774, "__OSInitSystemCall")
NOP(8037ae68, "__OSInitAlarm")
NOP(80380bc8, "__OSInterruptInit")
NOP(8037ced4, "__OSContextInit")
NOP(8037c55c, "__OSCacheInit")
NOP(80345b84, "EXIInit")
NOP(8038cb28, "SIInit")
NOP(80382da0, "__OSInitSram")
NOP(8037c008, "__OSInitAudioSystem")
NOP(802fbdac, "TRKInitializeTarget")
NOP(8036f370, "IPCCltInit")
NOP(80385e20, "__OSInitSTM")
NOP(80386c00, "OSInit IOS version check")
NOP(803879c0, "OSPlayTime init")
NOP(80381cfc, "OSInit MI protection set-up")
STUB(8038a32c, "SCCheckStatus", 0)
STUB(803417b0, "DVD disc check in OSInit", 1)
STUB(8033fe70, "DVDInquiryAsync", 1)


// ---- interrupts: the EE bit of the thread's MSR is the global lock ----
HLE(80380b58)
{
    HLE_ENTER(80380b58);
    ctx->r[3] = (ctx->msr >> 15) & 1;
    ctx->msr &= ~0x8000u;
}

HLE(80380b6c)
{
    HLE_ENTER(80380b6c);
    uint32_t was = (ctx->msr >> 15) & 1;
    ctx->msr |= 0x8000u;
    ctx->r[3] = was;
    if (!was) irq_enabled_again(ctx);
}

HLE(80380b80)
{
    HLE_ENTER(80380b80);
    uint32_t was = (ctx->msr >> 15) & 1;
    if (ctx->r[3]) ctx->msr |= 0x8000u; else ctx->msr &= ~0x8000u;
    ctx->r[3] = was;
    if (!was && (ctx->msr & 0x8000u)) irq_enabled_again(ctx);
}

NOP(80380ba4, "__OSSetInterruptHandler")

// ---- time ----
HLE(803855d4) { HLE_ENTER(803855d4); uint64_t t = rt_ticks(); ctx->r[3] = (uint32_t)(t >> 32); ctx->r[4] = (uint32_t)t; }
HLE(803855ec) { HLE_ENTER(803855ec); ctx->r[3] = (uint32_t)rt_ticks(); }
HLE(803855f4) { HLE_ENTER(803855f4); uint64_t t = rt_ticks(); ctx->r[3] = (uint32_t)(t >> 32); ctx->r[4] = (uint32_t)t; }

HLE(8038552c)
{
    HLE_ENTER(8038552c);
    uint64_t ticks = (uint64_t)ctx->r[3] << 32 | ctx->r[4];
    uint64_t until = rt_ticks() + ticks;
    // deterministic: jump the guest clock to the wake time or the next event, whichever is first
    while (mp_det && rt_ticks() < until) {
        irq_check(ctx, 1);
        thread_yield();
        uint64_t e = sched_next_event();
        if (rt_ticks() < until) mp_det_skip_to(e && e < until ? e : until);
    }
    while (rt_ticks() < until) {
        struct timespec ts = { 0, 250000 };
        nanosleep(&ts, 0);
        irq_check(ctx, 1);
        thread_yield();
    }
}

// ---- cache: no-ops on a host, except the zeroing one ----
NOP(8037c2dc, "DCFlushRange")
NOP(8037c33c, "DCFlushRangeNoSync")
NOP(8037c2b0, "DCInvalidateRange")
NOP(8037c30c, "DCStoreRange")
NOP(8037c394, "ICInvalidateRange")
NOP(8037c3c8, "ICFlashInvalidate")
NOP(8030d13c, "PPCSync")
HLE(8037c368)
{
    HLE_ENTER(8037c368);
    uint32_t a = ctx->r[3] & ~31u, end = (ctx->r[3] + ctx->r[4] + 31) & ~31u;
    if (ctx->r[4]) memset(gptr(a), 0, end - a);
}

// ---- report ----
// Fetches variadic arguments either from registers (gpr index from r3, fpr from f1) or from a guest va_list.
typedef struct { ppc_ctx *ctx; uint32_t va; int gpr, fpr; uint32_t over; } argp;

static uint32_t arg_int(argp *a)
{
    if (a->gpr < 8) {
        int i = a->gpr++;
        return a->va ? rd32(rd32(a->va + 8) + 4 * i) : a->ctx->r[3 + i];
    }
    uint32_t v = rd32(a->over);
    a->over += 4;
    return v;
}

static uint64_t arg_i64(argp *a)
{
    if (a->gpr < 7) {
        a->gpr = (a->gpr + 1) & ~1;
        uint64_t hi = arg_int(a);
        return hi << 32 | arg_int(a);
    }
    a->gpr = 8;
    a->over = (a->over + 7) & ~7u;
    uint64_t v = (uint64_t)rd32(a->over) << 32 | rd32(a->over + 4);
    a->over += 8;
    return v;
}

static double arg_dbl(argp *a)
{
    if (a->fpr < 8) {
        int i = a->fpr++;
        return a->va ? ppc_u2d(ppc_ld64(gmem, rd32(a->va + 8) + 32 + 8 * i)) : a->ctx->f[1 + i].ps0;
    }
    a->over = (a->over + 7) & ~7u;
    double d = ppc_u2d(ppc_ld64(gmem, a->over));
    a->over += 8;
    return d;
}

void guest_format(ppc_ctx *ctx, char *out, size_t n, uint32_t fmt, int gpr, int fpr, uint32_t va)
{
    argp a = { ctx, va, gpr, fpr, 0 };
    if (va) { a.gpr = rd8(va); a.fpr = rd8(va + 1); a.over = rd32(va + 4); }
    else a.over = ctx->r[1] + 8;
    size_t o = 0;
    for (uint32_t p = fmt; o + 1 < n; p++) {
        char c = (char)rd8(p);
        if (!c) break;
        if (c != '%') { out[o++] = c; continue; }
        char spec[32];
        int k = 0, lng = 0;
        spec[k++] = '%';
        for (p++; k < 20; p++) {
            c = (char)rd8(p);
            if (c == '*') { k += snprintf(spec + k, sizeof spec - k, "%d", (int)arg_int(&a)); continue; }
            if (c == 'l') { lng++; continue; }
            if (c == 'h' || c == 'z' || c == 't' || c == 'j') continue;
            if (strchr("-+ #0123456789.", c)) { spec[k++] = c; continue; }
            break;
        }
        char tmp[512];
        tmp[0] = 0;
        if (c == 'd' || c == 'i') {
            if (lng >= 2) { spec[k++] = 'l'; spec[k++] = 'l'; spec[k++] = c; spec[k] = 0; snprintf(tmp, sizeof tmp, spec, (long long)arg_i64(&a)); }
            else { spec[k++] = c; spec[k] = 0; snprintf(tmp, sizeof tmp, spec, (int)arg_int(&a)); }
        } else if (strchr("uxXo", c)) {
            if (lng >= 2) { spec[k++] = 'l'; spec[k++] = 'l'; spec[k++] = c; spec[k] = 0; snprintf(tmp, sizeof tmp, spec, (unsigned long long)arg_i64(&a)); }
            else { spec[k++] = c; spec[k] = 0; snprintf(tmp, sizeof tmp, spec, arg_int(&a)); }
        } else if (c == 'p') {
            snprintf(tmp, sizeof tmp, "%08x", arg_int(&a));
        } else if (c == 'c') {
            spec[k++] = 'c'; spec[k] = 0; snprintf(tmp, sizeof tmp, spec, (int)arg_int(&a));
        } else if (c == 's') {
            uint32_t s = arg_int(&a);
            char str[400];
            int i = 0;
            if (s) for (; i < 399 && rd8(s + i); i++) str[i] = (char)rd8(s + i);
            str[i] = 0;
            spec[k++] = 's'; spec[k] = 0;
            snprintf(tmp, sizeof tmp, spec, s ? str : "(null)");
        } else if (strchr("fFeEgGaA", c)) {
            spec[k++] = c; spec[k] = 0; snprintf(tmp, sizeof tmp, spec, arg_dbl(&a));
        } else if (c == '%') {
            strcpy(tmp, "%");
        } else {
            snprintf(tmp, sizeof tmp, "%%%c", c);
            if (!c) p--;
        }
        for (char *t = tmp; *t && o + 1 < n; t++) out[o++] = *t;
    }
    out[o] = 0;
}

static void report_out(const char *s)
{
    fputs(s, stdout);
    fflush(stdout);
}

HLE(8037cf1c)
{
    HLE_ENTER(8037cf1c);
    char buf[2048];
    guest_format(ctx, buf, sizeof buf, ctx->r[3], 1, 0, 0);
    report_out(buf);
}

HLE(8037cfa8)
{
    HLE_ENTER(8037cfa8);
    char buf[2048];
    guest_format(ctx, buf, sizeof buf, ctx->r[3], 0, 0, ctx->r[4]);
    report_out(buf);
}

// MSL printf and vprintf.
HLE(802ef278) { HLE_ENTER(802ef278); char buf[2048]; guest_format(ctx, buf, sizeof buf, ctx->r[3], 1, 0, 0); report_out(buf); ctx->r[3] = (uint32_t)strlen(buf); }
HLE(802ef344) { HLE_ENTER(802ef344); char buf[2048]; guest_format(ctx, buf, sizeof buf, ctx->r[3], 0, 0, ctx->r[4]); report_out(buf); ctx->r[3] = (uint32_t)strlen(buf); }

// Game OSPanic(file, line, fmt, ...).
HLE(8000f524)
{
    HLE_ENTER(8000f524);
    char buf[2048], file[256];
    int i = 0;
    for (; i < 255 && rd8(ctx->r[3] + i); i++) file[i] = (char)rd8(ctx->r[3] + i);
    file[i] = 0;
    guest_format(ctx, buf, sizeof buf, ctx->r[5], 3, 0, 0);
    rt_fatal(ctx, "OSPanic %s:%d: %s", file, ctx->r[4], buf);
}

HLE(8037efc0)
{
    HLE_ENTER(8037efc0);
    char buf[2048];
    int i = 0;
    for (; i < 2047 && rd8(ctx->r[5] + i); i++) buf[i] = (char)rd8(ctx->r[5] + i);
    buf[i] = 0;
    rt_fatal(ctx, "OSFatal: %s", buf);
}

NOP(80385c48, "OSSetResetCallback")
NOP(80385d34, "OSSetPowerCallback")
HLE(803829e4) { HLE_ENTER(803829e4); rt_fatal(ctx, "OSReturnToMenu"); }
HLE(80382a24) { HLE_ENTER(80382a24); rt_fatal(ctx, "OSReturnToDataManager"); }
HLE(8038256c) { HLE_ENTER(8038256c); rt_fatal(ctx, "OSRebootSystem"); }
STUB(80382c1c, "OSGetResetCode", 0)

// ---- threads ----
HLE(80384040)
{
    HLE_ENTER(80384040);
    uint32_t t = ctx->r[3], entry = ctx->r[4], param = ctx->r[5], stack = ctx->r[6], size = ctx->r[7];
    int prio = (int)ctx->r[8];
    uint16_t attr = (uint16_t)ctx->r[9];
    printf("os: OSCreateThread %08x entry %08x param %08x stack %08x size %x prio %d attr %d (from %08x)\n",
           t, entry, param, stack, size, prio, attr, ctx->lr - 4);
    if (prio < 0 || prio > 31) { ctx->r[3] = 0; return; }
    memset(gptr(t), 0, 0x318);
    wr16(t + 0x2C8, 1);
    wr16(t + 0x2CA, attr & 1);
    wr32(t + 0x2CC, 1);
    wr32(t + 0x2D0, (uint32_t)prio);
    wr32(t + 0x2D4, (uint32_t)prio);
    wr32(t + 0x2D8, 0xFFFFFFFFu);
    wr32(t + 0x304, stack);
    wr32(t + 0x308, stack - size);
    wr32(stack - size, 0xDEADBEEFu);
    gthread *g = thread_of(t);
    if (!g) g = thread_new(t, entry, prio);
    g->entry = entry; g->prio = prio; g->state = TS_READY; g->suspend = 1; g->started = 0;
    memset(&g->ctx, 0, sizeof g->ctx);
    g->ctx.r[1] = (stack - 8) & ~7u;
    wr32(g->ctx.r[1], 0);
    g->ctx.r[2] = 0x80771060u;
    g->ctx.r[13] = 0x8076CDA0u;
    g->ctx.r[3] = param;
    g->ctx.msr = 0x8000u | 0x2000u;
    memcpy(g->ctx.gqr, ctx->gqr, sizeof g->ctx.gqr);
    ctx->r[3] = 1;
}

HLE(803846b0)
{
    HLE_ENTER(803846b0);
    gthread *g = thread_of(ctx->r[3]);
    if (!g) { rt_once(ctx->r[3], "OSResumeThread on an unknown thread"); ctx->r[3] = 0; return; }
    int prev = g->suspend;
    if (g->suspend > 0) g->suspend--;
    wr32(g->ga + 0x2CC, (uint32_t)g->suspend);
    ctx->r[3] = (uint32_t)prev;
    if (g->suspend == 0 && g->state == TS_READY && g->prio < self->prio) thread_preempt();
}

HLE(80384948)
{
    HLE_ENTER(80384948);
    gthread *g = thread_of(ctx->r[3]);
    if (!g) { ctx->r[3] = 0; return; }
    int prev = g->suspend++;
    wr32(g->ga + 0x2CC, (uint32_t)g->suspend);
    ctx->r[3] = (uint32_t)prev;
    if (g == self) sched_run();
}

HLE(80384adc) { HLE_ENTER(80384adc); thread_block(ctx->r[3]); }
HLE(80384bc8) { HLE_ENTER(80384bc8); thread_wake(ctx->r[3]); }
HLE(80384004) { HLE_ENTER(80384004); thread_yield(); }
HLE(803842ac) { HLE_ENTER(803842ac); thread_exit(ctx->r[3]); }
HLE(80383a6c) { HLE_ENTER(80383a6c); ctx->r[3] = self->ga; }
HLE(80383a5c) { HLE_ENTER(80383a5c); wr32(ctx->r[3], 0); wr32(ctx->r[3] + 4, 0); }
NOP(80384570, "OSDetachThread")

HLE(80384390)
{
    HLE_ENTER(80384390);
    gthread *g = thread_of(ctx->r[3]);
    if (!g) return;
    if (g == self) thread_exit(0);
    g->state = TS_DONE;
    wr16(g->ga + 0x2C8, 8);
}

HLE(80383a78)
{
    HLE_ENTER(80383a78);
    gthread *g = thread_of(ctx->r[3]);
    ctx->r[3] = !g || g->state == TS_DONE;
}

HLE(80384cbc)
{
    HLE_ENTER(80384cbc);
    gthread *g = thread_of(ctx->r[3]);
    if (!g) { ctx->r[3] = 0; return; }
    g->prio = (int)ctx->r[4];
    wr32(g->ga + 0x2D0, ctx->r[4]);
    wr32(g->ga + 0x2D4, ctx->r[4]);
    ctx->r[3] = 1;
    thread_preempt();
}

HLE(80384d54) { HLE_ENTER(80384d54); int n = 0; for (int i = 0; i < nthreads; i++) n += threads[i].state != TS_DONE; ctx->r[3] = (uint32_t)n; }

// ---- mutex: queue +0, owner +8, count +0xC ----
HLE(80381dc8) { HLE_ENTER(80381dc8); memset(gptr(ctx->r[3]), 0, 0x18); }

HLE(80381e00)
{
    HLE_ENTER(80381e00);
    uint32_t m = ctx->r[3];
    for (;;) {
        uint32_t owner = rd32(m + 8);
        if (owner == 0 || owner == self->ga) {
            wr32(m + 8, self->ga);
            wr32(m + 0xC, rd32(m + 0xC) + 1);
            return;
        }
        thread_block(m);
    }
}

HLE(80381edc)
{
    HLE_ENTER(80381edc);
    uint32_t m = ctx->r[3];
    if (rd32(m + 8) != self->ga) return;
    uint32_t n = rd32(m + 0xC) - 1;
    wr32(m + 0xC, n);
    if (n == 0) { wr32(m + 8, 0); thread_wake(m); }
}

HLE(80382010)
{
    HLE_ENTER(80382010);
    uint32_t m = ctx->r[3], owner = rd32(m + 8);
    if (owner == 0 || owner == self->ga) {
        wr32(m + 8, self->ga);
        wr32(m + 0xC, rd32(m + 0xC) + 1);
        ctx->r[3] = 1;
    } else ctx->r[3] = 0;
}

NOP(80381fa4, "__OSUnlockAllMutex")

// ---- message queue: send queue +0, receive queue +8, array +0x10, count +0x14, first +0x18, used +0x1C ----
HLE(803812f4)
{
    HLE_ENTER(803812f4);
    uint32_t q = ctx->r[3];
    memset(gptr(q), 0, 0x10);
    wr32(q + 0x10, ctx->r[4]);
    wr32(q + 0x14, ctx->r[5]);
    wr32(q + 0x18, 0);
    wr32(q + 0x1C, 0);
}

HLE(80381354)
{
    HLE_ENTER(80381354);
    uint32_t q = ctx->r[3], msg = ctx->r[4], flags = ctx->r[5];
    while (rd32(q + 0x1C) >= rd32(q + 0x14)) {
        if (!(flags & 1)) { ctx->r[3] = 0; return; }
        thread_block(q);
    }
    uint32_t cnt = rd32(q + 0x14), first = rd32(q + 0x18), used = rd32(q + 0x1C);
    wr32(rd32(q + 0x10) + 4 * ((first + used) % cnt), msg);
    wr32(q + 0x1C, used + 1);
    ctx->r[3] = 1;
    thread_wake(q + 8);
}

HLE(8038141c)
{
    HLE_ENTER(8038141c);
    uint32_t q = ctx->r[3], out = ctx->r[4], flags = ctx->r[5];
    while (rd32(q + 0x1C) == 0) {
        if (!(flags & 1)) { ctx->r[3] = 0; return; }
        thread_block(q + 8);
    }
    uint32_t cnt = rd32(q + 0x14), first = rd32(q + 0x18), used = rd32(q + 0x1C);
    if (out) wr32(out, rd32(rd32(q + 0x10) + 4 * first));
    wr32(q + 0x18, (first + 1) % cnt);
    wr32(q + 0x1C, used - 1);
    ctx->r[3] = 1;
    thread_wake(q);
}

HLE(803814f8)
{
    HLE_ENTER(803814f8);
    uint32_t q = ctx->r[3], msg = ctx->r[4], flags = ctx->r[5];
    while (rd32(q + 0x1C) >= rd32(q + 0x14)) {
        if (!(flags & 1)) { ctx->r[3] = 0; return; }
        thread_block(q);
    }
    uint32_t cnt = rd32(q + 0x14), first = (rd32(q + 0x18) + cnt - 1) % cnt;
    wr32(rd32(q + 0x10) + 4 * first, msg);
    wr32(q + 0x18, first);
    wr32(q + 0x1C, rd32(q + 0x1C) + 1);
    ctx->r[3] = 1;
    thread_wake(q + 8);
}

// ---- alarms: OSAlarm handler +0, period +0x18, start +0x20 ----
HLE(8037b120)
{
    HLE_ENTER(8037b120);
    uint64_t tick = (uint64_t)ctx->r[5] << 32 | ctx->r[6];
    wr32(ctx->r[3] + 0x18, 0); wr32(ctx->r[3] + 0x1C, 0);
    alarm_set(ctx->r[3], rt_ticks() + tick, 0, ctx->r[7]);
}

HLE(8037b190)
{
    HLE_ENTER(8037b190);
    uint64_t start = (uint64_t)ctx->r[5] << 32 | ctx->r[6], period = (uint64_t)ctx->r[7] << 32 | ctx->r[8];
    wr32(ctx->r[3] + 0x18, ctx->r[7]); wr32(ctx->r[3] + 0x1C, ctx->r[8]);
    wr32(ctx->r[3] + 0x20, ctx->r[5]); wr32(ctx->r[3] + 0x24, ctx->r[6]);
    uint64_t now = rt_ticks(), fire = start + period;
    if (period && fire < now) fire += ((now - fire) / period + 1) * period;
    alarm_set(ctx->r[3], fire, period, ctx->r[9]);
}

HLE(8037b214) { HLE_ENTER(8037b214); alarm_cancel(ctx->r[3]); }

// ---- font: the IPL ROM is not there; the buffer stays zero ----
STUB(80380760, "OSInitFont (no ROM font)", 1)
HLE(80383290)
{
    HLE_ENTER(80383290);
    rt_once(0x80383290, "__OSReadROM gives zeros");
    memset(gptr(ctx->r[3]), 0, ctx->r[4]);
    ctx->r[3] = 1;
}
