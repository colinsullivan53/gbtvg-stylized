// crash.c: crash report folder next to the exe: log tail, guest threads, back chains, recent HLE and input
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <process.h>
#else
#include <fcntl.h>
#include <ucontext.h>
#include <unistd.h>
#endif
#include "rt.h"
#include "sched.h"
#include "settings.h"
#include "input.h"
#include "mp_det.h"
#include "mp_session.h"
#include "crash.h"

unsigned rt_hle_recent(uint32_t *out, unsigned n);

#define LOG_TAIL (64u << 10)
#define NIN 240

typedef struct { uint32_t retrace, hold; float stick[2], pos[2]; int key; } in_rec;
static in_rec inputs[NIN];
static unsigned nin;
static int in_crash, test_at = -1, test_segv;

static void test_init(void)
{
    static int done;
    if (done) return;
    done = 1;
    const char *e = getenv("GBWII_TEST_FATAL");
    if (!e || !*e) return;
    test_segv = !strncmp(e, "segv:", 5);
    test_at = atoi(test_segv ? e + 5 : e);
    printf("crash: test mode, %s at retrace %d\n", test_segv ? "host fault" : "fatal error", test_at);
}

void crash_note_input(uint32_t hold, const float stick[2], const float pos[2], int key)
{
    inputs[nin++ % NIN] = (in_rec){vi_retrace_count, hold, {stick[0], stick[1]}, {pos[0], pos[1]}, key};
    test_init();
    if (test_at < 0 || vi_retrace_count < (uint32_t)test_at) return;
    test_at = -1;
    if (!test_segv) rt_fatal(self ? &self->ctx : 0, "test fatal error (GBWII_TEST_FATAL)");
    static volatile uintptr_t bad = 8;
    *(volatile int *)bad = 1;
}

static int make_dir(const char *p)
{
#ifdef _WIN32
    return _mkdir(p);
#else
    return mkdir(p, 0755);
#endif
}

static FILE *open_in(const char *dir, const char *name, const char *mode)
{
    char p[1400];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    return fopen(p, mode);
}

