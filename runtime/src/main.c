// main.c: loads main.dol, builds the boot context and runs the recompiled __start
// SPDX-License-Identifier: GPL-3.0-or-later
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "rt.h"
#include "gfx.h"
#include "sched.h"
#include "present.h"
#include "audio.h"
#include "settings.h"
#include "mp_det.h"
#include "mp_session.h"
#include "crash.h"
#ifdef _WIN32
#include <windows.h>
#endif

int rt_verbose;
extern const char *dvd_root;
extern unsigned gfx_dump_every, gfx_dump_max;
extern uint64_t dvd_bytes, dvd_reads;
static uint32_t entry;

static void on_signal(int sig)
{
    mp_session_quit();
    fprintf(stderr, "\nsignal %d after %llu guest calls, %u retraces\n", sig, (unsigned long long)rt_calls, vi_retrace_count);
    sched_dump();
    rt_dump_trace();
    mmio_report();
    rt_watch_report();
    audio_close();
    fprintf(stderr, "dvd: %llu reads, %llu bytes\n", (unsigned long long)dvd_reads, (unsigned long long)dvd_bytes);
    _exit(3);
}

// The netplay lobby runs before the guest: the overlay draws it over the empty frame.
static void lobby_xfb(void)
{
    void gl_xfb(int x0, int y0, int w, int h, int dumped, int show);
    gl_xfb(0, 0, 640, 480, 0, 1);
}

static void lobby_frame(void) { gx_present_call(lobby_xfb); }

static void *guest_main(void *arg)
{
    (void)arg;
    // The default thread that __OSThreadInit builds lives at 0x80746E58.
    sched_init_main(0x80746E58u);
    self->stack_top = SCHED_STACK_TOP();
    ppc_ctx *ctx = &self->ctx;
    memset(ctx, 0, sizeof *ctx);
    ctx->r[1] = 0x8077EC90u;
    ctx->r[2] = 0x80771060u;
    ctx->r[13] = 0x8076CDA0u;
    ctx->msr = 0x2000u;
    ctx->lr = 0;
    printf("boot: calling %08x\n", entry);
    ppc_call(ctx, gmem, entry);
    printf("boot: __start returned, r3 %08x\n", ctx->r[3]);
    return 0;
}

static int exists(const char *dir, const char *rel)
{
    char p[1100];
    snprintf(p, sizeof p, "%s/%s", dir, rel);
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != 0;
}

static void no_disc(const char *w)
{
    char m[1400];
    snprintf(m, sizeof m, "No extracted disc found.\nLooked for %s/extracted/sys/main.dol and %s/sys/main.dol.\nUse --root DIR.", w, w);
    fprintf(stderr, "%s\n", m);
#ifdef _WIN32
    MessageBoxA(NULL, m, "gbwii", MB_OK | MB_ICONERROR);
#endif
}