static void copy_file(const char *src, const char *dir, const char *name)
{
    FILE *a = fopen(src, "rb");
    if (!a) return;
    FILE *b = open_in(dir, name, "wb");
    char buf[8192];
    size_t n;
    while (b && (n = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, n, b);
    if (b) fclose(b);
    fclose(a);
}

static int exe_path(char *out, size_t n)
{
#ifdef _WIN32
    DWORD k = GetModuleFileNameA(NULL, out, (DWORD)n);
    return k && k < n ? 0 : -1;
#else
    ssize_t k = readlink("/proc/self/exe", out, n - 1);
    if (k <= 0) return -1;
    out[k] = 0;
    return 0;
#endif
}

// FNV-1a 64 of the exe file: the same value means the same build.
static void build_id(FILE *f)
{
    char p[1100];
    if (exe_path(p, sizeof p)) return;
    FILE *e = fopen(p, "rb");
    if (!e) return;
    uint64_t h = 0xCBF29CE484222325ull, n = 0;
    unsigned char buf[65536];
    size_t k;
    while ((k = fread(buf, 1, sizeof buf, e)) > 0) {
        for (size_t i = 0; i < k; i++) h = (h ^ buf[i]) * 0x100000001B3ull;
        n += k;
    }
    fclose(e);
    fprintf(f, "build: %016llx (%llu bytes, crash.c compiled %s %s)\n", (unsigned long long)h, (unsigned long long)n, __DATE__, __TIME__);
}

static int stack_ok(uint32_t a)
{
    if ((a >> 28) == 8) return PPC_PHYS(a) < 0x01800000u;
    return (a >> 28) == 9 && PPC_PHYS(a) - 0x10000000u < 0x04000000u;
}

static void back_chain(FILE *f, const ppc_ctx *c)
{
    fprintf(f, "  back chain (innermost first): lr %08x", c->lr);
    uint32_t sp = c->r[1];
    for (int i = 0; i < 48; i++) {
        if (!stack_ok(sp) || (sp & 7)) break;
        uint32_t up = rd32(sp);
        if (up <= sp || !stack_ok(up)) break;
        fprintf(f, " %08x", rd32(up + 4));
        sp = up;
    }
    fprintf(f, "\n");
}

static void regs(FILE *f, const ppc_ctx *c)
{
    for (int i = 0; i < 32; i += 8)
        fprintf(f, "  r%-2d %08x %08x %08x %08x %08x %08x %08x %08x\n", i, c->r[i], c->r[i + 1], c->r[i + 2], c->r[i + 3],
                c->r[i + 4], c->r[i + 5], c->r[i + 6], c->r[i + 7]);
    uint32_t cr = 0;
    for (int i = 0; i < 8; i++) cr = cr << 4 | (c->cr[i] & 15);
    fprintf(f, "  lr %08x ctr %08x cr %08x xer ca %u ov %u so %u msr %08x fpscr %08x\n", c->lr, c->ctr, cr, c->ca, c->ov, c->so,
            c->msr, c->fpscr);
    for (int i = 0; i < 32; i += 4)
        fprintf(f, "  f%-2d %-13.6g %-13.6g %-13.6g %-13.6g\n", i, c->f[i].ps0, c->f[i + 1].ps0, c->f[i + 2].ps0, c->f[i + 3].ps0);
    back_chain(f, c);
}

static void write_report(const char *dir, const char *reason, const ppc_ctx *fctx, const char *stamp)
{
    static const char *sn[] = { "?", "ready", "wait", "done" };
    FILE *f = open_in(dir, "report.txt", "w");
    if (!f) return;
    fprintf(f, "gbwii crash report %s\n", stamp);
    fprintf(f, "reason: %s\n", reason);
    build_id(f);
#ifdef _WIN32
    fprintf(f, "platform: windows\n");
#else
    fprintf(f, "platform: linux\n");
#endif
    fprintf(f, "retrace %u, %llu guest calls, deterministic %d, netplay player %d\n", vi_retrace_count,
            (unsigned long long)rt_calls, mp_det, mp_local_player());
    if (fctx) { fprintf(f, "\nfault context:\n"); regs(f, fctx); }
    fprintf(f, "\nguest threads (%d):\n", nthreads);
    for (int i = 0; i < nthreads; i++) {
        const gthread *t = &threads[i];
        int st = t->state >= 0 && t->state <= 3 ? t->state : 0;
        fprintf(f, "thread %d guest %08x entry %08x prio %d suspend %d %s key %08x%s\n", i, t->ga, t->entry, t->prio, t->suspend,
                sn[st], t->wait, t == self ? " (running)" : "");
        regs(f, &t->ctx);
    }
    uint32_t h[64];
    unsigned n = rt_hle_recent(h, 64);
    fprintf(f, "\nlast %u HLE entries (oldest first):", n);
    for (unsigned i = 0; i < n; i++) fprintf(f, "%s%08x", i % 8 ? " " : "\n  ", h[i]);
    unsigned k = nin < NIN ? nin : NIN;
    fprintf(f, "\n\nlast %u input polls (retrace hold stick pointer key):\n", k);
    for (unsigned i = nin - k; i != nin; i++) {
        const in_rec *r = &inputs[i % NIN];
        fprintf(f, "  %6u %08x %+.2f %+.2f %+.2f %+.2f %d\n", r->retrace, r->hold, (double)r->stick[0], (double)r->stick[1],
                (double)r->pos[0], (double)r->pos[1], r->key);
    }
    fclose(f);
}

// The last LOG_TAIL bytes of stdout and stderr when they go to a file (the launcher's gbwii.log, run.sh).
static void log_tail(const char *dir)
{
    FILE *o = open_in(dir, "log_tail.txt", "wb");
    if (!o) return;
    fflush(stdout);
    fflush(stderr);
#ifdef _WIN32
    DWORD ids[2] = { STD_OUTPUT_HANDLE, STD_ERROR_HANDLE };
    char seen[2][1100] = { "", "" };
    for (int i = 0; i < 2; i++) {
        HANDLE h = GetStdHandle(ids[i]);
        char p[1100];
        if (h == INVALID_HANDLE_VALUE || !h || GetFileType(h) != FILE_TYPE_DISK) continue;
        if (!GetFinalPathNameByHandleA(h, p, sizeof p, 0)) continue;
        if (i && !strcmp(p, seen[0])) continue;
        snprintf(seen[i], sizeof seen[i], "%s", p);
        HANDLE r = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0, OPEN_EXISTING, 0, 0);
        if (r == INVALID_HANDLE_VALUE) continue;
        LARGE_INTEGER sz, at;
        GetFileSizeEx(r, &sz);
        at.QuadPart = sz.QuadPart > LOG_TAIL ? sz.QuadPart - LOG_TAIL : 0;
        SetFilePointerEx(r, at, 0, FILE_BEGIN);
        fprintf(o, "== %s (last %u KB) ==\n", p, LOG_TAIL >> 10);
        static char buf[LOG_TAIL];
        DWORD got = 0;
        if (ReadFile(r, buf, LOG_TAIL, &got, 0)) fwrite(buf, 1, got, o);
        CloseHandle(r);
    }
#else
    struct stat s[2];
    for (int i = 0; i < 2; i++) {
        char p[64], name[1100];
        if (fstat(1 + i, &s[i]) || !S_ISREG(s[i].st_mode)) { s[i].st_ino = 0; continue; }
        if (i && s[0].st_ino == s[1].st_ino && s[0].st_dev == s[1].st_dev) continue;
        snprintf(p, sizeof p, "/proc/self/fd/%d", 1 + i);
        ssize_t k = readlink(p, name, sizeof name - 1);
        name[k > 0 ? k : 0] = 0;
        int fd = open(p, O_RDONLY);
        if (fd < 0) continue;
        off_t at = s[i].st_size > (off_t)LOG_TAIL ? s[i].st_size - (off_t)LOG_TAIL : 0;
        lseek(fd, at, SEEK_SET);
        fprintf(o, "== %s (last %u KB) ==\n", name, LOG_TAIL >> 10);
        static char buf[LOG_TAIL];
        ssize_t got = read(fd, buf, LOG_TAIL);
        if (got > 0) fwrite(buf, 1, (size_t)got, o);
        close(fd);
    }
#endif
    fclose(o);
}