int main(int argc, char **argv)
{
    static char exedir[1024];
    const char *w = rt_exe_dir(exedir, sizeof exedir) ? "." : exedir;
    const char *start = 0, *watch = 0;
    // gbwii.ini first: the options below override it for this run only
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--ini")) settings_path = argv[i + 1];
    settings_load();
    crash_init();
    gfx_scale = settings.gfx_scale;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--trace")) rt_trace_print = 1;
        else if (!strcmp(argv[i], "-v")) rt_verbose = 1;
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) w = argv[++i];
        else if (!strcmp(argv[i], "--entry") && i + 1 < argc) start = argv[++i];
        else if (!strcmp(argv[i], "--watch") && i + 1 < argc) watch = argv[++i];
        else if (!strcmp(argv[i], "--input-script") && i + 1 < argc) { extern const char *input_script_path; input_script_path = argv[++i]; }
        else if (!strcmp(argv[i], "--bindings") && i + 1 < argc) { extern const char *input_bindings_path; input_bindings_path = argv[++i]; }
        else if (audio_arg(argc, argv, &i)) {}
        else if (mp_arg(argc, argv, &i)) {}
        else if (mp_session_arg(argc, argv, &i)) {}
        else if (!strcmp(argv[i], "--local-coop")) settings.local_coop = 1;
        else if (!strcmp(argv[i], "--draw-all")) gfx_draw_every_frame = 1;
        else if (!strcmp(argv[i], "--gfx") && i + 1 < argc) {
            const char *b = argv[++i];
            if (!strcmp(b, "soft")) gfx_backend = GFX_SOFT;
            else if (!strcmp(b, "gl")) gfx_backend = GFX_GL;
            else if (!strcmp(b, "both")) gfx_backend = GFX_BOTH;
            else { fprintf(stderr, "--gfx takes soft, gl or both\n"); return 1; }
        }
        else if (!strcmp(argv[i], "--gfx-scale") && i + 1 < argc) gfx_scale = settings.gfx_scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ini") && i + 1 < argc) i++;
        else if (!strcmp(argv[i], "--speed") && i + 1 < argc) rt_speed = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dump-frames") && i + 1 < argc) {
            // N or N,MAX: write every Nth XFB copy as frames/frame_NNNNN.png next to the exe, at most MAX files
            char *e;
            gfx_dump_every = (unsigned)strtoul(argv[++i], &e, 10);
            if (*e == ',') gfx_dump_max = (unsigned)strtoul(e + 1, 0, 10);
        }
        else if (!strcmp(argv[i], "--dump-from") && i + 1 < argc) {
            // skips the rasterizer before XFB copy N
            extern unsigned gfx_dump_from;
            gfx_dump_from = (unsigned)strtoul(argv[++i], 0, 10);
        }
        else { fprintf(stderr, "usage: gbwii [--trace] [-v] [--root DIR] [--entry HEX] [--watch HEX,HEX] [--speed N] [--no-audio] [--audio-wav FILE] [--dump-frames N[,MAX]] [--input-script FILE] [--bindings FILE] [--gfx soft|gl|both] [--gfx-scale N] [--ini FILE] [--deterministic] [--det-k N] [--det-hash FILE] [--host [PORT]] [--join IP:PORT] [--name NAME] [--lobby] [--local-coop]\n"); return 1; }
    }
#ifdef _WIN32
    // msvcrt treats _IOLBF as full buffering, so a crash would lose the log
    setvbuf(stdout, 0, _IONBF, 0);
#else
    setvbuf(stdout, 0, _IOLBF, 0);
#endif
    // DIR may hold extracted/, or be the extracted folder itself
    static char ex[1024];
    snprintf(ex, sizeof ex, "%s/extracted", w);
    if (!exists(ex, "sys/main.dol")) {
        if (!exists(w, "sys/main.dol")) { no_disc(w); return 1; }
        snprintf(ex, sizeof ex, "%s", w);
    }
    char p[1100];
    snprintf(p, sizeof p, "%s/sys/main.dol", ex);
    entry = mem_load_dol(p);
    if (start) entry = (uint32_t)strtoul(start, 0, 16);
    snprintf(p, sizeof p, "%s/sys", ex);
    mem_setup_lowmem(p);
    static char files[1100];
    snprintf(files, sizeof files, "%s/files", ex);
    dvd_root = files;
    rt_clock_init();
    rt_init_trace();
    for (const char *q = watch; q && *q; ) {
        char *e;
        rt_watch((uint32_t)strtoul(q, &e, 16));
        q = *e ? e + 1 : e;
    }
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
#ifdef _WIN32
    if (plat_win32_start()) { fprintf(stderr, "cannot open the window\n"); return 1; }
    void *hwnd = plat_win32_hwnd();
#else
    pthread_attr_setstacksize(&at, 512u << 20);
    void *hwnd = 0;
#endif
    if (gfx_backend != GFX_SOFT && gfx_gl_start(hwnd)) {
        fprintf(stderr, "gl: cannot start, using the CPU renderer\n");
        gfx_backend = GFX_SOFT;
    }
#ifdef _WIN32
    if (gfx_backend == GFX_GL) plat_win32_gl();
#endif
    if (mp_session_lobby(gfx_backend == GFX_GL ? lobby_frame : 0) < 0) return 1;
    pthread_create(&t, &at, guest_main, 0);
    pthread_join(t, 0);
    return 0;
}