static void copy_settings(const char *dir)
{
    char d[1024], p[1300];
    int ok = !rt_exe_dir(d, sizeof d);
    if (settings_path) copy_file(settings_path, dir, "gbwii.ini");
    else if (ok) { snprintf(p, sizeof p, "%s/gbwii.ini", d); copy_file(p, dir, "gbwii.ini"); }
    if (!ok) return;
    snprintf(p, sizeof p, "%s/gbwii_tweaks.ini", d);
    copy_file(p, dir, "gbwii_tweaks.ini");
    if (input_bindings_path) copy_file(input_bindings_path, dir, "input_bindings.txt");
    else { snprintf(p, sizeof p, "%s/input_bindings.txt", d); copy_file(p, dir, "input_bindings.txt"); }
    if (settings.bind_profile[0]) {
        snprintf(p, sizeof p, "%s/input_bindings.%s.txt", d, settings.bind_profile);
        copy_file(p, dir, "input_bindings_profile.txt");
    }
}

static void ram_dump(const char *dir)
{
    FILE *f = open_in(dir, "mem1.bin", "wb");
    if (f) { fwrite(gmem, 1, 0x01800000u, f); fclose(f); }
    f = open_in(dir, "mem2.bin", "wb");
    if (f) { fwrite(gmem + 0x10000000u, 1, 0x04000000u, f); fclose(f); }
}

void crash_report(const char *reason, const ppc_ctx *fctx)
{
    if (!settings.crash_report || __atomic_exchange_n(&in_crash, 1, __ATOMIC_SEQ_CST)) return;
    char base[1024], dir[1200], stamp[32];
    if (rt_exe_dir(base, sizeof base)) snprintf(base, sizeof base, ".");
    time_t now = time(0);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", &tmv);
    snprintf(dir, sizeof dir, "%s/crash", base);
    make_dir(dir);
    snprintf(dir, sizeof dir, "%s/crash/%s", base, stamp);
    for (int k = 2; make_dir(dir) && k < 100; k++) snprintf(dir, sizeof dir, "%s/crash/%s_%d", base, stamp, k);
    fprintf(stderr, "crash: writing the report to %s\n", dir);
    write_report(dir, reason, fctx, stamp);
    copy_settings(dir);
    if (settings.crash_ram_dump && gmem) ram_dump(dir);
    log_tail(dir);
    fprintf(stderr, "crash: report written to %s\n", dir);
#ifdef _WIN32
    char m[1600];
    for (char *q = dir; *q; q++) if (*q == '/') *q = '\\';
    snprintf(m, sizeof m, "gbwii stopped with an error:\n%s\n\nA crash report is in this folder:\n%s\n\nPlease send the folder with the bug report.",
             reason, dir);
    MessageBoxA(NULL, m, "gbwii crash", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#endif
}

#ifdef _WIN32
static LONG WINAPI on_exception(EXCEPTION_POINTERS *ep)
{
    char r[200];
    const EXCEPTION_RECORD *e = ep->ExceptionRecord;
    uintptr_t pc = (uintptr_t)e->ExceptionAddress, base = (uintptr_t)GetModuleHandleA(NULL);
    snprintf(r, sizeof r, "host exception %08lx at %p (exe offset %llx), address %llx", (unsigned long)e->ExceptionCode,
             e->ExceptionAddress, (unsigned long long)(pc - base),
             (unsigned long long)(e->NumberParameters > 1 ? e->ExceptionInformation[1] : 0));
    fprintf(stderr, "\n%s\n", r);
    crash_report(r, self ? &self->ctx : 0);
    return EXCEPTION_EXECUTE_HANDLER;
}

static void on_abort(int sig)
{
    (void)sig;
    crash_report("abort() in host code", self ? &self->ctx : 0);
    _exit(3);
}
#else
extern char __executable_start;

static void on_fault(int sig, siginfo_t *si, void *uc)
{
    char r[200];
    uintptr_t pc = (uintptr_t)((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP];
    snprintf(r, sizeof r, "host signal %d (%s) at %p (exe offset %llx), address %p", sig, strsignal(sig), (void *)pc,
             (unsigned long long)(pc - (uintptr_t)&__executable_start), si->si_addr);
    fprintf(stderr, "\n%s\n", r);
    crash_report(r, self ? &self->ctx : 0);
    // SA_RESETHAND put the default action back: the same fault ends the process as before
    raise(sig);
}
#endif

void crash_init(void)
{
#ifdef _WIN32
    SetUnhandledExceptionFilter(on_exception);
    signal(SIGABRT, on_abort);
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    static const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (unsigned i = 0; i < sizeof sigs / sizeof sigs[0]; i++) sigaction(sigs[i], &sa, 0);
#endif
}
