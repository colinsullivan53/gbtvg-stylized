// gfx_gl.c: OpenGL 3.3 backend: guest-side caches and a render thread that owns the context
// SPDX-License-Identifier: GPL-3.0-or-later
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#include <GL/glcorearb.h>
#include "present.h"
#else
#include <dlfcn.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/glcorearb.h>
#endif
#include "gfx_int.h"
#include "gfx_layout.h"
#include "gfx_gl_glsl.h"
#include "gfx_gl_post.h"
#include "../third_party/smaa/smaa_glsl.h"
#include "../third_party/smaa/AreaTex.h"
#include "../third_party/smaa/SearchTex.h"
#include "rt.h"
#include "sched.h"
#include "settings.h"
#include "ui.h"
#include "game_prompts.h"
#include "gfx_texpack.h"
#include "gfx_interp.h"
#include "prof_hitch.h"
#include "photo_mode.h"

extern uint8_t *gmem;
uint64_t gfx_gl_ns, gfx_gl_wait_ns;
// Render scale: gfx_scale times the supersampling factor. gfx_scale stays the output scale.
static int gl_rs = 1;

// ---- GL entry points (no prototypes come from glcorearb.h, so these names are free) ----

#define GL_FUNCS(X) \
    X(PFNGLGETSTRINGPROC, glGetString) X(PFNGLGETINTEGERVPROC, glGetIntegerv) X(PFNGLGETERRORPROC, glGetError) \
    X(PFNGLENABLEPROC, glEnable) X(PFNGLDISABLEPROC, glDisable) X(PFNGLVIEWPORTPROC, glViewport) \
    X(PFNGLSCISSORPROC, glScissor) X(PFNGLDEPTHFUNCPROC, glDepthFunc) X(PFNGLDEPTHMASKPROC, glDepthMask) \
    X(PFNGLCOLORMASKPROC, glColorMask) X(PFNGLCLEARPROC, glClear) X(PFNGLCLEARCOLORPROC, glClearColor) \
    X(PFNGLCLEARDEPTHPROC, glClearDepth) X(PFNGLREADPIXELSPROC, glReadPixels) X(PFNGLPIXELSTOREIPROC, glPixelStorei) \
    X(PFNGLDRAWARRAYSPROC, glDrawArrays) X(PFNGLGENTEXTURESPROC, glGenTextures) X(PFNGLDELETETEXTURESPROC, glDeleteTextures) \
    X(PFNGLBINDTEXTUREPROC, glBindTexture) X(PFNGLTEXIMAGE2DPROC, glTexImage2D) X(PFNGLTEXSUBIMAGE2DPROC, glTexSubImage2D) \
    X(PFNGLTEXPARAMETERIPROC, glTexParameteri) X(PFNGLLOGICOPPROC, glLogicOp) X(PFNGLFINISHPROC, glFinish) \
    X(PFNGLACTIVETEXTUREPROC, glActiveTexture) X(PFNGLBLENDFUNCSEPARATEPROC, glBlendFuncSeparate) \
    X(PFNGLBLENDEQUATIONSEPARATEPROC, glBlendEquationSeparate) X(PFNGLGENBUFFERSPROC, glGenBuffers) \
    X(PFNGLBINDBUFFERPROC, glBindBuffer) X(PFNGLBUFFERDATAPROC, glBufferData) X(PFNGLBUFFERSUBDATAPROC, glBufferSubData) \
    X(PFNGLBINDBUFFERRANGEPROC, glBindBufferRange) X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray) X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) \
    X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray) X(PFNGLCREATESHADERPROC, glCreateShader) \
    X(PFNGLSHADERSOURCEPROC, glShaderSource) X(PFNGLCOMPILESHADERPROC, glCompileShader) \
    X(PFNGLGETSHADERIVPROC, glGetShaderiv) X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram) X(PFNGLATTACHSHADERPROC, glAttachShader) \
    X(PFNGLLINKPROGRAMPROC, glLinkProgram) X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) \
    X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog) X(PFNGLUSEPROGRAMPROC, glUseProgram) \
    X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation) X(PFNGLUNIFORM1IPROC, glUniform1i) \
    X(PFNGLUNIFORM4IPROC, glUniform4i) X(PFNGLGETUNIFORMBLOCKINDEXPROC, glGetUniformBlockIndex) \
    X(PFNGLUNIFORMBLOCKBINDINGPROC, glUniformBlockBinding) X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D) \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer) \
    X(PFNGLDRAWBUFFERSPROC, glDrawBuffers) X(PFNGLREADBUFFERPROC, glReadBuffer) \
    X(PFNGLVERTEXATTRIBIPOINTERPROC, glVertexAttribIPointer) X(PFNGLDRAWELEMENTSPROC, glDrawElements) \
    X(PFNGLCULLFACEPROC, glCullFace) \
    X(PFNGLDRAWELEMENTSBASEVERTEXPROC, glDrawElementsBaseVertex) X(PFNGLVERTEXATTRIB3FPROC, glVertexAttrib3f) \
    X(PFNGLVERTEXATTRIB2FPROC, glVertexAttrib2f) X(PFNGLVERTEXATTRIBI4UIPROC, glVertexAttribI4ui) \
    X(PFNGLGETSTRINGIPROC, glGetStringi) X(PFNGLGENSAMPLERSPROC, glGenSamplers) \
    X(PFNGLSAMPLERPARAMETERIPROC, glSamplerParameteri) X(PFNGLSAMPLERPARAMETERFPROC, glSamplerParameterf) \
    X(PFNGLBINDSAMPLERPROC, glBindSampler) X(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) \
    X(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer) X(PFNGLDELETERENDERBUFFERSPROC, glDeleteRenderbuffers) \
    X(PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC, glRenderbufferStorageMultisample) \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) X(PFNGLUNIFORM4FPROC, glUniform4f) \
    X(PFNGLUNIFORM2FPROC, glUniform2f) X(PFNGLGETFLOATVPROC, glGetFloatv) \
    X(PFNGLTEXIMAGE2DMULTISAMPLEPROC, glTexImage2DMultisample) X(PFNGLDELETEPROGRAMPROC, glDeleteProgram) \
    X(PFNGLDELETESHADERPROC, glDeleteShader) X(PFNGLFLUSHPROC, glFlush)

#define VP_OFS 342.0f
#ifndef GL_TEXTURE_MAX_ANISOTROPY
#define GL_TEXTURE_MAX_ANISOTROPY 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY 0x84FF
#endif

#define GL_DECL(t, n) static t n;
GL_FUNCS(GL_DECL)

#ifdef _WIN32
#define WGL_CONTEXT_MAJOR_VERSION_ARB 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB 0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB 0x9126
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x0001
typedef HGLRC (WINAPI *wgl_cca_fn)(HDC, HGLRC, const int *);
typedef BOOL (WINAPI *wgl_swap_fn)(int);
static HWND win;
static HDC hdc;
static wgl_swap_fn swap_interval;

static void *gl_proc(const char *n)
{
    void *p = (void *)wglGetProcAddress(n);
    if (!p || p == (void *)1 || p == (void *)2 || p == (void *)3 || p == (void *)-1)
        p = (void *)GetProcAddress(GetModuleHandleA("opengl32.dll"), n);
    return p;
}

static int ctx_init(void)
{
    hdc = GetDC(win);
    PIXELFORMATDESCRIPTOR pfd = {0};
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    int pf = ChoosePixelFormat(hdc, &pfd);
    if (!pf || !SetPixelFormat(hdc, pf, &pfd)) { fprintf(stderr, "gl: no pixel format\n"); return -1; }
    HGLRC tmp = wglCreateContext(hdc);
    if (!tmp || !wglMakeCurrent(hdc, tmp)) { fprintf(stderr, "gl: wglCreateContext failed\n"); return -1; }
    wgl_cca_fn cca = (wgl_cca_fn)(void *)wglGetProcAddress("wglCreateContextAttribsARB");
    static const int attr[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 3,
                               WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0};
    HGLRC rc = cca ? cca(hdc, 0, attr) : 0;
    wglMakeCurrent(0, 0);
    wglDeleteContext(tmp);
    if (!rc || !wglMakeCurrent(hdc, rc)) { fprintf(stderr, "gl: no OpenGL 3.3 core context\n"); return -1; }
    swap_interval = (wgl_swap_fn)(void *)wglGetProcAddress("wglSwapIntervalEXT");
    return 0;
}
#else
typedef void *(*egl_gpa_fn)(const char *);
static egl_gpa_fn egl_gpa;

static void *gl_proc(const char *n) { return egl_gpa(n); }

static int ctx_init(void)
{
    void *lib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) { fprintf(stderr, "gl: cannot load libEGL.so.1\n"); return -1; }
    egl_gpa = (egl_gpa_fn)dlsym(lib, "eglGetProcAddress");
    if (!egl_gpa) return -1;
    EGLDisplay (*get_display)(EGLNativeDisplayType) = (void *)dlsym(lib, "eglGetDisplay");
    EGLBoolean (*init)(EGLDisplay, EGLint *, EGLint *) = (void *)dlsym(lib, "eglInitialize");
    EGLBoolean (*bind_api)(EGLenum) = (void *)dlsym(lib, "eglBindAPI");
    EGLBoolean (*choose)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *) = (void *)dlsym(lib, "eglChooseConfig");
    EGLContext (*create)(EGLDisplay, EGLConfig, EGLContext, const EGLint *) = (void *)dlsym(lib, "eglCreateContext");
    EGLBoolean (*make_current)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = (void *)dlsym(lib, "eglMakeCurrent");
    EGLDisplay (*get_platform)(EGLenum, void *, const EGLint *) = (void *)egl_gpa("eglGetPlatformDisplayEXT");
    if (!get_display || !init || !bind_api || !choose || !create || !make_current) return -1;
    EGLDisplay dpy = get_platform ? get_platform(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, 0) : EGL_NO_DISPLAY;
    if (dpy == EGL_NO_DISPLAY) dpy = get_display(EGL_DEFAULT_DISPLAY);
    EGLint maj, min;
    if (dpy == EGL_NO_DISPLAY || !init(dpy, &maj, &min) || !bind_api(EGL_OPENGL_API)) { fprintf(stderr, "gl: no EGL display\n"); return -1; }
    static const EGLint cattr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
    EGLConfig cfg = EGL_NO_CONFIG_KHR;
    EGLint n = 0;
    if (!choose(dpy, cattr, &cfg, 1, &n) || n < 1) cfg = EGL_NO_CONFIG_KHR;
    static const EGLint xattr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
                                   EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
    EGLContext ctx = create(dpy, cfg, EGL_NO_CONTEXT, xattr);
    if (ctx == EGL_NO_CONTEXT || !make_current(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
        fprintf(stderr, "gl: no OpenGL 3.3 core context (EGL %d.%d)\n", maj, min);
        return -1;
    }
    return 0;
}
#endif

static int load_funcs(void)
{
    int bad = 0;
#define GL_LOAD(t, n) if (!(n = (t)gl_proc(#n))) { fprintf(stderr, "gl: missing %s\n", #n); bad = 1; }
    GL_FUNCS(GL_LOAD)
    return bad ? -1 : 0;
}

// ---- command queue: the guest thread that holds the baton writes, the render thread reads ----

enum { C_WRAP, C_DRAW, C_TEX, C_TEXFREE, C_COPY, C_COMPOSE, C_READ, C_CLEAR, C_XFB, C_FENCE, C_RESCALE };
typedef struct { uint32_t type, size; } qhdr;

#define QSIZE ((size_t)64 << 20)
static uint8_t *qbuf;
static size_t qhead, qtail, qneed;
static pthread_mutex_t qmx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t qdata = PTHREAD_COND_INITIALIZER, qspace = PTHREAD_COND_INITIALIZER, qdone = PTHREAD_COND_INITIALIZER;
static uint64_t fence_sent, fence_done, frames_sent, frames_done;

static size_t al16(size_t n) { return (n + 15) & ~(size_t)15; }

// Guest-side wait with qmx held. AX frames keep their real-time clock while the GPU is behind.
static void q_wait(pthread_cond_t *cv)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 2000000;
    if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    if (pthread_cond_timedwait(cv, &qmx, &ts) != ETIMEDOUT) return;
    pthread_mutex_unlock(&qmx);
    // the AX frames belong to the guest thread; the GX worker only waits
    if (!gx_on_worker()) irq_audio_poll();
    pthread_mutex_lock(&qmx);
}

static void def_flush(void);
static size_t def_n;
static int def_busy;

// Reserves a record of n payload bytes and returns its payload; q_end publishes it.
static void *q_begin(uint32_t type, size_t n)
{
    // any other command is a barrier for the 2D draws held back
    if (def_n && !def_busy) def_flush();
    size_t need = al16(sizeof(qhdr) + n);
    if (need > QSIZE / 2) return 0;
    uint64_t t0 = rt_host_ns();
    pthread_mutex_lock(&qmx);
    size_t pos = qhead % QSIZE;
    if (pos + need > QSIZE) {
        size_t pad = QSIZE - pos;
        while (qhead + pad - qtail > QSIZE) q_wait(&qspace);
        *(qhdr *)(qbuf + pos) = (qhdr){C_WRAP, (uint32_t)pad};
        qhead += pad;
        pthread_cond_signal(&qdata);
        pos = 0;
    }
    while (qhead + need - qtail > QSIZE) q_wait(&qspace);
    pthread_mutex_unlock(&qmx);
    gfx_gl_wait_ns += rt_host_ns() - t0;
    *(qhdr *)(qbuf + pos) = (qhdr){type, (uint32_t)need};
    qneed = need;
    return qbuf + pos + sizeof(qhdr);
}

static void q_end(void)
{
    pthread_mutex_lock(&qmx);
    qhead += qneed;
    pthread_cond_signal(&qdata);
    pthread_mutex_unlock(&qmx);
}

// Blocks until the render thread has run every command sent so far.
static void q_sync(void)
{
    uint64_t *p = q_begin(C_FENCE, 8);
    pthread_mutex_lock(&qmx);
    uint64_t id = ++fence_sent;
    pthread_mutex_unlock(&qmx);
    *p = id;
    q_end();
    uint64_t t0 = rt_host_ns();
    pthread_mutex_lock(&qmx);
    while (fence_done < id) q_wait(&qdone);
    pthread_mutex_unlock(&qmx);
    gfx_gl_wait_ns += rt_host_ns() - t0;
}

// ---- commands ----

#define NHANDLE 16384

typedef struct {
    int32_t stg[16][4], swp[16][4], treg[4][4], tkon[4][4], mapi[8][4];
    float mapf[8][4], csc[8][4];
    int32_t indi[4][4];
    float imtx[6][4];
    int32_t misc[4][4];
    float fogp[4];
} gl_ubo;

typedef struct {
    gl_ubo u;
    int32_t tex[8];
    int32_t sc[4];                  // scissor x0, y0, x1, y1 inclusive
    int32_t zen, zfunc, zupd, blend, bsrc, bdst, bsub, logic, lop, cupd, aupd, kalpha, alpha;
    uint32_t nverts, stride;        // stride in floats; 0 for raw vertices
    uint32_t nidx, idx16;           // raw vertices: index count and size, the indices follow the vertices
    int32_t cull, xnew;             // raw vertices: GX cull mode, a gl_xubo comes first
    int32_t vstride, voff[15];      // raw vertex layout by attribute location; -1 takes the constant below
    float cnrm[3], cuv[8][2];
    uint32_t cmtx[9];
    float *big;                     // vertex data too large for the queue, freed by the render thread
    uint32_t ikey;                  // position array base when indexed, else 0: frame interpolation matches draws by it
} cmd_draw;

// XF state for the vertex shader, after cmd_draw when the vertices are raw.
typedef struct {
    uint32_t xm[184][4];
    uint32_t xr[24][4];
    int32_t vinfo[4];
} gl_xubo;

typedef struct { int32_t h, w, hgt, nlev, target; } cmd_tex;   // RGBA8 levels follow; target: render target, no data
typedef struct { int32_t view, w, h, src[4], half, filt, clampf, depth, tap[3], alpha, inten, fmt, div; } cmd_copy;
typedef struct { int32_t h, w, hgt, nrect; } cmd_compose;     // RGBA8 w x hgt, then nrect x {src, sx, sy, w, h, dx, dy, src scale}
typedef struct { int32_t h, w, hgt; uint8_t *out; uint64_t fence; } cmd_read;
typedef struct { int32_t x, y, w, h, cu, au, zu; float c[4]; double z; } cmd_clear;
typedef struct { int32_t x, y, w, h, dumped, show; char path[1100]; uint64_t draws, frame; } cmd_xfb;
_Static_assert(sizeof(gl_xubo) == GI_XUBO_BYTES, "gfx_interp.h has the gl_xubo layout");

// ---- guest side: handles, texture cache, EFB copy cache ----

static int hfree[NHANDLE], nhfree, hnext = 1;

static int h_new(void)
{
    if (nhfree) return hfree[--nhfree];
    return hnext < NHANDLE ? hnext++ : 0;
}

static void h_free(int h)
{
    if (!h) return;
    int32_t *p = q_begin(C_TEXFREE, 4);
    *p = h;
    q_end();
    hfree[nhfree++] = h;
}

// Four independent lanes, so the multiplies overlap.
static uint64_t hash_mem(const uint8_t *p, size_t n)
{
    uint64_t h[4] = {0x9E3779B97F4A7C15ull ^ n, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, 0x27D4EB2F165667C5ull};
    size_t i = 0;
    for (; i + 32 <= n; i += 32)
        for (int k = 0; k < 4; k++) {
            uint64_t w;
            memcpy(&w, p + i + 8 * k, 8);
            h[k] = (h[k] ^ w) * 0xFF51AFD7ED558CCDull;
            h[k] ^= h[k] >> 32;
        }
    uint64_t r = h[0] ^ h[1] * 3 ^ h[2] * 5 ^ h[3] * 7;
    for (; i < n; i++) r = (r ^ p[i]) * 0x100000001B3ull;
    return r;
}

uint64_t gfx_hash_mem(const uint8_t *p, size_t n) { return hash_mem(p, n); }

#define NTEX 4096
#define NBUCKET 8192
typedef struct {
    uint32_t addr, w, h, fmt, tlut, tfmt, nlev, bytes, gen, last;
    uint64_t hash;
    int handle, next, live, prompt, scale;   // scale: texture pack replacement factor, 0 = none
} gtex;
static gtex texs[NTEX];
static int bucket[NBUCKET], ntex, tex_inited;
static uint32_t tex_gen = 1;

void gl_tex_flush(void) { tex_gen++; }

static unsigned tex_bucket(uint32_t addr, uint32_t fmt, uint32_t w) { return (addr * 2654435761u ^ fmt * 97u ^ w) % NBUCKET; }

static void tex_unlink(int i)
{
    gtex *e = &texs[i];
    int *pp = &bucket[tex_bucket(e->addr, e->fmt, e->w)];
    while (*pp != i) pp = &texs[*pp].next;
    *pp = e->next;
    h_free(e->handle);
    e->live = 0;
    ntex--;
}

// Frees entries unused for two frames; all of them if that frees nothing.
static void tex_evict(void)
{
    for (int pass = 0; pass < 2 && ntex >= NTEX; pass++)
        for (int i = 0; i < NTEX; i++)
            if (texs[i].live && (pass || texs[i].last + 2 < (uint32_t)gfx_xfb_copies)) tex_unlink(i);
}

static void tex_invalidate(uint32_t a, uint32_t n)
{
    for (int i = 0; i < NTEX; i++)
        if (texs[i].live && texs[i].addr < a + n && a < texs[i].addr + texs[i].bytes) texs[i].gen = 0;
}

static uint32_t tlut_bytes(uint32_t fmt) { return fmt == GX_TF_C4 ? 32 : fmt == GX_TF_C8 ? 512 : fmt == GX_TF_C14X2 ? 32768 : 0; }

// Decodes w x h of a texture image (all levels) straight into a C_TEX record.
static int tex_upload(int h, const gx_state *st, const gx_texinfo *ti, uint32_t nlev)
{
    size_t npx = 0;
    for (uint32_t l = 0; l < nlev; l++) {
        uint32_t w = ti->width >> l, hh = ti->height >> l;
        npx += (size_t)(w ? w : 1) * (hh ? hh : 1);
    }
    uint8_t *rep = NULL;
    int rsc = 1;
    size_t rpx = 0;
    uint32_t base_sz = gx_tex_size(ti->format, ti->width, ti->height), tb = tlut_bytes(ti->format);
    if (gfx_texpack_on())
        rep = gfx_texpack_replace(gmem + ti->addr, base_sz, ti->format, ti->width, ti->height, nlev, st->tmem + ti->tlut_tmem, tb, &rsc, &rpx);
    cmd_tex *c = q_begin(C_TEX, sizeof *c + (rep ? rpx : npx) * 4);
    if (!c) { free(rep); return -1; }
    *c = (cmd_tex){h, (int32_t)ti->width * rsc, (int32_t)ti->height * rsc, (int32_t)nlev, 0};
    if (rep) { memcpy(c + 1, rep, rpx * 4); free(rep); q_end(); return rsc; }
    uint8_t *px = (uint8_t *)(c + 1);
    uint32_t src = ti->addr;
    for (uint32_t l = 0; l < nlev; l++) {
        uint32_t w = ti->width >> l, hh = ti->height >> l;
        w = w ? w : 1; hh = hh ? hh : 1;
        gx_tex_decode(px, gmem + src, ti->format, w, hh, st->tmem + ti->tlut_tmem, ti->tlut_format, 0);
        px += (size_t)w * hh * 4;
        src += gx_tex_size(ti->format, w, hh);
    }
    if (gfx_texpack_on()) gfx_texpack_dump((const uint8_t *)(c + 1), gmem + ti->addr, base_sz, ti->format, ti->width, ti->height, st->tmem + ti->tlut_tmem, tb);
    q_end();
    return 0;
}

typedef struct { int handle, w, h, nlev; float scale; int copy, part; } mapinfo;

static int pr_handle[PSET_COUNT], pr_scale[PSET_COUNT];
static uint32_t pr_serial[PSET_COUNT];

// H4: the game's controller atlas draws from the atlas of the active icon set, so a device change shows next frame.
// Atlas texels follow the render scale: about one texel per output pixel at the prompt's usual size.
static int prompt_lookup(mapinfo *mi)
{
    int set = prompts_set(), s = 2 * gl_rs > 8 ? 8 : 2 * gl_rs;
    uint32_t serial;
    const uint8_t *px = prompts_atlas(set, s, &serial);
    if (!px || (!pr_handle[set] && !(pr_handle[set] = h_new()))) return -1;
    if (serial != pr_serial[set] || s != pr_scale[set]) {
        size_t n = (size_t)256 * s;
        cmd_tex *c = q_begin(C_TEX, sizeof *c + n * n * 4);
        if (!c) return -1;
        *c = (cmd_tex){pr_handle[set], (int32_t)n, (int32_t)n, 1, 0};
        memcpy(c + 1, px, n * n * 4);
        q_end();
        pr_serial[set] = serial;
        pr_scale[set] = s;
    }
    *mi = (mapinfo){pr_handle[set], 256, 256, 1, (float)s, 0};
    return 0;
}

// Texture from guest memory: hashed once per frame, decoded and uploaded only when the bytes changed.
static int tex_lookup(const gx_state *st, const gx_texinfo *ti, uint32_t nlev, mapinfo *mi)
{
    if (!tex_inited) { for (int i = 0; i < NBUCKET; i++) bucket[i] = -1; tex_inited = 1; }
    if (ti->tlut_tmem + 0x8000u > GX_TMEM_SIZE) return -1;
    uint32_t bytes = 0;
    for (uint32_t l = 0; l < nlev; l++) {
        uint32_t w = ti->width >> l, h = ti->height >> l;
        uint32_t sz = gx_tex_size(ti->format, w ? w : 1, h ? h : 1);
        if (!sz) return -1;
        bytes += sz;
    }
    if (ti->addr + (uint64_t)bytes > 0x20000000u) return -1;
    unsigned b = tex_bucket(ti->addr, ti->format, ti->width);
    int i = bucket[b];
    while (i >= 0) {
        gtex *e = &texs[i];
        if (e->addr == ti->addr && e->w == ti->width && e->h == ti->height && e->fmt == ti->format && e->tlut == ti->tlut_tmem &&
            e->tfmt == ti->tlut_format && e->nlev == nlev) break;
        i = e->next;
    }
    gtex *e;
    if (i < 0) {
        if (ntex >= NTEX) tex_evict();
        int h = h_new();
        if (!h) return -1;
        for (i = 0; texs[i].live; i++) {}
        e = &texs[i];
        *e = (gtex){ti->addr, ti->width, ti->height, ti->format, ti->tlut_tmem, ti->tlut_format, nlev, bytes, 0, 0, 0, h, bucket[b], 1, 0};
        bucket[b] = i;
        ntex++;
    } else e = &texs[i];
    e->last = (uint32_t)gfx_xfb_copies;
    if (e->gen != tex_gen) {
        uint64_t hs = hash_mem(gmem + ti->addr, bytes);
        uint32_t tb = tlut_bytes(ti->format);
        if (tb) hs ^= hash_mem(st->tmem + ti->tlut_tmem, tb) * 31;
        if (!e->gen || hs != e->hash) {
            int up = tex_upload(e->handle, st, ti, nlev);
            if (up < 0) return -1;
            e->scale = up > 1 ? up : 0;
            e->hash = hs;
            int was = e->prompt;
            e->prompt = hs == PROMPTS_WII_HASH && ti->width == 256 && ti->height == 256 && ti->format == GX_TF_RGBA8 && nlev == 1;
            if (e->prompt && !was) printf("gl: controller atlas at %08x, prompts follow the active device\n", ti->addr);
        }
        e->gen = tex_gen;
    }
    if (e->prompt && !prompt_lookup(mi)) return 0;
    *mi = (mapinfo){e->handle, (int)ti->width, (int)ti->height, (int)nlev, e->scale ? (float)e->scale : 1.0f};
    return 0;
}

// Copy format to the texture format that reads it back unchanged; -1 for none.
static int copy_texfmt(int f)
{
    static const int8_t t[16] = {0, 1, 2, 3, 4, 5, 6, 1, 1, 1, 1, 3, 3, -1, -1, -1};
    return t[f & 15];
}

#define NCOPY 64
typedef struct {
    int live, view, comp, comp_w, comp_h, wal, hal, texfmt, cs, used;
    uint32_t bytes, checked, comp_addr;
    uint64_t ramhash, seq, comp_sig;
    gfx_copyinfo ci;
} gcopy;
static gcopy copies[NCOPY];
static uint64_t copy_seq;
uint64_t gl_writebacks;

static int copy_log = -1;

static void copy_drop(gcopy *e)
{
    if (copy_log > 0 && gfx_xfb_copies >= (uint64_t)copy_log && gfx_xfb_copies < (uint64_t)copy_log + 3)
        printf("glcopy: drop %08x %dx%d at %d,%d half %d fmt %d depth %d, %s\n", e->ci.dst, e->ci.w, e->ci.h, e->ci.x0, e->ci.y0,
               e->ci.half, e->ci.fmt, e->ci.depth, e->used ? "sampled" : "never sampled");
    h_free(e->view);
    h_free(e->comp);
    e->live = 0;
    tex_invalidate(e->ci.dst, e->bytes);
}

// Reads the copy back from the GPU and stores it in guest memory in its tile format.
static void copy_writeback(gcopy *e)
{
    int S = e->cs, w = e->wal * S, h = e->hal * S;
    uint8_t *buf = malloc((size_t)w * h * 4);
    if (buf) {
        cmd_read *c = q_begin(C_READ, sizeof *c);
        *c = (cmd_read){e->view, w, h, buf, 0};
        q_end();
        q_sync();
        const gfx_copyinfo *ci = &e->ci;
        gx_guest_write_begin();
        for (int ty = 0; ty < ci->tiles_y; ty++)
            for (int tx = 0; tx < ci->tiles_x; tx++) {
                uint8_t *out = gmem + ci->dst + (size_t)ty * ci->stride + (size_t)tx * ci->tbytes;
                memset(out, 0, ci->tbytes);
                for (int i = 0; i < ci->bw * ci->bh; i++) {
                    int ox = tx * ci->bw + i % ci->bw, oy = ty * ci->bh + i / ci->bw;
                    const uint8_t *p = buf + 4 * ((size_t)oy * S * w + (size_t)ox * S);
                    int px[4] = {p[0], p[1], p[2], p[3]};
                    // the copy texture holds the decoder's view: RG8 and GB8 keep their second channel in alpha
                    if (ci->fmt == 11) px[1] = p[3];
                    if (ci->fmt == 12) { px[1] = p[0]; px[2] = p[3]; }
                    gfx_copy_encode(ci->fmt, out, i, px);
                }
            }
        free(buf);
        if (++gl_writebacks <= 10) printf("gl: EFB copy at %08x written back to memory\n", e->ci.dst);
    }
    copy_drop(e);
}

static int overlaps(uint32_t a, uint32_t n, uint32_t b, uint32_t m) { return a < b + m && b < a + n; }

static int gl_ms_req = 1;

// New render scale or sample count between two frames. A scale change writes the live copies to memory first.
static void gl_rescale(int s, int ms)
{
    if (s != gl_rs) {
        for (int i = 0; i < NCOPY; i++)
            if (copies[i].live) copy_writeback(&copies[i]);
        q_sync();
        printf("gl: internal resolution %dx%d -> %dx%d\n", EFB_W * gl_rs, EFB_H * gl_rs, EFB_W * s, EFB_H * s);
        gl_rs = s;
    }
    gl_ms_req = ms;
    int32_t *p = q_begin(C_RESCALE, 4);
    *p = ms;
    q_end();
}

// Supersampling stops at a render scale of 8; MSAA stops at 256 samples per output pixel of 1x.
static void want_scale(int *rs, int *ms)
{
    int s = settings.gfx_scale >= 1 && settings.gfx_scale <= 8 ? settings.gfx_scale : gfx_scale;
    int ss = settings.ssaa < 1 ? 1 : settings.ssaa > 4 ? 4 : settings.ssaa;
    while (ss > 1 && s * ss > 8) ss--;
    int m = settings.msaa >= 8 ? 8 : settings.msaa >= 4 ? 4 : settings.msaa >= 2 ? 2 : 1;
    while (m > 1 && m * s * ss * s * ss > 256) m /= 2;
    gfx_scale = s;
    *rs = s * ss;
    *ms = m;
}

// Texel scale of a copy. Box-filtered copies (bloom and blur sources) can stay at the Wii size.
static int copy_scale(const gfx_copyinfo *ci, int S)
{
    if (settings.copy_res == COPYRES_NATIVE && ci->half && !ci->depth && copy_texfmt(ci->fmt) >= 0) return 1;
    return S;
}

void gl_copy(const gx_state *st, uint32_t v)
{
    gfx_copyinfo ci;
    if (!gfx_copy_parse(st, v, &ci)) return;
    uint32_t bytes = ci.stride * (uint32_t)ci.tiles_y;
    // other copies that this one overlaps stay; a later read writes them back in order when it needs them
    gcopy *slot = 0, *old = 0;
    for (int i = 0; i < NCOPY; i++) {
        gcopy *e = &copies[i];
        if (e->live && e->ci.dst == ci.dst) copy_drop(e);
        if (!e->live) { if (!slot) slot = e; continue; }
        if (!old || e->seq < old->seq) old = e;
    }
    if (!slot) {
        copy_writeback(old);
        slot = old;
    }
    if (copy_log < 0) copy_log = getenv("GBWII_GL_COPYLOG") ? atoi(getenv("GBWII_GL_COPYLOG")) : 0;
    int S = gl_rs, cs = copy_scale(&ci, S);
    gcopy *e = slot;
    *e = (gcopy){1, h_new(), 0, 0, 0, ci.tiles_x * ci.bw, ci.tiles_y * ci.bh, copy_texfmt(ci.fmt), cs, 0, bytes, 0, 0, 0, ++copy_seq, 0, ci};
    cmd_tex *t = q_begin(C_TEX, sizeof *t);
    *t = (cmd_tex){e->view, e->wal * cs, e->hal * cs, 1, 1};
    q_end();
    cmd_copy *c = q_begin(C_COPY, sizeof *c);
    *c = (cmd_copy){e->view, e->wal * cs, e->hal * cs, {ci.x0 * S, ci.y0 * S, ci.w * S, ci.h * S}, ci.half, ci.filt,
                    ci.ctop | ci.cbot << 1, ci.depth, {ci.tap[0], ci.tap[1], ci.tap[2]}, ci.efmt == 1, ci.inten, ci.fmt, S / cs};
    q_end();
    e->ramhash = hash_mem(gmem + ci.dst, bytes);
    e->checked = tex_gen;
    if (e->texfmt < 0) copy_writeback(e);
}

// A texture lookup that hits an EFB copy: the GPU copy, a composite with memory, or a write-back.
static int copy_lookup(const gx_state *st, const gx_texinfo *ti, uint32_t nlev, mapinfo *mi)
{
    uint32_t bytes = 0;
    for (uint32_t l = 0; l < nlev; l++) {
        uint32_t w = ti->width >> l, h = ti->height >> l;
        bytes += gx_tex_size(ti->format, w ? w : 1, h ? h : 1);
    }
    if (!bytes) return -1;
    gcopy *ov[NCOPY], *hit = 0;
    int n = 0;
    for (int i = 0; i < NCOPY; i++) {
        gcopy *e = &copies[i];
        if (!e->live || !overlaps(e->ci.dst, e->bytes, ti->addr, bytes)) continue;
        if (e->checked != tex_gen) {
            // the CPU wrote over the copy: memory is the truth again
            if (hash_mem(gmem + e->ci.dst, e->bytes) != e->ramhash) { copy_drop(e); continue; }
            e->checked = tex_gen;
        }
        ov[n++] = e;
        e->used = 1;
    }
    if (!n) return -1;
    // the newest copy wins; older ones only matter where it does not cover the texture
    int newest = 0;
    for (int i = 1; i < n; i++) if (ov[i]->seq > ov[newest]->seq) newest = i;
    gcopy *e = ov[newest];
    if (e->ci.dst == ti->addr && (int)ti->format == e->texfmt &&
        (ti->width + e->ci.bw - 1) / e->ci.bw * e->ci.tbytes == e->ci.stride) hit = e;
    if (hit && (int)ti->width == hit->wal && (int)ti->height <= hit->hal) {
        *mi = (mapinfo){hit->view, (int)ti->width, (int)ti->height, 1, (float)hit->cs, 1, (int)ti->height != hit->hal};
        return 0;
    }
    // copies in the texture's own tile format are drawn into a composite tile row by tile row; others are written back
    gcopy *kept[NCOPY];
    int keep = 0;
    uint64_t sig = 0;
    for (;;) {
        int k = -1;
        for (int i = 0; i < n; i++)
            if (ov[i] && (k < 0 || ov[i]->seq < ov[k]->seq)) k = i;
        if (k < 0) break;
        gcopy *o = ov[k];
        ov[k] = 0;
        int64_t d = (int64_t)o->ci.dst - ti->addr;
        if (o->texfmt == (int)ti->format && d % o->ci.tbytes == 0 && o->ci.stride % o->ci.tbytes == 0) {
            kept[keep++] = o;
            sig = sig * 1000003 + o->seq;
            continue;
        }
        copy_writeback(o);
    }
    if (!keep || ti->tlut_tmem + 0x8000u > GX_TMEM_SIZE || ti->addr + (uint64_t)bytes > 0x20000000u) return -1;
    gcopy *top = kept[keep - 1];
    if (top->comp && top->comp_sig == sig && top->comp_addr == ti->addr && top->comp_w == (int)ti->width && top->comp_h == (int)ti->height) {
        *mi = (mapinfo){top->comp, top->comp_w, top->comp_h, 1, (float)gl_rs, 1};
        return 0;
    }
    static int32_t (*rect)[8];
    static size_t rcap;
    size_t nr = 0;
    for (int j = 0; j < keep; j++) {
        gcopy *o = kept[j];
        uint32_t TR = (ti->width + o->ci.bw - 1) / o->ci.bw, TH = (ti->height + o->ci.bh - 1) / o->ci.bh;
        int64_t T0 = ((int64_t)o->ci.dst - ti->addr) / o->ci.tbytes;
        int64_t rs = o->ci.stride / o->ci.tbytes;
        for (int ty = 0; ty < o->ci.tiles_y; ty++) {
            int64_t T = T0 + ty * rs;
            int tx = 0, left = o->ci.tiles_x;
            if (T < 0) { tx = (int)-T; left -= tx; T = 0; }
            while (left > 0 && T < (int64_t)TR * TH) {
                int c = (int)(T % TR), r = (int)(T / TR), k = left < (int)TR - c ? left : (int)TR - c;
                int32_t q[8] = {o->view, tx * o->ci.bw, ty * o->ci.bh, k * o->ci.bw, o->ci.bh, c * o->ci.bw, r * o->ci.bh, o->cs};
                // a rect that continues the one above it in both images joins it
                if (nr && rect[nr - 1][0] == q[0] && rect[nr - 1][1] == q[1] && rect[nr - 1][3] == q[3] && rect[nr - 1][5] == q[5] &&
                    rect[nr - 1][7] == q[7] &&
                    rect[nr - 1][2] + rect[nr - 1][4] == q[2] && rect[nr - 1][6] + rect[nr - 1][4] == q[6])
                    rect[nr - 1][4] += q[4];
                else {
                    if (nr == rcap) {
                        size_t nc = rcap ? rcap * 2 : 256;
                        int32_t (*p)[8] = realloc(rect, sizeof *rect * nc);
                        if (!p) return -1;
                        rect = p;
                        rcap = nc;
                    }
                    memcpy(rect[nr++], q, sizeof q);
                }
                T += k; tx += k; left -= k;
            }
        }
    }
    if (!top->comp) top->comp = h_new();
    top->comp_w = (int)ti->width;
    top->comp_h = (int)ti->height;
    top->comp_addr = ti->addr;
    top->comp_sig = sig;
    size_t px = (size_t)ti->width * ti->height * 4;
    cmd_compose *c = q_begin(C_COMPOSE, sizeof *c + px + nr * sizeof *rect);
    *c = (cmd_compose){top->comp, (int)ti->width, (int)ti->height, (int)nr};
    gx_tex_decode((uint8_t *)(c + 1), gmem + ti->addr, ti->format, ti->width, ti->height, st->tmem + ti->tlut_tmem, ti->tlut_format, 0);
    memcpy((uint8_t *)(c + 1) + px, rect, nr * sizeof *rect);
    q_end();
    *mi = (mapinfo){top->comp, top->comp_w, top->comp_h, 1, (float)gl_rs, 1};
    return 0;
}

static float *vb;
static size_t vb_n, vb_cap;
static int vb_stride;

static void gl_tri(void *u, const sv *a, const sv *b, const sv *c)
{
    (void)u;
    if (vb_n + 3 * (size_t)vb_stride > vb_cap) {
        size_t cap = vb_cap ? vb_cap * 2 : (size_t)1 << 20;
        float *p = realloc(vb, cap * sizeof *vb);
        if (!p) return;
        vb = p;
        vb_cap = cap;
    }
    memcpy(vb + vb_n, a, sizeof(float) * (size_t)vb_stride);
    memcpy(vb + vb_n + vb_stride, b, sizeof(float) * (size_t)vb_stride);
    memcpy(vb + vb_n + 2 * vb_stride, c, sizeof(float) * (size_t)vb_stride);
    vb_n += 3 * (size_t)vb_stride;
    if (gfx_backend == GFX_GL) gfx_tris++;
}

static uint32_t *ib;
static size_t ib_cap;
static int cpu_vtx = -1;

// Triangle indices without the ones that name a skipped vertex; 0 when nothing is left.
static size_t raw_indices(const gx_draw *d)
{
    if (ib_cap < d->nidx) {
        uint32_t *p = realloc(ib, sizeof *ib * d->nidx);
        if (!p) return 0;
        ib = p;
        ib_cap = d->nidx;
    }
    size_t n = 0;
    for (uint32_t i = 0; i + 2 < d->nidx; i += 3) {
        uint32_t a = d->idx[i], b = d->idx[i + 1], c = d->idx[i + 2];
        if ((d->v[a].flags | d->v[b].flags | d->v[c].flags) & GX_VF_SKIP) continue;
        ib[n++] = a; ib[n++] = b; ib[n++] = c;
    }
    return n;
}

static gl_xubo last_x;
static int last_x_ok;

// GBWII_GL_MTXCHECK=1: counts vertices whose matrix reads leave the XF range the vertex shader indexes.
static int mtx_check = -1;
static uint64_t mtx_bad[4], mtx_verts, mtx_draws;

static void mtx_scan(const gx_state *st, const gx_draw *d, size_t nidx)
{
    int ntg = (int)(st->xf_reg[0x3F] & 15);
    for (uint32_t i = 0; i < d->nverts; i++) {
        const gx_vertex *v = &d->v[i];
        int bad = 0;
        if (v->pnmtx * 4u + 11 > 0xFF) { mtx_bad[0]++; bad = 1; }
        if ((d->attrs >> GX_A_NRM & 1) && (v->pnmtx & 31) * 3u + 8 > 0x5F) { mtx_bad[1]++; bad = 1; }
        for (int k = 0; k < ntg; k++) {
            uint32_t info = st->xf_reg[0x40 + k];
            if ((info >> 4 & 7) == 0 && v->texmtx[k] * 4u + 11 > 0xFF) { mtx_bad[2]++; bad = 1; break; }
        }
        if (bad && mtx_bad[0] + mtx_bad[1] + mtx_bad[2] <= 20)
            printf("glmtx: draw %llu vertex %u pnmtx %u texmtx %u %u attrs %x\n", (unsigned long long)gfx_draws, i, v->pnmtx,
                   v->texmtx[0], v->texmtx[1], d->attrs);
    }
    for (size_t i = 0; i < nidx; i++)
        if (ib[i] >= d->nverts) mtx_bad[3]++;
    mtx_verts += d->nverts;
    if (++mtx_draws % 20000 == 0)
        printf("glmtx: %llu draws %llu vertices, out of range: position %llu normal %llu texture %llu index %llu\n",
               (unsigned long long)mtx_draws, (unsigned long long)mtx_verts, (unsigned long long)mtx_bad[0],
               (unsigned long long)mtx_bad[1], (unsigned long long)mtx_bad[2], (unsigned long long)mtx_bad[3]);
}

// Packed layout of the attributes the VCD sends, by shader location; returns the stride.
static int vtx_layout(uint32_t attrs, int32_t off[15])
{
    int o = 12;
    for (int i = 0; i < 15; i++) off[i] = -1;
    off[0] = 0;
    if (attrs >> GX_A_NRM & 1) { off[1] = o; o += 12; }
    for (int k = 0; k < 8; k++)
        if (attrs >> (GX_A_TEX0 + k) & 1) { off[2 + k] = o; o += 8; }
    if (attrs >> GX_A_CLR0 & 1) { off[10] = o; o += 4; }
    if (attrs >> GX_A_CLR1 & 1) { off[11] = o; o += 4; }
    // 4-byte aligned: some drivers misread byte attributes at odd offsets
    if (attrs & 0x1FF) { off[12] = o; off[13] = o + 4; off[14] = o + 8; o += 12; }
    return o;
}

static void vtx_pack(uint8_t *dst, const gx_draw *d, const int32_t off[15], int stride)
{
    for (uint32_t i = 0; i < d->nverts; i++, dst += stride) {
        const gx_vertex *v = &d->v[i];
        memcpy(dst, v->pos, 12);
        if (off[1] >= 0) memcpy(dst + off[1], v->nrm, 12);
        for (int k = 0; k < 8; k++)
            if (off[2 + k] >= 0) memcpy(dst + off[2 + k], v->uv[k], 8);
        if (off[10] >= 0) memcpy(dst + off[10], v->clr[0], 4);
        if (off[11] >= 0) memcpy(dst + off[11], v->clr[1], 4);
        if (off[12] >= 0) {
            dst[off[12]] = v->pnmtx;
            dst[off[12] + 1] = dst[off[12] + 2] = dst[off[12] + 3] = 0;
            memcpy(dst + off[13], v->texmtx, 8);
        }
    }
}

// ---- widescreen 2D held back until a barrier, so each element maps by the groups of the frame it is in ----

typedef struct { size_t off, bytes; uint32_t tri0, ntri, comp0, ncomp; int small; } def_rec;
static uint8_t *def_buf;
static size_t def_cap;
static def_rec *def_r;
static int def_nr, def_rcap;
static int32_t *def_tc;
static uint32_t def_ntc, def_tccap, def_ncomp, def_compcap;
static float (*def_box)[4], (*def_m)[4];
static size_t def_mcap;
static int def_on = -1;

static void *grow(void *p, size_t need, size_t *cap, size_t elem)
{
    if (need <= *cap) return p;
    size_t c = *cap ? *cap : 256;
    while (c < need) c *= 2;
    void *q = realloc(p, c * elem);
    if (q) *cap = c;
    return q;
}

static void def_tri(void *u, const sv *a, const sv *b, const sv *c)
{
    size_t cap = def_tccap;
    int32_t *t = grow(def_tc, def_ntc + 1, &cap, sizeof *def_tc);
    if (!t) return;
    def_tc = t;
    def_tccap = (uint32_t)cap;
    def_tc[def_ntc++] = gfx_lay_comp_of(a, b, c);
    gl_tri(u, a, b, c);
}

static void def_flush(void)
{
    def_busy = 1;
    float (*m)[4] = grow(def_m, def_ncomp ? def_ncomp : 1, &def_mcap, sizeof *def_m);
    if (m) {
        def_m = m;
        gfx_lay_regroup((int)def_ncomp, (const float (*)[4])def_box, def_m);
    }
    for (int i = 0; i < def_nr; i++) {
        def_rec *r = &def_r[i];
        cmd_draw *h = (cmd_draw *)(def_buf + r->off);
        float *v = (float *)(h + 1);
        int st = (int)h->stride;
        for (uint32_t t = 0; m && t < r->ntri; t++) {
            int k = def_tc[r->tri0 + t];
            if (k < 0) continue;
            const float *M = def_m[r->comp0 + (uint32_t)k];
            for (int j = 0; j < 3; j++) {
                float *q = v + (size_t)(3 * t + (uint32_t)j) * (size_t)st;
                q[0] = M[0] * q[0] + M[1];
                q[1] = M[2] * q[1] + M[3];
            }
        }
        if (m && r->small && r->ncomp) gfx_lay_map_sc(def_m[r->comp0], h->sc);
        size_t vbytes = r->bytes - sizeof *h;
        int big = al16(sizeof(qhdr) + r->bytes) > QSIZE / 2;
        cmd_draw *c = q_begin(C_DRAW, big ? sizeof *h : r->bytes);
        memcpy(c, h, sizeof *h);
        if (big) {
            c->big = malloc(vbytes);
            if (c->big) memcpy(c->big, v, vbytes);
            else c->nverts = 0;
        } else memcpy(c + 1, v, vbytes);
        q_end();
    }
    def_n = 0;
    def_nr = 0;
    def_ntc = 0;
    def_ncomp = 0;
    def_busy = 0;
}

static void lookups(const gx_state *st, const drawst *ds, mapinfo *mi)
{
    memset(mi, 0, sizeof *mi * 8);
    for (int m = 0; m < 8; m++) {
        if (!ds->used[m]) continue;
        gx_texinfo ti;
        gx_tex_info(st, m, &ti);
        if (copy_lookup(st, &ti, ds->nlev[m], &mi[m]) && tex_lookup(st, &ti, ds->nlev[m], &mi[m])) mi[m].handle = 0;
    }
}

void gl_draw(const gx_state *st, const gx_draw *d)
{
    drawst ds;
    if (gfx_lay_skip()) return;
    gfx_setup(st, &ds, 0);
    if (def_on < 0) def_on = !getenv("GBWII_LAY_LAG");
    int defer = def_on && gfx_lay_planned();
    int small = defer && gfx_lay_scissor_small(&ds);
    if (!defer) gfx_lay_scissor(&ds);
    if (cpu_vtx < 0) cpu_vtx = getenv("GBWII_GL_CPU_VTX") != 0;
    // lines and points stay on the CPU: they are screen quads in gfx_geom
    int raw = d->kind == GX_KIND_TRI && !cpu_vtx && !gfx_lay_cpu() && !defer;
    int cm = (int)((st->bp[0x00] >> 14) & 3);
    size_t nidx = 0;
    mapinfo mi[8];
    // uploads are barriers, so a held-back draw looks its textures up before it records triangles
    if (defer) lookups(st, &ds, mi);
    if (raw) {
        if (cm == 3 || !(nidx = raw_indices(d))) return;
        if (mtx_check < 0) mtx_check = getenv("GBWII_GL_MTXCHECK") != 0;
        if (mtx_check) mtx_scan(st, d, nidx);
    } else {
        vb_stride = 12 + 3 * ds.ntexgen;
        vb_n = 0;
        uint32_t tc0 = def_ntc;
        if (defer) gfx_geom(st, d, def_tri, 0);
        else gfx_lay_geom(st, d, gl_tri, &ds);
        if (!vb_n) { def_ntc = tc0; return; }
    }
    if (!defer) lookups(st, &ds, mi);
    gl_xubo x;
    int xnew = 0, vstride = 0, voff[15];
    if (raw) {
        memcpy(x.xm[0], st->xf_mem, 256 * 4);
        memcpy(x.xm[64], st->xf_mem + 0x400, 96 * 4);
        memcpy(x.xm[88], st->xf_mem + 0x500, 256 * 4);
        memcpy(x.xm[152], st->xf_mem + 0x600, 128 * 4);
        memcpy(x.xr, st->xf_reg, 96 * 4);
        float am[4];
        if (gfx_lay_affine(am)) {
            // the viewport takes the mapping: x' = m0 x + m1 on screen
            float v[6];
            memcpy(v, &st->xf_reg[0x1A], sizeof v);
            v[0] *= am[0]; v[1] *= am[2];
            v[3] = VP_OFS + am[0] * (v[3] - VP_OFS) + am[1];
            v[4] = VP_OFS + am[2] * (v[4] - VP_OFS) + am[3];
            memcpy(&x.xr[0x1A >> 2][0x1A & 3], v, sizeof v);
        }
        memset(x.vinfo, 0, sizeof x.vinfo);
        x.vinfo[0] = (int32_t)d->attrs;
        xnew = !last_x_ok || memcmp(&x, &last_x, sizeof x);
        if (xnew) { last_x = x; last_x_ok = 1; }
        vstride = vtx_layout(d->attrs, voff);
    }
    int idx16 = raw && d->nverts <= 65536;
    size_t vbytes = raw ? (xnew ? sizeof x : 0) + d->nverts * (size_t)vstride + nidx * (idx16 ? 2 : 4) : vb_n * sizeof(float);
    int big = al16(sizeof(qhdr) + sizeof(cmd_draw) + vbytes) > QSIZE / 2;
    cmd_draw *c;
    if (defer) {
        uint32_t ntri = (uint32_t)(vb_n / (size_t)vb_stride / 3), nc = (uint32_t)gfx_lay_ncomp();
        size_t need = def_n + al16(sizeof(cmd_draw) + vbytes), cap = def_cap, rc = (size_t)def_rcap, bc = def_compcap;
        uint8_t *b = grow(def_buf, need, &cap, 1);
        if (b) { def_buf = b; def_cap = cap; }
        def_rec *rr = grow(def_r, (size_t)def_nr + 1, &rc, sizeof *def_r);
        if (rr) { def_r = rr; def_rcap = (int)rc; }
        float (*bx)[4] = grow(def_box, def_ncomp + nc, &bc, sizeof *def_box);
        if (bx) { def_box = bx; def_compcap = (uint32_t)bc; }
        if (!b || !rr || !bx || def_ntc < ntri) return;
        def_rec *r = &def_r[def_nr++];
        *r = (def_rec){def_n, sizeof(cmd_draw) + vbytes, def_ntc - ntri, ntri, def_ncomp, nc, small};
        for (uint32_t i = 0; i < nc; i++) gfx_lay_comp_box((int)i, def_box[def_ncomp + i]);
        def_ncomp += nc;
        c = (cmd_draw *)(def_buf + def_n);
        def_n = need;
        big = 0;
    } else c = q_begin(C_DRAW, sizeof(cmd_draw) + (big ? 0 : vbytes));
    memset(c, 0, sizeof *c);
    if (((st->cp[GX_CP_VCD_LO] >> 9) & 3) >= 2) c->ikey = st->cp[GX_CP_ARRAY_BASE];
    gl_ubo *u = &c->u;
    for (int s = 0; s < ds.nstages; s++) {
        u->stg[s][0] = (int32_t)ds.cenv[s];
        u->stg[s][1] = (int32_t)ds.aenv[s];
        u->stg[s][2] = ds.tmap[s] | ds.tcoord[s] << 3 | ds.ten[s] << 6 | ds.rsel[s] << 7 | ds.kc[s] << 10 | ds.ka[s] << 15;
        u->stg[s][3] = (int32_t)ds.indcmd[s];
        u->swp[s][0] = ds.rswap[s][0] | ds.rswap[s][1] << 2 | ds.rswap[s][2] << 4 | ds.rswap[s][3] << 6;
        u->swp[s][1] = ds.tswap[s][0] | ds.tswap[s][1] << 2 | ds.tswap[s][2] << 4 | ds.tswap[s][3] << 6;
    }
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++) { u->treg[i][k] = ds.reg[i][k]; u->tkon[i][k] = ds.kon[i][k]; }
    // GBWII_GL_EXACT_TEX=1 keeps every texture on the shader's own GX filter, for tests
    static int exact_tex = -1;
    if (exact_tex < 0) exact_tex = getenv("GBWII_GL_EXACT_TEX") != 0;
    int needlod = 0, tf = settings.tex_filter, hw = tf == TEXF_LINEAR || (tf == TEXF_GAME && !exact_tex);
    for (int m = 0; m < 8; m++) {
        u->mapi[m][0] = ds.wrap_s[m] | ds.wrap_t[m] << 2 | ds.magl[m] << 4 | ds.minl[m] << 5 | ds.mipl[m] << 6 | (mi[m].handle ? 128 : 0);
        // a copy shown in part of its texture keeps the exact path: the sampler would clamp at the texture edge
        if (mi[m].handle && !mi[m].part) {
            if (tf == TEXF_NEAREST && !mi[m].copy) u->mapi[m][0] |= 512;
            else if (hw) u->mapi[m][0] |= 256 | (tf == TEXF_LINEAR && !mi[m].copy ? 16 | 32 | 64 : 0);
        }
        u->mapi[m][1] = mi[m].nlev;
        u->mapi[m][2] = mi[m].w;
        u->mapi[m][3] = mi[m].h;
        u->mapf[m][0] = ds.lbias[m] + (mi[m].handle && !mi[m].copy ? settings.tex_lod_bias : 0.0f);
        u->mapf[m][1] = ds.lmin[m];
        u->mapf[m][2] = ds.lmax[m];
        u->mapf[m][3] = mi[m].handle ? mi[m].scale : 1.0f;
        u->csc[m][0] = ds.cscale[m][0];
        u->csc[m][1] = ds.cscale[m][1];
        c->tex[m] = mi[m].handle;
        needlod |= ds.needlod[m] << m;
    }
    for (int i = 0; i < 4; i++) {
        u->indi[i][0] = ds.iref_map[i];
        u->indi[i][1] = ds.iref_coord[i];
        u->indi[i][2] = ds.ind_ss[i][0];
        u->indi[i][3] = ds.ind_ss[i][1];
    }
    for (int m = 0; m < 3; m++)
        for (int r = 0; r < 2; r++)
            for (int k = 0; k < 3; k++) u->imtx[2 * m + r][k] = ds.imtx[m][r][k];
    int quant = !ds.blend && !ds.logic && (ds.efmt == 1 || ds.efmt == 2);
    int32_t misc[4][4] = {{ds.nstages, ds.ntexgen, needlod, 0},
                          {ds.ac0, ds.ac1, ds.alogic, ds.aref0 | ds.aref1 << 8},
                          {ds.fsel, ds.fproj, ds.fbmag, ds.fbsh},
                          {ds.fcol[0] << 16 | ds.fcol[1] << 8 | ds.fcol[2], ds.kalpha, ds.efmt, quant}};
    memcpy(u->misc, misc, sizeof misc);
    u->fogp[0] = ds.fa;
    u->fogp[1] = ds.fc;
    memcpy(&u->fogp[2], &st->xf_reg[0x1C], 4);
    memcpy(&u->fogp[3], &st->xf_reg[0x1F], 4);
    c->sc[0] = ds.sx0; c->sc[1] = ds.sy0; c->sc[2] = ds.sx1; c->sc[3] = ds.sy1;
    c->zen = ds.zen; c->zfunc = ds.zfunc; c->zupd = ds.zupd;
    c->blend = ds.blend; c->bsrc = ds.bsrc; c->bdst = ds.bdst; c->bsub = ds.bsub;
    c->logic = ds.logic; c->lop = ds.lop; c->cupd = ds.cupd; c->aupd = ds.aupd;
    c->kalpha = ds.kalpha >= 0; c->alpha = ds.efmt == 1;
    uint8_t *dst = big ? (uint8_t *)(c->big = malloc(vbytes)) : (uint8_t *)(c + 1);
    if (!dst) { c->nverts = 0; q_end(); return; }
    if (raw) {
        c->nverts = d->nverts;
        c->nidx = (uint32_t)nidx;
        c->idx16 = idx16;
        c->cull = gfx_cull ? cm : 0;
        c->xnew = xnew;
        c->vstride = vstride;
        memcpy(c->voff, voff, sizeof voff);
        const gx_vertex *v0 = &d->v[0];
        memcpy(c->cnrm, v0->nrm, sizeof c->cnrm);
        memcpy(c->cuv, v0->uv, sizeof c->cuv);
        c->cmtx[0] = v0->pnmtx;
        for (int k = 0; k < 8; k++) c->cmtx[1 + k] = v0->texmtx[k];
        if (xnew) { memcpy(dst, &x, sizeof x); dst += sizeof x; }
        vtx_pack(dst, d, voff, vstride);
        dst += d->nverts * (size_t)vstride;
        if (idx16) for (size_t i = 0; i < nidx; i++) ((uint16_t *)dst)[i] = (uint16_t)ib[i];
        else memcpy(dst, ib, nidx * 4);
        if (gfx_backend == GFX_GL) gfx_tris += nidx / 3;
    } else {
        c->nverts = (uint32_t)(vb_n / (size_t)vb_stride);
        c->stride = (uint32_t)vb_stride;
        memcpy(dst, vb, vbytes);
    }
    if (!defer) q_end();
}

void gl_clear(const gx_state *st)
{
    uint32_t tl = st->bp[0x49], wh = st->bp[0x4A];
    uint32_t ar = st->bp[0x4F], gb = st->bp[0x50], zc = st->bp[0x51] & 0xFFFFFF;
    cmd_clear *c = q_begin(C_CLEAR, sizeof *c);
    *c = (cmd_clear){(int)(tl & 0x3FF), (int)((tl >> 10) & 0x3FF), (int)(wh & 0x3FF) + 1, (int)((wh >> 10) & 0x3FF) + 1,
                     (int)(st->bp[0x41] >> 3 & 1), (int)(st->bp[0x41] >> 4 & 1), (int)(st->bp[0x40] >> 4 & 1),
                     {(ar & 255) / 255.0f, (gb >> 8 & 255) / 255.0f, (gb & 255) / 255.0f, (ar >> 8 & 255) / 255.0f},
                     zc / 16777216.0};
    q_end();
}

void gl_fill_black(int x, int y, int w, int h)
{
    cmd_clear *c = q_begin(C_CLEAR, sizeof *c);
    *c = (cmd_clear){x, y, w, h, 1, 0, 0, {0, 0, 0, 1}, 0};
    q_end();
}

void gl_xfb(int x0, int y0, int w, int h, int dumped, int show)
{
    cmd_xfb *c = q_begin(C_XFB, sizeof *c);
    memset(c, 0, sizeof *c);
    c->x = x0; c->y = y0; c->w = w; c->h = h; c->dumped = dumped; c->show = show; c->draws = gfx_draws;
    c->frame = gfx_xfb_copies;
    const char *dir = dumped ? gfx_frame_dir() : 0;
    if (dir) snprintf(c->path, sizeof c->path, "%s/frame_%05llu%s.png", dir, (unsigned long long)gfx_xfb_copies,
                      gfx_backend == GFX_BOTH ? "_gl" : "");
    if (photo_shot_take(c->path, sizeof c->path)) c->dumped = 1;
    q_end();
    // two frames in flight at most
    uint64_t t0 = rt_host_ns();
    pthread_mutex_lock(&qmx);
    uint64_t n = ++frames_sent;
    while (frames_done + 2 < n) q_wait(&qdone);
    pthread_mutex_unlock(&qmx);
    gfx_gl_wait_ns += rt_host_ns() - t0;
    int rs, ms;
    want_scale(&rs, &ms);
    if (rs != gl_rs || ms != gl_ms_req) gl_rescale(rs, ms);
}

// ---- render thread ----

static int gl_debug, gl_stall_ms;
static GLuint names[NHANDLE];
static int tw[NHANDLE], th[NHANDLE];
static GLuint prog_draw, prog_gpu, prog_copy, prog_copy_ms, vao, vao_gpu, vao_empty, vbo, ibo, ubo, efb_fbo, efb_col, efb_z, copy_fbo, rd_fbo, dr_fbo;
static GLint ubo_align = 256, loc_cp[2][4], loc_ns;
// MSAA colour and depth, resolved into efb_col and efb_z before a copy or a present reads them
static GLuint ms_fbo, ms_col, ms_z;
static int r_ms = 1, r_ms_req = 1, efb_s, max_samples = 1, ms_rv[4], ms_rv_ok;
static GLuint prog_present, prog_fxaa, prog_smaa[3], pp_fbo, pp_tex[2], smaa_tex[4], tgt_fbo, tgt_tex, samplers[72], st_samp[8];
static int pp_w, pp_h, smaa_ok, tgt_w, tgt_h, samp_aniso = -1, have_aniso, emu_w, emu_h;
static float max_aniso = 1;
static GLint loc_pr[3], loc_rtm[3];
static size_t vbo_size = (size_t)32 << 20, ubo_size = (size_t)4 << 20, ibo_size = (size_t)8 << 20;

// Render state cache: -1 means unknown.
static int st_vao = -1, st_clip = -1, st_cull = -1, st_cullf = -1, st_prog = -1, st_blend = -1, st_logic = -1, st_depth = -1, st_dmask = -1, st_cmask = -1, st_bf[6], st_lop = -1, st_zf = -1;
static int st_sc[4] = {-1, -1, -1, -1};
static long st_uoff = -1, st_xoff = -1;
static GLuint st_tex[8];

static void state_reset(void)
{
    st_cull = st_cullf = st_prog = st_vao = st_clip = -1;
    st_uoff = st_xoff = -1;
    st_blend = st_logic = st_depth = st_dmask = st_cmask = st_lop = st_zf = -1;
    for (int i = 0; i < 6; i++) st_bf[i] = -1;
    for (int i = 0; i < 4; i++) st_sc[i] = -1;
    for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
}

static void set_cap(GLenum cap, int on, int *cur)
{
    if (*cur == on) return;
    if (on) glEnable(cap);
    else glDisable(cap);
    *cur = on;
}

static GLuint compile_shn(GLenum type, const char **parts, int n)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, n, parts, 0);
    glCompileShader(s);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(s, sizeof log, 0, log);
        fprintf(stderr, "gl: shader error:\n%s\n", log);
        return 0;
    }
    return s;
}

static GLuint link_shaders(GLuint a, GLuint b)
{
    if (!a || !b) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, a);
    glAttachShader(p, b);
    glLinkProgram(p);
    GLint ok;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(p, sizeof log, 0, log);
        fprintf(stderr, "gl: link error:\n%s\n", log);
        return 0;
    }
    return p;
}

static GLuint link_prog(const char *vs, const char *fpre, const char *fs)
{
    const char *v[1] = {vs}, *f[2] = {fpre, fs};
    return link_shaders(compile_shn(GL_VERTEX_SHADER, v, 1), compile_shn(GL_FRAGMENT_SHADER, f, 2));
}

// ---- per-frame counters (GBWII_GL_STATS prints them) ----

static struct {
    uint64_t draws, uber, progsw, copies, copy_px, resolves, resolve_px, uploads, upload_px, composes, compiled, cache_hits;
    uint64_t vbytes, ibytes, ubytes;
    uint64_t v1sw, v1res, v1res_px, v1copy_px;     // what the v1 renderer did for the same commands
} gst, gst_sum;
static int v1rv[4], v1rv_ok;

// The v1 rule: a copy or a present resolved its rectangle, colour and depth, unless already resolved since the last draw.
static void v1_resolve(int ms, int x0, int y0, int x1, int y1)
{
    int W = EFB_W * gl_rs, H = EFB_H * gl_rs;
    x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > W ? W : x1; y1 = y1 > H ? H : y1;
    if (!ms || x0 >= x1 || y0 >= y1) return;
    if (v1rv_ok && x0 >= v1rv[0] && y0 >= v1rv[1] && x1 <= v1rv[2] && y1 <= v1rv[3]) return;
    if (v1rv_ok) {
        x0 = x0 < v1rv[0] ? x0 : v1rv[0]; y0 = y0 < v1rv[1] ? y0 : v1rv[1];
        x1 = x1 > v1rv[2] ? x1 : v1rv[2]; y1 = y1 > v1rv[3] ? y1 : v1rv[3];
    }
    v1rv[0] = x0; v1rv[1] = y0; v1rv[2] = x1; v1rv[3] = y1;
    v1rv_ok = 1;
    gst.v1res++;
    gst.v1res_px += (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
}
static uint64_t gst_frames;
static int gl_stats = -1;

static void stats_frame(void)
{
    gst_sum.draws += gst.draws; gst_sum.uber += gst.uber; gst_sum.progsw += gst.progsw;
    gst_sum.copies += gst.copies; gst_sum.copy_px += gst.copy_px; gst_sum.resolves += gst.resolves;
    gst_sum.resolve_px += gst.resolve_px; gst_sum.uploads += gst.uploads; gst_sum.upload_px += gst.upload_px;
    gst_sum.composes += gst.composes; gst_sum.compiled += gst.compiled; gst_sum.cache_hits += gst.cache_hits;
    gst_sum.v1sw += gst.v1sw; gst_sum.v1res += gst.v1res; gst_sum.v1res_px += gst.v1res_px; gst_sum.v1copy_px += gst.v1copy_px;
    gst_sum.vbytes += gst.vbytes; gst_sum.ibytes += gst.ibytes; gst_sum.ubytes += gst.ubytes;
    memset(&gst, 0, sizeof gst);
    // GBWII_GL_STATS=N: a line every N frames (1 means 60)
    uint64_t n = gl_stats > 1 ? (uint64_t)gl_stats : 60;
    if (++gst_frames % n || gl_stats <= 0) return;
    printf("glstats: per frame: draws %llu uber %llu progsw %llu fragdepth 0 copies %llu (%llu kpx) resolves %llu (%llu kpx) "
           "uploads %llu (%llu kpx) composes %llu, buffers %llu KB vertex %llu KB index %llu KB uniform; compiled %llu, disk %llu; v1: progsw %llu fragdepth %llu "
           "copy targets %llu (%llu kpx) resolves %llu (%llu kpx, colour and depth)\n",
           (unsigned long long)(gst_sum.draws / n), (unsigned long long)(gst_sum.uber / n), (unsigned long long)(gst_sum.progsw / n),
           (unsigned long long)(gst_sum.copies / n), (unsigned long long)(gst_sum.copy_px / n / 1000),
           (unsigned long long)(gst_sum.resolves / n), (unsigned long long)(gst_sum.resolve_px / n / 1000),
           (unsigned long long)(gst_sum.uploads / n), (unsigned long long)(gst_sum.upload_px / n / 1000),
           (unsigned long long)(gst_sum.composes / n), (unsigned long long)(gst_sum.vbytes / n / 1024),
           (unsigned long long)(gst_sum.ibytes / n / 1024), (unsigned long long)(gst_sum.ubytes / n / 1024), (unsigned long long)gst_sum.compiled, (unsigned long long)gst_sum.cache_hits,
           (unsigned long long)(gst_sum.v1sw / n), (unsigned long long)(gst_sum.draws / n), (unsigned long long)(gst_sum.copies * 2 / n),
           (unsigned long long)(gst_sum.v1copy_px * 2 / n / 1000), (unsigned long long)(gst_sum.v1res / n),
           (unsigned long long)(gst_sum.v1res_px / n / 1000));
    memset(&gst_sum, 0, sizeof gst_sum);
}

// ---- TEV variants: GLSL made from the TEV state, compiled on first use, the uber shader until then ----

#define NVAR 4096
#define KEYN 82
typedef struct {
    uint64_t hash;
    int32_t key[KEYN];
    int n, state, raw;              // state: 0 empty, 1 queued, 2 compiling, 3 ready, -1 failed
    GLuint prog, fs;
} variant;
static variant vtab[NVAR];
static int nvar, var_mode = -1, par_compile, var_queue[NVAR], nqueue;
static GLuint vs_cpu, vs_gpu;
static PFNGLGETPROGRAMBINARYPROC glGetProgramBinary;
static PFNGLPROGRAMBINARYPROC glProgramBinary;
static PFNGLPROGRAMPARAMETERIPROC glProgramParameteri;
static char bin_dir[1024];
static uint64_t bin_tag;

static uint64_t fnv(const void *p, size_t n, uint64_t h)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

// The TEV state that changes the code. Values that only feed the maths stay in the uniform block.
static int var_key(const gl_ubo *u, int raw, int32_t *k)
{
    int nst = u->misc[0][0] & 31, n = 2;
    if (nst > 16) nst = 16;
    k[0] = raw | nst << 1 | (u->misc[0][1] & 15) << 6 | (u->misc[0][2] & 255) << 10;
    k[1] = (u->misc[1][0] & 7) | (u->misc[1][1] & 7) << 3 | (u->misc[1][2] & 3) << 6 | (u->misc[2][0] & 7) << 8 |
           (u->misc[2][1] & 1) << 11 | (u->misc[3][1] >= 0) << 12 | (u->misc[3][2] & 7) << 13 | (u->misc[3][3] & 1) << 16;
    for (int s = 0; s < nst; s++) {
        int bits = u->stg[s][2], ten = bits >> 6 & 1;
        k[n++] = u->stg[s][0];
        k[n++] = u->stg[s][1] & ~15;
        k[n++] = bits;
        k[n++] = u->stg[s][3];
        k[n++] = (u->swp[s][0] & 255) | (u->swp[s][1] & 255) << 8 | (ten ? u->mapi[bits & 7][0] & 1023 : 0) << 16;
    }
    return n;
}

static char *var_source(const int32_t *k, int n, const char **main_out)
{
    static char hdr[512], body[16 * 96 + 64];
    int m = 0;
    snprintf(hdr, sizeof hdr,
             "#version 330 core\n%s#define NTG %d\n#define NEEDLOD %d\n#define AC0 %d\n#define AC1 %d\n#define ALOGIC %d\n"
             "#define FSEL %d\n#define FPROJ %d\n#define KALPHA %s\n#define EFMT %d\n#define QUANT %d\n",
             k[0] & 1 ? "#define GPU_VTX 1\n" : "", k[0] >> 6 & 15, k[0] >> 10 & 255, k[1] & 7, k[1] >> 3 & 7, k[1] >> 6 & 3,
             k[1] >> 8 & 7, k[1] >> 11 & 1, k[1] >> 12 & 1 ? "true" : "false", k[1] >> 13 & 7, k[1] >> 16 & 1);
    m += snprintf(body + m, sizeof body - m, "void main() {\n  prologue();\n");
    for (int i = 2; i + 4 < n; i += 5)
        m += snprintf(body + m, sizeof body - m, "  tev_stage(%d, %d, %d, %d, %d, %d, %d);\n", k[i], k[i + 1], k[i + 2], k[i + 3],
                      k[i + 4] & 255, k[i + 4] >> 8 & 255, k[i + 4] >> 16 & 1023);
    snprintf(body + m, sizeof body - m, "  epilogue();\n}\n");
    *main_out = body;
    return hdr;
}

static void prog_uniforms(GLuint p, int raw)
{
    glUseProgram(p);
    char nm[4] = "t0";
    for (int i = 0; i < 8; i++) { nm[1] = (char)('0' + i); glUniform1i(glGetUniformLocation(p, nm), i); }
    glUniformBlockBinding(p, glGetUniformBlockIndex(p, "U"), 0);
    if (raw) glUniformBlockBinding(p, glGetUniformBlockIndex(p, "X"), 1);
}

static void bin_path(char *out, size_t n, uint64_t h) { snprintf(out, n, "%s/%016llx.bin", bin_dir, (unsigned long long)h); }

// Program binary cache on disk: the file holds the driver tag, the format and the binary.
static int bin_load(variant *v)
{
    if (!bin_dir[0]) return 0;
    char p[1100];
    bin_path(p, sizeof p, v->hash);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    uint64_t tag = 0;
    uint32_t fmt = 0, len = 0;
    int ok = 0;
    if (fread(&tag, 8, 1, f) == 1 && tag == bin_tag && fread(&fmt, 4, 1, f) == 1 && fread(&len, 4, 1, f) == 1 && len < (64u << 20)) {
        void *b = malloc(len);
        if (b && fread(b, 1, len, f) == len) {
            GLuint pr = glCreateProgram();
            glProgramBinary(pr, fmt, b, (GLsizei)len);
            GLint st = 0;
            glGetProgramiv(pr, GL_LINK_STATUS, &st);
            if (st) { v->prog = pr; ok = 1; } else glDeleteProgram(pr);
        }
        free(b);
    }
    fclose(f);
    return ok;
}

static void bin_save(const variant *v)
{
    if (!bin_dir[0]) return;
    GLint len = 0;
    glGetProgramiv(v->prog, GL_PROGRAM_BINARY_LENGTH, &len);
    if (len <= 0) return;
    void *b = malloc((size_t)len);
    GLenum fmt = 0;
    GLsizei got = 0;
    if (b) glGetProgramBinary(v->prog, len, &got, &fmt, b);
    char p[1100];
    bin_path(p, sizeof p, v->hash);
    FILE *f = b && got > 0 ? fopen(p, "wb") : 0;
    if (f) {
        uint32_t f32 = fmt, l32 = (uint32_t)got;
        fwrite(&bin_tag, 8, 1, f);
        fwrite(&f32, 4, 1, f);
        fwrite(&l32, 4, 1, f);
        fwrite(b, 1, (size_t)got, f);
        fclose(f);
    }
    free(b);
}

static void var_start(variant *v)
{
    if (bin_load(v)) {
        prog_uniforms(v->prog, v->raw);
        v->state = 3;
        gst.cache_hits++;
        st_prog = -1;
        return;
    }
    const char *mn, *hd = var_source(v->key, v->n, &mn);
    const char *parts[3] = {hd, gl_fs_lib, mn};
    v->fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v->fs, 3, parts, 0);
    glCompileShader(v->fs);
    v->prog = glCreateProgram();
    glAttachShader(v->prog, v->raw ? vs_gpu : vs_cpu);
    glAttachShader(v->prog, v->fs);
    if (glProgramParameteri && bin_dir[0]) glProgramParameteri(v->prog, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    glLinkProgram(v->prog);
    v->state = 2;
    gst.compiled++;
}

// Finishes a variant whose link is done; 0 while the driver still works on it.
static int var_finish(variant *v)
{
    if (par_compile) {
        GLint done = 0;
        glGetProgramiv(v->prog, GL_COMPLETION_STATUS_KHR, &done);
        if (!done) return 0;
    }
    GLint ok = 0;
    glGetProgramiv(v->prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(v->fs, sizeof log, 0, log);
        fprintf(stderr, "gl: TEV variant %016llx failed, the uber shader keeps it:\n%s\n", (unsigned long long)v->hash, log);
        glDeleteProgram(v->prog);
        v->prog = 0;
        v->state = -1;
    } else {
        prog_uniforms(v->prog, v->raw);
        bin_save(v);
        v->state = 3;
    }
    glDeleteShader(v->fs);
    v->fs = 0;
    st_prog = -1;
    return 1;
}

// Index of the variant for this TEV state, -1 when variants are off or the table is full.
static int var_find(const gl_ubo *u, int raw)
{
    if (var_mode == 0) return -1;
    int32_t k[KEYN];
    int n = var_key(u, raw, k);
    uint64_t h = fnv(k, (size_t)n * 4, 0xCBF29CE484222325ull);
    for (int i = (int)(h % NVAR), t = 0; t < NVAR; i = (i + 1) % NVAR, t++) {
        variant *v = &vtab[i];
        if (!v->state) {
            if (nvar >= NVAR * 3 / 4) return -1;
            v->hash = h;
            v->n = n;
            v->raw = raw;
            memcpy(v->key, k, (size_t)n * 4);
            v->state = 1;
            nvar++;
            if (nqueue < NVAR) var_queue[nqueue++] = i;
            return i;
        }
        if (v->hash == h && v->n == n && !memcmp(v->key, k, (size_t)n * 4)) return i;
    }
    return -1;
}

// Starts queued compiles: all at once with parallel compile, else within a time budget per frame.
static uint64_t var_spent;

static void var_pump(int all)
{
    int k = 0;
    for (; k < nqueue; k++) {
        if (!all && !par_compile && var_spent > 4000000ull) break;
        uint64_t t0 = rt_host_ns();
        variant *v = &vtab[var_queue[k]];
        if (v->state != 1) continue;
        var_start(v);
        if (!par_compile) var_finish(v);
        var_spent += rt_host_ns() - t0;
    }
    memmove(var_queue, var_queue + k, (size_t)(nqueue - k) * sizeof *var_queue);
    nqueue -= k;
}

// Program for a draw: the variant when it is ready, else the uber shader.
static GLuint var_prog(int vi, int raw)
{
    if (vi >= 0) {
        variant *v = &vtab[vi];
        if (v->state == 1 && var_mode == 2) { var_start(v); if (!par_compile) var_finish(v); }
        if (v->state == 2) var_finish(v);
        if (v->state == 3) return v->prog;
    }
    gst.uber++;
    return raw ? prog_gpu : prog_draw;
}

static void var_init(void)
{
    const char *e = getenv("GBWII_GL_VARIANTS");
    // 0 = uber shader only, 2 = compile at first use with no fallback (tests), default 1
    var_mode = e ? atoi(e) : 1;
    gl_stats = getenv("GBWII_GL_STATS") ? atoi(getenv("GBWII_GL_STATS")) : 0;
    const char *v[2] = {gl_draw_vs, gl_vtx_vs};
    vs_cpu = compile_shn(GL_VERTEX_SHADER, v, 1);
    vs_gpu = compile_shn(GL_VERTEX_SHADER, v + 1, 1);
    GLint ne = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &ne);
    PFNGLMAXSHADERCOMPILERTHREADSKHRPROC mt = 0;
    for (GLint i = 0; i < ne; i++) {
        const char *x = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (x && (!strcmp(x, "GL_KHR_parallel_shader_compile") || !strcmp(x, "GL_ARB_parallel_shader_compile"))) {
            mt = (PFNGLMAXSHADERCOMPILERTHREADSKHRPROC)gl_proc("glMaxShaderCompilerThreadsKHR");
            if (!mt) mt = (PFNGLMAXSHADERCOMPILERTHREADSKHRPROC)gl_proc("glMaxShaderCompilerThreadsARB");
        }
    }
    if (mt && !getenv("GBWII_GL_NO_PARALLEL")) { mt(0xFFFFFFFFu); par_compile = 1; }
    GLint nfmt = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &nfmt);
    glGetProgramBinary = (PFNGLGETPROGRAMBINARYPROC)gl_proc("glGetProgramBinary");
    glProgramBinary = (PFNGLPROGRAMBINARYPROC)gl_proc("glProgramBinary");
    glProgramParameteri = (PFNGLPROGRAMPARAMETERIPROC)gl_proc("glProgramParameteri");
    char d[900];
    if (nfmt > 0 && glGetProgramBinary && glProgramBinary && glProgramParameteri && !getenv("GBWII_GL_NO_DISK") && !rt_exe_dir(d, sizeof d)) {
        snprintf(bin_dir, sizeof bin_dir, "%s/shadercache", d);
#ifdef _WIN32
        CreateDirectoryA(bin_dir, 0);
#else
        mkdir(bin_dir, 0755);
#endif
        // a new driver or new shader text gives new names
        const char *ids[3] = {(const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION), gl_fs_lib};
        bin_tag = fnv("tev v2", 6, 0xCBF29CE484222325ull);
        for (int i = 0; i < 3; i++) if (ids[i]) bin_tag = fnv(ids[i], strlen(ids[i]), bin_tag);
        bin_tag = fnv(gl_vtx_vs, sizeof gl_vtx_vs, fnv(gl_draw_vs, sizeof gl_draw_vs, bin_tag));
    }
    printf("gl: TEV variants %s, parallel compile %s, disk cache %s\n", var_mode == 0 ? "off" : var_mode == 2 ? "sync" : "on",
           par_compile ? "yes" : "no", bin_dir[0] ? bin_dir : "off");
}

static GLuint new_tex(int w, int h, GLenum ifmt, GLenum fmt, GLenum type)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, (GLint)ifmt, w, h, 0, fmt, type, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    return t;
}

static void tex_linear(void)
{
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// The multisampled EFB for r_ms_req samples, cleared; r_ms is the count the driver gave.
static void make_ms(void)
{
    int W = EFB_W * gl_rs, H = EFB_H * gl_rs;
    if (ms_col) { glDeleteTextures(1, &ms_col); glDeleteTextures(1, &ms_z); ms_col = ms_z = 0; }
    r_ms = r_ms_req < max_samples ? r_ms_req : max_samples;
    ms_rv_ok = 0;
    if (r_ms <= 1) { r_ms = 1; return; }
    if (!ms_fbo) glGenFramebuffers(1, &ms_fbo);
    glGenTextures(1, &ms_col);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, ms_col);
    glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, r_ms, GL_RGBA8, W, H, GL_TRUE);
    glGenTextures(1, &ms_z);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, ms_z);
    glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, r_ms, GL_DEPTH_COMPONENT24, W, H, GL_TRUE);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, ms_col, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D_MULTISAMPLE, ms_z, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "gl: %dx MSAA framebuffer incomplete, MSAA off\n", r_ms);
        r_ms = 1;
        return;
    }
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glDepthMask(1);
    glClearColor(0, 0, 0, 0);
    glClearDepth(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    printf("gl: %dx MSAA\n", r_ms);
}

// The EFB textures at the current scale, cleared.
static int make_efb(void)
{
    int S = gl_rs;
    efb_s = S;
    if (efb_col) glDeleteTextures(1, &efb_col);
    if (efb_z) glDeleteTextures(1, &efb_z);
    efb_col = new_tex(EFB_W * S, EFB_H * S, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    // texelFetch in the copy shader ignores the filter; the present pass wants it linear
    tex_linear();
    efb_z = new_tex(EFB_W * S, EFB_H * S, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT);
    glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, efb_col, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, efb_z, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { fprintf(stderr, "gl: EFB framebuffer incomplete\n"); return -1; }
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glDepthMask(1);
    glClearColor(0, 0, 0, 0);
    glClearDepth(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    make_ms();
    for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
    return 0;
}

// Copies the multisampled colour rectangle into efb_col unless that part is already resolved since the last draw.
static void resolve(int x0, int y0, int x1, int y1)
{
    if (r_ms <= 1) return;
    int W = EFB_W * gl_rs, H = EFB_H * gl_rs;
    x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > W ? W : x1; y1 = y1 > H ? H : y1;
    if (x0 >= x1 || y0 >= y1) return;
    if (ms_rv_ok) {
        if (x0 >= ms_rv[0] && y0 >= ms_rv[1] && x1 <= ms_rv[2] && y1 <= ms_rv[3]) return;
        x0 = x0 < ms_rv[0] ? x0 : ms_rv[0]; y0 = y0 < ms_rv[1] ? y0 : ms_rv[1];
        x1 = x1 > ms_rv[2] ? x1 : ms_rv[2]; y1 = y1 > ms_rv[3] ? y1 : ms_rv[3];
    }
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, ms_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, efb_fbo);
    glBlitFramebuffer(x0, y0, x1, y1, x0, y0, x1, y1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    gst.resolves++;
    gst.resolve_px += (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
    ms_rv[0] = x0; ms_rv[1] = y0; ms_rv[2] = x1; ms_rv[3] = y1;
    ms_rv_ok = 1;
}

static const GLenum wrap_gl[4] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE};

// Sampler for the hardware path, by GX wrap s, wrap t and the mag, min and mip filter bits.
static GLuint get_sampler(int mb)
{
    int key = (mb & 3) % 3 + 3 * ((mb >> 2 & 3) % 3) + 9 * (mb >> 4 & 7);
    if (samplers[key]) return samplers[key];
    static const GLenum minf[4] = {GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_LINEAR};
    GLuint sm;
    glGenSamplers(1, &sm);
    glSamplerParameteri(sm, GL_TEXTURE_WRAP_S, (GLint)wrap_gl[mb & 3]);
    glSamplerParameteri(sm, GL_TEXTURE_WRAP_T, (GLint)wrap_gl[mb >> 2 & 3]);
    glSamplerParameteri(sm, GL_TEXTURE_MAG_FILTER, mb & 16 ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(sm, GL_TEXTURE_MIN_FILTER, (GLint)minf[mb >> 5 & 3]);
    if (have_aniso) glSamplerParameterf(sm, GL_TEXTURE_MAX_ANISOTROPY, samp_aniso < 1 ? 1.0f : samp_aniso > max_aniso ? max_aniso : (float)samp_aniso);
    return samplers[key] = sm;
}

static void set_aniso(void)
{
    if (settings.aniso == samp_aniso) return;
    samp_aniso = settings.aniso;
    float a = samp_aniso < 1 ? 1.0f : samp_aniso > max_aniso ? max_aniso : (float)samp_aniso;
    for (int i = 0; i < 72; i++)
        if (samplers[i] && have_aniso) glSamplerParameterf(samplers[i], GL_TEXTURE_MAX_ANISOTROPY, a);
}

// ---- GPU timers: one GL_TIME_ELAPSED query per phase run, read 3 frames later, so nothing waits ----

enum { GQ_DRAW, GQ_EFB, GQ_TEX, GQ_READ, GQ_POST, GQ_PRESENT, GQ_N };
#define GQ_SETS 4
#define GQ_MAX 1024
static PFNGLGENQUERIESPROC glGenQueries;
static PFNGLBEGINQUERYPROC glBeginQuery;
static PFNGLENDQUERYPROC glEndQuery;
static PFNGLGETQUERYOBJECTIVPROC glGetQueryObjectiv;
static PFNGLGETQUERYOBJECTUI64VPROC glGetQueryObjectui64v;
static GLuint gq_id[GQ_SETS][GQ_MAX];
static uint8_t gq_of[GQ_SETS][GQ_MAX];
static int gq_n[GQ_SETS], gq_set, gq_cur = -1, gq_ok, gl_up;
static uint64_t gpu_ns[GQ_N], gpu_frames, gpu_missed;
static uint64_t gq_fid[GQ_SETS], hk_frame;
static void hitch_gpu(uint64_t fid, const uint64_t *ns, int valid);

static void gq_init(void)
{
    const char *e = getenv("GBWII_GPU_TIMERS");
    if (e && !atoi(e)) return;
    glGenQueries = (PFNGLGENQUERIESPROC)gl_proc("glGenQueries");
    glBeginQuery = (PFNGLBEGINQUERYPROC)gl_proc("glBeginQuery");
    glEndQuery = (PFNGLENDQUERYPROC)gl_proc("glEndQuery");
    glGetQueryObjectiv = (PFNGLGETQUERYOBJECTIVPROC)gl_proc("glGetQueryObjectiv");
    glGetQueryObjectui64v = (PFNGLGETQUERYOBJECTUI64VPROC)gl_proc("glGetQueryObjectui64v");
    if (!glGenQueries || !glBeginQuery || !glEndQuery || !glGetQueryObjectiv || !glGetQueryObjectui64v) return;
    for (int s = 0; s < GQ_SETS; s++) glGenQueries(GQ_MAX, gq_id[s]);
    gq_ok = 1;
}

static void gq_stop(void)
{
    if (gq_cur < 0) return;
    glEndQuery(GL_TIME_ELAPSED);
    gq_cur = -1;
}

static void gq_phase(int ph)
{
    if (!gq_ok || ph == gq_cur) return;
    gq_stop();
    int s = gq_set, i = gq_n[s];
    if (i >= GQ_MAX) return;
    gq_of[s][i] = (uint8_t)ph;
    glBeginQuery(GL_TIME_ELAPSED, gq_id[s][i]);
    gq_n[s] = i + 1;
    gq_cur = ph;
}

// End of a frame: reads the oldest set, but only the queries that are already done.
static void gq_frame(void)
{
    if (!gq_ok) return;
    gq_stop();
    gq_fid[gq_set] = hk_frame;
    gq_set = (gq_set + 1) % GQ_SETS;
    int s = gq_set, n = gq_n[s], valid = 1;
    uint64_t fr[GQ_N] = { 0 };
    gq_n[s] = 0;
    if (!n) return;
    for (int i = 0; i < n; i++) {
        GLint done = 0;
        GLuint64 v = 0;
        glGetQueryObjectiv(gq_id[s][i], GL_QUERY_RESULT_AVAILABLE, &done);
        if (!done) { gpu_missed++; valid = 0; continue; }
        glGetQueryObjectui64v(gq_id[s][i], GL_QUERY_RESULT, &v);
        gpu_ns[gq_of[s][i]] += v;
        fr[gq_of[s][i]] += v;
    }
    gpu_frames++;
    hitch_gpu(gq_fid[s], fr, valid);
}

// ---- hitch log: one line per slow frame, with its GPU times, which come 3 frames later ----

typedef struct {
    uint64_t fid, calls;
    double t_s;
    uint64_t t0_ns, t1_ns;
    float ms, guest, idle, wait, ph[5], xfb, disc_ms;
    uint32_t disc_reads, retrace, draws, uber, copies, copy_kpx, composes, uploads, upload_kpx, compiled;
    int slow;
} hk_rec;
extern uint64_t gfx_gl_phase_ns[6];
extern uint64_t dvd_reads, dvd_ns;
#define HK_RING 8
static hk_rec hk_ring[HK_RING];
static int hk_ms = -1, hk_lines, hk_more;
static uint64_t hk_t0, hk_prev, hk_idle0, hk_wait0, hk_calls0, hk_ph0[5], hk_dr0, hk_dns0;
static double hk_win_t = -9, hk_more_ms;

static void hitch_print(const hk_rec *r, const uint64_t *g)
{
    char gp[160] = "";
    if (g)
        snprintf(gp, sizeof gp, " | gpu draw %.1f efb %.1f tex %.1f read %.1f post %.1f present %.1f",
                 g[GQ_DRAW] / 1e6, g[GQ_EFB] / 1e6, g[GQ_TEX] / 1e6, g[GQ_READ] / 1e6, g[GQ_POST] / 1e6, g[GQ_PRESENT] / 1e6);
    else if (gq_ok)
        snprintf(gp, sizeof gp, " | gpu not ready");
    printf("hitch: %.1f ms at %.1f s (retrace %u) | guest %.1f idle %.1f wait %.1f, %llu calls, disc %u reads %.1f ms | render stage %.1f submit %.1f "
           "tex %.1f efb %.1f read %.1f xfb %.1f | draws %u uber %u, copies %u (%u kpx), composites %u, uploads %u (%u kpx), compiled %u%s\n",
           r->ms, r->t_s, r->retrace, r->guest, r->idle, r->wait, (unsigned long long)r->calls, r->disc_reads, r->disc_ms, r->ph[0], r->ph[1], r->ph[2],
           r->ph[3], r->ph[4], r->xfb, r->draws, r->uber, r->copies, r->copy_kpx, r->composes, r->uploads, r->upload_kpx, r->compiled, gp);
    prof_report("this frame", r->t0_ns, r->t1_ns, 6);
}

// At most 6 lines per second. The rest of that second becomes one count line.
static void hitch_emit(const hk_rec *r, const uint64_t *g)
{
    if (r->ms > 1000) {
        printf("hitch: no new frame for %.1f s at %.1f s (loading or a still screen)\n", r->ms / 1000, r->t_s);
        return;
    }
    if (!r->slow) return;
    if (r->t_s - hk_win_t >= 1.0) {
        if (hk_more) printf("hitch: %d more slow frames in the second from %.1f s, %.0f ms in all\n", hk_more, hk_win_t, hk_more_ms);
        hk_win_t = r->t_s;
        hk_lines = hk_more = 0;
        hk_more_ms = 0;
    }
    if (hk_lines++ < 6) hitch_print(r, g);
    else hk_more++, hk_more_ms += r->ms;
}

static void hitch_gpu(uint64_t fid, const uint64_t *ns, int valid)
{
    hk_rec *r = &hk_ring[fid % HK_RING];
    if (hk_ms <= 0 || r->fid != fid || !fid) return;
    hitch_emit(r, valid ? ns : 0);
    r->fid = 0;
}

// Called at each present, before stats_frame clears the frame counters. xfb_ns: this present's own time.
static void hitch_cpu(uint64_t xfb_ns)
{
    if (hk_ms < 0) {
        const char *e = getenv("GBWII_HITCH_MS");
        int cap = settings.fps_cap > 0 ? settings.fps_cap : 60;
        hk_ms = e && *e ? atoi(e) : 1500 / cap > 20 ? 1500 / cap : 20;
        if (hk_ms > 0) printf("hitch: frames over %d ms go to the log (GBWII_HITCH_MS, 0 = off)\n", hk_ms);
    }
    uint64_t now = rt_host_ns(), idle = sched_idle_ns, wait = gfx_gl_wait_ns, calls = rt_calls;
    hk_rec r = { 0 };
    r.fid = ++hk_frame;
    if (hk_prev && hk_ms > 0) {
        r.ms = (float)((now - hk_prev) / 1e6);
        r.idle = (float)((idle - hk_idle0) / 1e6);
        r.wait = (float)((wait - hk_wait0) / 1e6);
        r.guest = r.ms - r.idle - r.wait > 0 ? r.ms - r.idle - r.wait : 0;
        r.calls = calls - hk_calls0;
        r.disc_reads = (uint32_t)(dvd_reads - hk_dr0);
        r.disc_ms = (float)((dvd_ns - hk_dns0) / 1e6);
        for (int i = 0; i < 5; i++) r.ph[i] = (float)((gfx_gl_phase_ns[i] - hk_ph0[i]) / 1e6);
        r.xfb = (float)(xfb_ns / 1e6);
        r.t_s = (now - hk_t0) / 1e9;
        r.t0_ns = hk_prev;
        r.t1_ns = now;
        r.retrace = vi_retrace_count;
        r.draws = (uint32_t)gst.draws; r.uber = (uint32_t)gst.uber; r.copies = (uint32_t)gst.copies;
        r.copy_kpx = (uint32_t)(gst.copy_px / 1000); r.composes = (uint32_t)gst.composes; r.uploads = (uint32_t)gst.uploads;
        r.upload_kpx = (uint32_t)(gst.upload_px / 1000); r.compiled = (uint32_t)gst.compiled;
        // a 30 fps video draws one quad per frame: its 33 ms frames are on time
        r.slow = r.ms > hk_ms && !(r.draws <= 2 && r.ms < 40);
    }
    static uint64_t prof_t;
    if (settings.profiler && now - prof_t >= 30000000000ull) {
        prof_report("last 30 s", now - 30000000000ull, now, 15);
        prof_t = now;
    }
    if (!hk_t0) hk_t0 = now;
    hk_prev = now; hk_idle0 = idle; hk_wait0 = wait; hk_calls0 = calls; hk_dr0 = dvd_reads; hk_dns0 = dvd_ns;
    for (int i = 0; i < 5; i++) hk_ph0[i] = gfx_gl_phase_ns[i];
    if (hk_ms <= 0 || !r.ms) return;
    if (gq_ok) hk_ring[r.fid % HK_RING] = r;
    else hitch_emit(&r, 0);
}

// The gpu part of the perf line; every 5th call also gives the render setup.
void gfx_gl_perf_text(char *b, size_t n)
{
    static uint64_t p0[GQ_N], f0, m0;
    static unsigned calls;
    uint64_t d[GQ_N];
    b[0] = 0;
    if (!gl_up) return;
    if (!gq_ok) { snprintf(b, n, ", gpu: off"); return; }
    for (int i = 0; i < GQ_N; i++) { uint64_t v = gpu_ns[i]; d[i] = (v - p0[i]) / 1000000; p0[i] = v; }
    uint64_t f = gpu_frames, m = gpu_missed;
    int k = snprintf(b, n, ", gpu: draw %llu efb %llu tex %llu read %llu post %llu present %llu ms in %llu frames, %llu late",
                     (unsigned long long)d[GQ_DRAW], (unsigned long long)d[GQ_EFB], (unsigned long long)d[GQ_TEX],
                     (unsigned long long)d[GQ_READ], (unsigned long long)d[GQ_POST], (unsigned long long)d[GQ_PRESENT],
                     (unsigned long long)(f - f0), (unsigned long long)(m - m0));
    f0 = f;
    m0 = m;
    if (calls++ % 5 == 1 && k > 0 && (size_t)k < n)
        snprintf(b + k, n - (size_t)k, ", render %dx%d, %dx MSAA, %dx SSAA", EFB_W * gl_rs, EFB_H * gl_rs, r_ms,
                 gfx_scale > 0 ? gl_rs / gfx_scale : 1);
}

static int gl_setup(void)
{
    if (load_funcs()) return -1;
    gq_init();
    printf("gl: %s, %s, %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION),
           (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));
    ui_set_renderer((const char *)glGetString(GL_RENDERER));
    var_init();
    const char *fu[3] = {"#version 330 core\n", gl_fs_lib, gl_fs_uber_main}, *fg[3] = {"#version 330 core\n#define GPU_VTX 1\n", gl_fs_lib, gl_fs_uber_main};
    prog_draw = link_shaders(vs_cpu, compile_shn(GL_FRAGMENT_SHADER, fu, 3));
    prog_gpu = link_shaders(vs_gpu, compile_shn(GL_FRAGMENT_SHADER, fg, 3));
    prog_copy = link_prog(gl_full_vs, "#version 330 core\n", gl_copy_fs);
    prog_copy_ms = link_prog(gl_full_vs, "#version 330 core\n#define MS 1\n", gl_copy_fs);
    prog_present = link_prog(gl_full_vs, "", gl_present_fs);
    prog_fxaa = link_prog(gl_full_vs, "", gl_fxaa_fs);
    if (!prog_draw || !prog_gpu || !prog_copy || !prog_copy_ms || !prog_present || !prog_fxaa) return -1;
    glUseProgram(prog_present);
    glUniform1i(glGetUniformLocation(prog_present, "src"), 0);
    loc_pr[0] = glGetUniformLocation(prog_present, "srect");
    loc_pr[1] = glGetUniformLocation(prog_present, "drect");
    loc_pr[2] = glGetUniformLocation(prog_present, "pp");
    glUseProgram(prog_fxaa);
    glUniform1i(glGetUniformLocation(prog_fxaa, "src"), 0);
    GLint ne = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &ne);
    for (GLint i = 0; i < ne; i++) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && (!strcmp(e, "GL_ARB_texture_filter_anisotropic") || !strcmp(e, "GL_EXT_texture_filter_anisotropic"))) have_aniso = 1;
    }
    if (have_aniso) glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &max_aniso);
    glGetIntegerv(GL_MAX_SAMPLES, &max_samples);
    GLint mts = 0;
    glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &mts);
    if (mts < max_samples) max_samples = mts;
    glGetIntegerv(GL_MAX_DEPTH_TEXTURE_SAMPLES, &mts);
    if (mts < max_samples) max_samples = mts;
    printf("gl: up to %d samples, anisotropic filter %s (up to %.0f)\n", max_samples, have_aniso ? "yes" : "no", (double)max_aniso);
    r_ms_req = gl_ms_req;
    set_aniso();
    prog_uniforms(prog_draw, 0);
    prog_uniforms(prog_gpu, 1);
    static const char *cn[4] = {"c0", "c1", "c2", "c3"};
    GLuint cp[2] = {prog_copy, prog_copy_ms};
    for (int k = 0; k < 2; k++) {
        glUseProgram(cp[k]);
        glUniform1i(glGetUniformLocation(cp[k], "efbc"), 0);
        glUniform1i(glGetUniformLocation(cp[k], "efbz"), 1);
        for (int i = 0; i < 4; i++) loc_cp[k][i] = glGetUniformLocation(cp[k], cn[i]);
    }
    loc_ns = glGetUniformLocation(prog_copy_ms, "ns");
    // depth clamp stands in for the GX z clamp; the GX z clip is done with clip distances
    glEnable(GL_DEPTH_CLAMP);
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &ubo_align);
    glGenVertexArrays(1, &vao_empty);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)vbo_size, 0, GL_STREAM_DRAW);
    glGenVertexArrays(1, &vao_gpu);
    glBindVertexArray(vao_gpu);
    glGenBuffers(1, &ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)ibo_size, 0, GL_STREAM_DRAW);
    glBindVertexArray(vao);
    for (GLuint i = 0; i < 3; i++) glEnableVertexAttribArray(i);
    glGenBuffers(1, &ubo);
    glBindBuffer(GL_UNIFORM_BUFFER, ubo);
    glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)ubo_size, 0, GL_STREAM_DRAW);
    int S = gl_rs;
    glGenFramebuffers(1, &efb_fbo);
    if (make_efb()) return -1;
    glGenFramebuffers(1, &copy_fbo);
    glGenFramebuffers(1, &rd_fbo);
    glGenFramebuffers(1, &dr_fbo);
    glViewport(0, 0, EFB_W * S, EFB_H * S);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    state_reset();
    return glGetError() == GL_NO_ERROR ? 0 : -1;
}

static void bind_efb(void)
{
    glBindFramebuffer(GL_FRAMEBUFFER, r_ms > 1 ? ms_fbo : efb_fbo);
    glViewport(0, 0, EFB_W * gl_rs, EFB_H * gl_rs);
}

static void bind_unit(int unit, GLuint t)
{
    if (st_tex[unit] == t) return;
    glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
    glBindTexture(GL_TEXTURE_2D, t);
    st_tex[unit] = t;
}

// Render targets are recycled by size. A new texture per EFB copy made NVIDIA wait for the GPU, worse at high scales.
#define NPOOL 256
static struct { GLuint t; int w, h; uint64_t frame; } pool[NPOOL];
static int npool;
static uint8_t is_tgt[NHANDLE];

static GLuint pool_get(int w, int h)
{
    for (int i = 0; i < npool; i++)
        if (pool[i].w == w && pool[i].h == h) {
            GLuint t = pool[i].t;
            pool[i] = pool[--npool];
            return t;
        }
    GLuint t = new_tex(w, h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
    return t;
}

static void pool_put(GLuint t, int w, int h)
{
    if (npool == NPOOL) {
        glDeleteTextures(1, &pool[0].t);
        pool[0] = pool[--npool];
        for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
    }
    pool[npool].t = t; pool[npool].w = w; pool[npool].h = h; pool[npool].frame = frames_done;
    npool++;
}

// Once per frame: frees targets that no copy took for 4 frames, such as the sizes of an old render scale.
static void pool_trim(void)
{
    for (int i = 0; i < npool;)
        if (pool[i].frame + 4 < frames_done) {
            glDeleteTextures(1, &pool[i].t);
            pool[i] = pool[--npool];
            for (int k = 0; k < 8; k++) st_tex[k] = (GLuint)-1;
        } else i++;
}

// ---- frame interpolation: textures that a replay can still read are freed two frames late ----
static int ip_on, ip_paced, ip_hold;
static struct ipfree { GLuint t; int w, h, tgt; uint64_t frame; } *ipf;
static int nipf, ipf_cap;

static void ip_free_now(const struct ipfree *e)
{
    if (e->tgt) pool_put(e->t, e->w, e->h);
    else {
        glDeleteTextures(1, &e->t);
        for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
    }
}

static void ip_drain(int all)
{
    for (int i = 0; i < nipf;)
        if (all || ipf[i].frame + 2 < frames_done) { ip_free_now(&ipf[i]); ipf[i] = ipf[--nipf]; }
        else i++;
}

static int ip_defer(GLuint t, int w, int h, int tgt)
{
    if (nipf == ipf_cap) {
        int c = ipf_cap ? ipf_cap * 2 : 1024;
        struct ipfree *p = realloc(ipf, sizeof *p * (size_t)c);
        if (!p) return 0;
        ipf = p;
        ipf_cap = c;
    }
    ipf[nipf++] = (struct ipfree){t, w, h, tgt, frames_done};
    return 1;
}

static void tex_release(int h)
{
    if (!names[h]) return;
    if (ip_on && ip_defer(names[h], tw[h], th[h], is_tgt[h])) names[h] = 0;
    else if (is_tgt[h]) pool_put(names[h], tw[h], th[h]);
    else {
        // a deleted name can come back from glGenTextures, so the unit cache must forget it
        glDeleteTextures(1, &names[h]);
        for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
    }
    names[h] = 0;
    is_tgt[h] = 0;
}

static void r_tex(const cmd_tex *c)
{
    int h = c->h;
    // interpolation: a new name for each upload, as a replay of the last frame may still read the old one
    if (names[h] && (tw[h] != c->w || th[h] != c->hgt || c->target || is_tgt[h] || ip_on)) tex_release(h);
    if (c->target) {
        names[h] = pool_get(c->w, c->hgt);
        is_tgt[h] = 1;
        tw[h] = c->w;
        th[h] = c->hgt;
        return;
    }
    int fresh = !names[h];
    if (fresh) glGenTextures(1, &names[h]);
    gst.uploads++;
    gst.upload_px += (uint64_t)c->w * (uint64_t)c->hgt;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, names[h]);
    st_tex[0] = (GLuint)-1;
    const uint8_t *px = (const uint8_t *)(c + 1);
    for (int l = 0; l < c->nlev; l++) {
        int w = c->w >> l, hh = c->hgt >> l;
        w = w ? w : 1; hh = hh ? hh : 1;
        if (fresh) glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA8, w, hh, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        else glTexSubImage2D(GL_TEXTURE_2D, l, 0, 0, w, hh, GL_RGBA, GL_UNSIGNED_BYTE, px);
        px += (size_t)w * hh * 4;
    }
    if (fresh) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, c->nlev > 1 ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, c->nlev - 1);
    }
    tw[h] = c->w;
    th[h] = c->hgt;
}

static void r_texfree(int h)
{
    tex_release(h);
    for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
}

static const GLenum bsrc_gl[8] = {GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC1_ALPHA, GL_ONE_MINUS_SRC1_ALPHA,
                                  GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
static const GLenum bdst_gl[8] = {GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC1_ALPHA, GL_ONE_MINUS_SRC1_ALPHA,
                                  GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};

// An EFB format without alpha reads destination alpha as 255.
static GLenum no_dst_alpha(GLenum f, int alpha)
{
    if (alpha) return f;
    return f == GL_DST_ALPHA ? GL_ONE : f == GL_ONE_MINUS_DST_ALPHA ? GL_ZERO : f;
}

// Draws are staged and sent in batches: one buffer upload each for vertices, indices and uniforms.
typedef struct { cmd_draw h; size_t voff, ioff, uoff, xoff; int var; } pend_draw;
static pend_draw *pd;
static int npd, pd_cap;
static uint8_t *vst, *ist, *ust;
static size_t vn, in_, un, vcap, icap, ucap;
static long xoff_batch = -1, uoff_last = -1;
static int var_last = -1, var_last_raw = -1;
static gl_xubo cur_x;
uint64_t gfx_gl_phase_ns[6];        // stage, submit, textures, EFB copies and clears, read-backs, XFB

static size_t align_up(size_t v, size_t a) { return (v + a - 1) / a * a; }

static uint8_t *stage(uint8_t **buf, size_t *n, size_t *cap, size_t align, size_t len, size_t *off)
{
    *off = align_up(*n, align);
    if (*off + len > *cap) {
        size_t c = *cap ? *cap : (size_t)1 << 20;
        while (c < *off + len) c *= 2;
        uint8_t *p = realloc(*buf, c);
        if (!p) return 0;
        *buf = p;
        *cap = c;
    }
    *n = *off + len;
    return *buf + *off;
}

static void flush_draws(void);

static void r_draw(const cmd_draw *c)
{
    if (!c->nverts) return;
    const uint8_t *src = c->big ? (const uint8_t *)c->big : (const uint8_t *)(c + 1);
    int raw = c->stride == 0;
    if (raw && c->xnew) { memcpy(&cur_x, src, sizeof cur_x); src += sizeof cur_x; xoff_batch = -1; }
    if (npd == pd_cap) {
        int nc = pd_cap ? pd_cap * 2 : 1024;
        pend_draw *p = realloc(pd, sizeof *p * (size_t)nc);
        if (!p) return;
        pd = p;
        pd_cap = nc;
    }
    pend_draw *q = &pd[npd];
    memcpy(&q->h, c, sizeof *c);
    size_t ua = (size_t)ubo_align;
    // consecutive draws often share the TEV block, and then the variant
    if (uoff_last >= 0 && !memcmp(ust + uoff_last, &c->u, sizeof c->u)) {
        q->uoff = (size_t)uoff_last;
        if (var_last_raw != raw) { var_last = var_find(&c->u, raw); var_last_raw = raw; }
    } else {
        var_last = var_find(&c->u, raw);
        var_last_raw = raw;
        uint8_t *p = stage(&ust, &un, &ucap, ua, sizeof c->u, &q->uoff);
        if (!p) return;
        memcpy(p, &c->u, sizeof c->u);
        uoff_last = (long)q->uoff;
    }
    q->var = var_last;
    q->xoff = 0;
    if (raw) {
        if (xoff_batch < 0) {
            uint8_t *p = stage(&ust, &un, &ucap, ua, sizeof cur_x, &q->xoff);
            if (!p) return;
            memcpy(p, &cur_x, sizeof cur_x);
            xoff_batch = (long)q->xoff;
        }
        q->xoff = (size_t)xoff_batch;
    }
    size_t vs = raw ? (size_t)c->vstride : c->stride * sizeof(float), vbytes = (size_t)c->nverts * vs;
    // a vertex block starts on a multiple of its stride, so draws can share attribute pointers
    uint8_t *p = stage(&vst, &vn, &vcap, vs, vbytes, &q->voff);
    if (!p) return;
    memcpy(p, src, vbytes);
    if (raw) {
        size_t ib = (size_t)c->nidx * (c->idx16 ? 2 : 4);
        p = stage(&ist, &in_, &icap, 4, ib, &q->ioff);
        if (!p) return;
        memcpy(p, src + vbytes, ib);
    }
    npd++;
    if (vn > ((size_t)24 << 20) || npd >= 8192) flush_draws();
}

static int st_vstride = -1, st_voff[15], st_cstride = -1;

static void issue(const pend_draw *q)
{
    const cmd_draw *c = &q->h;
    int S = gl_rs;
    int sc[4] = {c->sc[0] * S, c->sc[1] * S, (c->sc[2] - c->sc[0] + 1) * S, (c->sc[3] - c->sc[1] + 1) * S};
    if (sc[2] <= 0 || sc[3] <= 0) return;
    if (memcmp(sc, st_sc, sizeof sc)) { glScissor(sc[0], sc[1], sc[2], sc[3]); memcpy(st_sc, sc, sizeof sc); }
    set_cap(GL_DEPTH_TEST, c->zen, &st_depth);
    if (c->zen && st_zf != c->zfunc) { glDepthFunc(GL_NEVER + (GLenum)c->zfunc); st_zf = c->zfunc; }
    if (c->zen && st_dmask != c->zupd) { glDepthMask((GLboolean)c->zupd); st_dmask = c->zupd; }
    int cm = c->cupd | c->aupd << 1;
    if (cm != st_cmask) { glColorMask(c->cupd, c->cupd, c->cupd, c->aupd); st_cmask = cm; }
    set_cap(GL_COLOR_LOGIC_OP, c->logic, &st_logic);
    if (c->logic && st_lop != c->lop) { glLogicOp(GL_CLEAR + (GLenum)c->lop); st_lop = c->lop; }
    set_cap(GL_BLEND, c->blend, &st_blend);
    if (c->blend) {
        int bf[6];
        if (c->bsub) {
            bf[0] = GL_ONE; bf[1] = GL_ONE; bf[4] = GL_FUNC_REVERSE_SUBTRACT;
        } else {
            bf[0] = (int)no_dst_alpha(bsrc_gl[c->bsrc], c->alpha);
            bf[1] = (int)no_dst_alpha(bdst_gl[c->bdst], c->alpha);
            bf[4] = GL_FUNC_ADD;
        }
        // constant alpha replaces the blended alpha
        bf[2] = c->kalpha ? GL_ONE : bf[0];
        bf[3] = c->kalpha ? GL_ZERO : bf[1];
        bf[5] = c->kalpha ? GL_FUNC_ADD : bf[4];
        if (memcmp(bf, st_bf, sizeof bf)) {
            glBlendFuncSeparate((GLenum)bf[0], (GLenum)bf[1], (GLenum)bf[2], (GLenum)bf[3]);
            glBlendEquationSeparate((GLenum)bf[4], (GLenum)bf[5]);
            memcpy(st_bf, bf, sizeof bf);
        }
    }
    for (int m = 0; m < 8; m++) {
        if (!c->tex[m]) continue;
        bind_unit(m, names[c->tex[m]]);
        GLuint sm = c->u.mapi[m][0] & 256 ? get_sampler(c->u.mapi[m][0]) : 0;
        if (st_samp[m] != sm) { glBindSampler((GLuint)m, sm); st_samp[m] = sm; }
    }
    if (st_uoff != (long)q->uoff) {
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, ubo, (GLintptr)q->uoff, sizeof(gl_ubo));
        st_uoff = (long)q->uoff;
    }
    int raw = c->stride == 0;
    GLuint pr = var_prog(q->var, raw);
    if (st_prog != (int)pr) { glUseProgram(pr); st_prog = (int)pr; gst.progsw++; }
    if (st_vao != raw) { glBindVertexArray(raw ? vao_gpu : vao); st_vao = raw; gst.v1sw++; }
    if (st_clip != 1) { glEnable(GL_CLIP_DISTANCE0); glEnable(GL_CLIP_DISTANCE1); st_clip = 1; }
    gst.draws++;
    int cull = raw ? c->cull : 0;
    set_cap(GL_CULL_FACE, cull != 0, &st_cull);
    // GX front faces are clockwise with y down, which GL sees as counter-clockwise
    if (cull && st_cullf != cull) { glCullFace(cull == 1 ? GL_BACK : GL_FRONT); st_cullf = cull; }
    if (!raw) {
        GLsizei st = (GLsizei)(c->stride * sizeof(float));
        if (st_cstride != (int)c->stride) {
            glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, st, (const void *)0);
            glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, st, (const void *)16);
            glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, st, (const void *)32);
            int ntg = (int)(c->stride - 12) / 3;
            for (int k = 0; k < 8; k++) {
                if (k < ntg) {
                    glVertexAttribPointer((GLuint)(3 + k), 3, GL_FLOAT, GL_FALSE, st, (const void *)(uintptr_t)(48 + 12 * k));
                    glEnableVertexAttribArray((GLuint)(3 + k));
                } else glDisableVertexAttribArray((GLuint)(3 + k));
            }
            st_cstride = (int)c->stride;
        }
        glDrawArrays(GL_TRIANGLES, (GLint)(q->voff / (size_t)st), (GLsizei)c->nverts);
        return;
    }
    if (st_xoff != (long)q->xoff) {
        glBindBufferRange(GL_UNIFORM_BUFFER, 1, ubo, (GLintptr)q->xoff, sizeof(gl_xubo));
        st_xoff = (long)q->xoff;
    }
    if (st_vstride != c->vstride || memcmp(st_voff, c->voff, sizeof st_voff)) {
        GLsizei st = c->vstride;
        static const GLint size[15] = {3, 3, 2, 2, 2, 2, 2, 2, 2, 2, 4, 4, 1, 4, 4};
        for (GLuint i = 0; i < 15; i++) {
            const void *o = (const void *)(uintptr_t)c->voff[i];
            if (c->voff[i] < 0) { glDisableVertexAttribArray(i); continue; }
            if (i >= 12) glVertexAttribIPointer(i, size[i], GL_UNSIGNED_BYTE, st, o);
            else if (i >= 10) glVertexAttribPointer(i, 4, GL_UNSIGNED_BYTE, GL_TRUE, st, o);
            else glVertexAttribPointer(i, size[i], GL_FLOAT, GL_FALSE, st, o);
            glEnableVertexAttribArray(i);
        }
        st_vstride = c->vstride;
        memcpy(st_voff, c->voff, sizeof st_voff);
    }
    if (c->voff[1] < 0) glVertexAttrib3f(1, c->cnrm[0], c->cnrm[1], c->cnrm[2]);
    for (int k = 0; k < 8; k++)
        if (c->voff[2 + k] < 0) glVertexAttrib2f((GLuint)(2 + k), c->cuv[k][0], c->cuv[k][1]);
    if (c->voff[12] < 0) {
        glVertexAttribI4ui(12, c->cmtx[0], 0, 0, 0);
        glVertexAttribI4ui(13, c->cmtx[1], c->cmtx[2], c->cmtx[3], c->cmtx[4]);
        glVertexAttribI4ui(14, c->cmtx[5], c->cmtx[6], c->cmtx[7], c->cmtx[8]);
    }
    glDrawElementsBaseVertex(GL_TRIANGLES, (GLsizei)c->nidx, c->idx16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
                             (const void *)(uintptr_t)q->ioff, (GLint)(q->voff / (size_t)c->vstride));
}

static void flush_draws(void)
{
    if (!npd) return;
    uint64_t t0 = rt_host_ns();
    gq_phase(GQ_DRAW);
    ms_rv_ok = 0;
    v1rv_ok = 0;
    set_aniso();
    gst.vbytes += vn;
    gst.ibytes += in_;
    gst.ubytes += un;
    glBindBuffer(GL_UNIFORM_BUFFER, ubo);
    glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)un, ust, GL_STREAM_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)vn, vst, GL_STREAM_DRAW);
    if (in_) {
        glBindVertexArray(vao_gpu);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)in_, ist, GL_STREAM_DRAW);
        st_vao = -1;
    }
    var_pump(0);
    st_uoff = st_xoff = -1;
    for (int i = 0; i < npd; i++) issue(&pd[i]);
    npd = 0;
    vn = in_ = un = 0;
    xoff_batch = uoff_last = -1;
    gfx_gl_phase_ns[1] += rt_host_ns() - t0;
}

// Raw state changes outside r_draw; the cache is reset after them.
static void plain_state(void)
{
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    // Mesa rejects a draw to two buffers while dual-source factors are set, even with blending off
    glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_COLOR_LOGIC_OP);
    glDisable(GL_CULL_FACE);
    glDisable(GL_CLIP_DISTANCE0);
    glDisable(GL_CLIP_DISTANCE1);
    glColorMask(1, 1, 1, 1);
    state_reset();
}

static void restore_draw_state(void)
{
    bind_efb();
    glEnable(GL_SCISSOR_TEST);
    glUseProgram(prog_draw);
    glBindVertexArray(vao);
}

static void r_copy(const cmd_copy *c)
{
    plain_state();
    // the MS shader reads the samples of the EFB itself, so a copy needs no resolve pass
    int ms = r_ms > 1;
    glBindFramebuffer(GL_FRAMEBUFFER, copy_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, names[c->view], 0);
    static const GLenum bufs[1] = {GL_COLOR_ATTACHMENT0};
    glDrawBuffers(1, bufs);
    glViewport(0, 0, c->w, c->h);
    glUseProgram(ms ? prog_copy_ms : prog_copy);
    glBindVertexArray(vao_empty);
    GLenum tgt = ms ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(tgt, ms ? ms_col : efb_col);
    glBindSampler(0, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(tgt, ms ? ms_z : efb_z);
    glBindSampler(1, 0);
    st_samp[0] = st_samp[1] = 0;
    GLint *L = loc_cp[ms];
    glUniform4i(L[0], c->src[0], c->src[1], c->src[2], c->src[3]);
    glUniform4i(L[1], c->half, c->filt, c->clampf, c->depth);
    glUniform4i(L[2], c->tap[0], c->tap[1], c->tap[2], c->alpha);
    glUniform4i(L[3], c->inten, c->fmt, gl_rs, c->div > 0 ? c->div : 1);
    if (ms) glUniform1i(loc_ns, r_ms);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (ms) { glBindTexture(tgt, 0); glActiveTexture(GL_TEXTURE0); glBindTexture(tgt, 0); }
    gst.copies++;
    gst.copy_px += (uint64_t)c->w * (uint64_t)c->h;
    gst.v1copy_px += (uint64_t)c->w * (uint64_t)c->h * (uint64_t)(c->div > 0 ? c->div * c->div : 1);
    v1_resolve(ms, c->src[0] - gl_rs, c->src[1] - gl_rs, c->src[0] + c->src[2] + gl_rs, c->src[1] + c->src[3] + gl_rs);
    restore_draw_state();
}

static void blit(GLuint src, int sx0, int sy0, int sx1, int sy1, GLuint dst, int dx0, int dy0, int dx1, int dy1, GLenum filt)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, rd_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dr_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
    glBlitFramebuffer(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, GL_COLOR_BUFFER_BIT, filt);
    if (gl_debug && glGetError())
        fprintf(stderr, "gl: blit %u %d,%d-%d,%d -> %u %d,%d-%d,%d read %04x draw %04x\n", src, sx0, sy0, sx1, sy1, dst, dx0, dy0, dx1, dy1,
                glCheckFramebufferStatus(GL_READ_FRAMEBUFFER), glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER));
}

// Staging textures for composites. A texture the GPU may still read is not written again: the driver
// made the render thread wait for the whole frame. Reuse waits 4 frames, the most a driver queues ahead.
#define NSTAGE 16
static struct { GLuint t; int w, h; uint64_t frame; } stg[NSTAGE];

static GLuint stage_get(int w, int h)
{
    int k = -1;
    for (int i = 0; i < NSTAGE && k < 0; i++)
        if (stg[i].t && stg[i].w == w && stg[i].h == h && stg[i].frame + 4 <= frames_done) k = i;
    for (int i = 0; i < NSTAGE && k < 0; i++)
        if (!stg[i].t) k = i;
    if (k < 0) {
        k = 0;
        for (int i = 1; i < NSTAGE; i++) if (stg[i].frame < stg[k].frame) k = i;
    }
    if (stg[k].t && (stg[k].w != w || stg[k].h != h)) { glDeleteTextures(1, &stg[k].t); stg[k].t = 0; }
    if (!stg[k].t) {
        stg[k].t = new_tex(w, h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
        stg[k].w = w; stg[k].h = h;
        for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
    }
    stg[k].frame = frames_done;
    return stg[k].t;
}

static void r_compose(const cmd_compose *c)
{
    int S = gl_rs, h = c->h;
    plain_state();
    if (names[h] && (tw[h] != c->w * S || th[h] != c->hgt * S || !is_tgt[h] || ip_on)) tex_release(h);
    if (!names[h]) { names[h] = pool_get(c->w * S, c->hgt * S); is_tgt[h] = 1; tw[h] = c->w * S; th[h] = c->hgt * S; }
    // the memory image goes through a staging texture: a new one per composite made the driver wait
    GLuint tmp = stage_get(c->w, c->hgt);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tmp);
    st_tex[0] = (GLuint)-1;
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, c->w, c->hgt, GL_RGBA, GL_UNSIGNED_BYTE, c + 1);
    blit(tmp, 0, 0, c->w, c->hgt, names[h], 0, 0, c->w * S, c->hgt * S, GL_NEAREST);
    const int32_t (*r)[8] = (const void *)((const uint8_t *)(c + 1) + (size_t)c->w * c->hgt * 4);
    for (int i = 0; i < c->nrect; i++) {
        int k = r[i][7];
        blit(names[r[i][0]], r[i][1] * k, r[i][2] * k, (r[i][1] + r[i][3]) * k, (r[i][2] + r[i][4]) * k, names[h], r[i][5] * S,
             r[i][6] * S, (r[i][5] + r[i][3]) * S, (r[i][6] + r[i][4]) * S, k == S ? GL_NEAREST : GL_LINEAR);
    }
    gst.composes++;
    restore_draw_state();
}

static void r_read(const cmd_read *c)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, rd_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, names[c->h], 0);
    glReadPixels(0, 0, c->w, c->hgt, GL_RGBA, GL_UNSIGNED_BYTE, c->out);
    bind_efb();
}

static void r_clear(const cmd_clear *c)
{
    int S = gl_rs;
    plain_state();
    bind_efb();
    glEnable(GL_SCISSOR_TEST);
    glScissor(c->x * S, c->y * S, c->w * S, c->h * S);
    glColorMask(c->cu, c->cu, c->cu, c->au);
    glDepthMask(c->zu);
    glClearColor(c->c[0], c->c[1], c->c[2], c->c[3]);
    glClearDepth(c->z * (16777216.0 / 16777215.0));
    glClear((c->cu || c->au ? GL_COLOR_BUFFER_BIT : 0) | (c->zu ? GL_DEPTH_BUFFER_BIT : 0));
    ms_rv_ok = 0;
    v1rv_ok = 0;
    restore_draw_state();
}

static GLuint ov_fbo, ov_tex;
static int ov_w, ov_h;
#ifdef _WIN32
static int vsync_set = -1;
#endif

// Writes rgba rows (bottom row first when flip) as a PNG.
static void png_rgba(const char *path, const uint8_t *px, int w, int h, int flip, uint64_t draws)
{
    uint8_t *rgb = malloc((size_t)w * h * 3);
    if (!rgb) return;
    for (int y = 0; y < h; y++) {
        const uint8_t *s = px + 4 * (size_t)w * (flip ? h - 1 - y : y);
        for (int x = 0; x < w; x++) memcpy(rgb + 3 * ((size_t)y * w + x), s + 4 * x, 3);
    }
    if (!gfx_png_write(path, rgb, w, h)) printf("gfx: wrote %s (%dx%d, %llu draws)\n", path, w, h, (unsigned long long)draws);
    free(rgb);
}

// Unit u holds t with no sampler object, for the post passes.
static void post_bind(int u, GLuint t)
{
    glActiveTexture(GL_TEXTURE0 + (GLenum)u);
    glBindTexture(GL_TEXTURE_2D, t);
    glBindSampler((GLuint)u, 0);
    st_samp[u] = 0;
    st_tex[u] = (GLuint)-1;
}

static void post_target(GLuint t, int w, int h)
{
    if (!pp_fbo) glGenFramebuffers(1, &pp_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, pp_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    glViewport(0, 0, w, h);
}

static GLuint smaa_prog(int pass)
{
    char def[32];
    snprintf(def, sizeof def, "#define PASS %d\n", pass);
    const char *v[4] = {gl_smaa_vs_pre, def, smaa_src, gl_smaa_vs_main}, *f[4] = {gl_smaa_fs_pre, def, smaa_src, gl_smaa_fs_main};
    GLuint p = link_shaders(compile_shn(GL_VERTEX_SHADER, v, 4), compile_shn(GL_FRAGMENT_SHADER, f, 4));
    if (!p) return 0;
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "tex0"), 0);
    glUniform1i(glGetUniformLocation(p, "tex1"), 1);
    glUniform1i(glGetUniformLocation(p, "tex2"), 2);
    loc_rtm[pass] = glGetUniformLocation(p, "rtm");
    return p;
}

// SMAA programs and the area and search tables, made on first use; 0 when they do not compile.
static int smaa_init(void)
{
    if (smaa_ok) return smaa_ok > 0;
    smaa_ok = -1;
    for (int i = 0; i < 3; i++)
        if (!(prog_smaa[i] = smaa_prog(i))) return 0;
    smaa_tex[2] = new_tex(AREATEX_WIDTH, AREATEX_HEIGHT, GL_RG8, GL_RG, GL_UNSIGNED_BYTE);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, AREATEX_WIDTH, AREATEX_HEIGHT, GL_RG, GL_UNSIGNED_BYTE, areaTexBytes);
    tex_linear();
    smaa_tex[3] = new_tex(SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, GL_R8, GL_RED, GL_UNSIGNED_BYTE);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, GL_RED, GL_UNSIGNED_BYTE, searchTexBytes);
    smaa_ok = 1;
    return 1;
}

// Post AA of the w x h source rectangle at x, y of src into pp_tex[1]; 0 when nothing was done.
static int post_aa(int aa, GLuint srct, int x, int y, int w, int h)
{
    if (aa == AA_SMAA && !smaa_init()) aa = AA_FXAA;
    if (pp_w != w || pp_h != h) {
        if (!pp_fbo) glGenFramebuffers(1, &pp_fbo);
        for (int i = 0; i < 4; i++) {
            GLuint *t = i < 2 ? &pp_tex[i] : &smaa_tex[i - 2];
            if (*t) glDeleteTextures(1, t);
            *t = new_tex(w, h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
            tex_linear();
        }
        pp_w = w;
        pp_h = h;
    }
    blit(srct, x, y, x + w, y + h, pp_tex[0], 0, 0, w, h, GL_NEAREST);
    glBindVertexArray(vao_empty);
    if (aa == AA_FXAA) {
        post_target(pp_tex[1], w, h);
        glUseProgram(prog_fxaa);
        post_bind(0, pp_tex[0]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        return 1;
    }
    // edges, then blend weights, then neighbourhood blending; the first two targets start clear
    GLuint src[3][3] = {{pp_tex[0], 0, 0}, {smaa_tex[0], smaa_tex[2], smaa_tex[3]}, {pp_tex[0], smaa_tex[1], 0}};
    GLuint dst[3] = {smaa_tex[0], smaa_tex[1], pp_tex[1]};
    for (int p = 0; p < 3; p++) {
        post_target(dst[p], w, h);
        if (p < 2) { glClearColor(0, 0, 0, 0); glClear(GL_COLOR_BUFFER_BIT); }
        glUseProgram(prog_smaa[p]);
        glUniform4f(loc_rtm[p], 1.0f / (float)w, 1.0f / (float)h, (float)w, (float)h);
        for (int u = 0; u < 3; u++)
            if (src[p][u]) post_bind(u, src[p][u]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    return 1;
}

// Draws the XFB rectangle into a tw x th target: resolve, post AA, then scale and gamma.
// fit keeps the 4:3 or 16:9 shape with black bars; flip puts the top row at the top of a GL target.
static void present_into(GLuint fbo, int tw, int th, int fit, int flip, int x0, int y0, int w, int h)
{
    int S = gl_rs, sr[4] = {x0 * S, y0 * S, w * S, h * S}, d[4] = {0, 0, tw, th};
    plain_state();
    v1_resolve(r_ms > 1, sr[0], sr[1], sr[0] + sr[2], sr[1] + sr[3]);
    resolve(sr[0], sr[1], sr[0] + sr[2], sr[1] + sr[3]);
    GLuint src = efb_col;
    if (fit) gfx_fit_rect(tw, th, settings.widescreen, d);
    float g = settings.gamma >= 0.1f ? settings.gamma : 1.0f;
    // effects_res native: post AA runs on the picture at the output size, after the scale
    int late = settings.post_aa != AA_OFF && settings.copy_res == COPYRES_NATIVE && (sr[2] > d[2] || sr[3] > d[3]);
    gq_phase(GQ_POST);
    int aa = !late && settings.post_aa != AA_OFF && post_aa(settings.post_aa, efb_col, sr[0], sr[1], sr[2], sr[3]);
    gq_phase(GQ_PRESENT);
    if (aa) {
        src = pp_tex[1];
        sr[0] = sr[1] = 0;
    }
    GLuint mid = 0;
    if (late) {
        mid = pool_get(d[2], d[3]);
        post_target(mid, d[2], d[3]);
        glUseProgram(prog_present);
        glBindVertexArray(vao_empty);
        post_bind(0, src);
        glUniform4f(loc_pr[0], (float)sr[0], (float)sr[1], (float)sr[2], (float)sr[3]);
        glUniform4f(loc_pr[1], 0.0f, 0.0f, (float)d[2], (float)d[3]);
        glUniform2f(loc_pr[2], 1.0f / g, 0.0f);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        gq_phase(GQ_POST);
        late = post_aa(settings.post_aa, mid, 0, 0, d[2], d[3]);
        gq_phase(GQ_PRESENT);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, tw, th);
    if (d[2] != tw || d[3] != th) { glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); }
    if (mid) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rd_fbo);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, late ? pp_tex[1] : mid, 0);
        glBlitFramebuffer(0, 0, d[2], d[3], d[0], flip ? d[1] + d[3] : d[1], d[0] + d[2], flip ? d[1] : d[1] + d[3],
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        pool_put(mid, d[2], d[3]);
    } else if (fabsf(g - 1.0f) < 1e-3f && sr[2] <= d[2] && sr[3] <= d[3]) {
        // plain magnification: one blit, as before
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rd_fbo);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src, 0);
        glBlitFramebuffer(sr[0], sr[1], sr[0] + sr[2], sr[1] + sr[3], d[0], flip ? d[1] + d[3] : d[1], d[0] + d[2],
                          flip ? d[1] : d[1] + d[3], GL_COLOR_BUFFER_BIT, sr[2] == d[2] && sr[3] == d[3] ? GL_NEAREST : GL_LINEAR);
    } else {
        glViewport(d[0], d[1], d[2], d[3]);
        glUseProgram(prog_present);
        glBindVertexArray(vao_empty);
        post_bind(0, src);
        glUniform4f(loc_pr[0], (float)sr[0], (float)sr[1], (float)sr[2], (float)sr[3]);
        glUniform4f(loc_pr[1], (float)d[0], (float)d[1], (float)d[2], (float)d[3]);
        glUniform2f(loc_pr[2], 1.0f / g, flip ? 1.0f : 0.0f);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    plain_state();
    glBindVertexArray(vao);
    glActiveTexture(GL_TEXTURE0);
}

// Offscreen target for dumps and for the GBWII_GL_DUMP_WIN window stand-in.
static GLuint target(int w, int h)
{
    if (tgt_w != w || tgt_h != h) {
        if (tgt_tex) glDeleteTextures(1, &tgt_tex);
        if (!tgt_fbo) glGenFramebuffers(1, &tgt_fbo);
        tgt_tex = new_tex(w, h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
        glBindFramebuffer(GL_FRAMEBUFFER, tgt_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tgt_tex, 0);
        tgt_w = w;
        tgt_h = h;
        for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
    }
    return tgt_fbo;
}

static void dump_fbo(GLuint fbo, int w, int h, const char *path, uint64_t draws)
{
    uint8_t *px = malloc((size_t)w * h * 4);
    if (!px) return;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    png_rgba(path, px, w, h, 1, draws);
    free(px);
}

// The frame plus the ImGui overlay in ov_tex (GL row order), at the window size or the dump size.
static void overlay_frame(int x0, int y0, int w, int h, int ow, int oh, int fit)
{
    if (ov_w != ow || ov_h != oh) {
        if (ov_tex) glDeleteTextures(1, &ov_tex);
        if (!ov_fbo) glGenFramebuffers(1, &ov_fbo);
        ov_tex = new_tex(ow, oh, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
        glBindFramebuffer(GL_FRAMEBUFFER, ov_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ov_tex, 0);
        ov_w = ow;
        ov_h = oh;
        for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
    }
    // the overlay comes after post AA and gamma, so the UI keeps its own pixels
    present_into(ov_fbo, ow, oh, fit, 1, x0, y0, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, ov_fbo);
    glViewport(0, 0, ow, oh);
    ui_render(ow, oh);
    plain_state();
    glBindVertexArray(vao);
    glActiveTexture(GL_TEXTURE0);
    for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
}

static void r_rescale(int ms)
{
    plain_state();
    r_ms_req = ms;
    if (efb_s != gl_rs) make_efb();
    else if (ms != r_ms) make_ms();
    restore_draw_state();
}

static int dump_raw_too;

// The EFB rectangle at the render scale, as stored (resolved when MSAA is on).
static void dump_raw(const char *path, int x0, int y0, int w, int h, uint64_t draws)
{
    int S = gl_rs;
    size_t n = (size_t)w * S * h * S;
    uint8_t *px = malloc(n * 4), *rgb = malloc(n * 3);
    if (px && rgb) {
        plain_state();
        resolve(x0 * S, y0 * S, (x0 + w) * S, (y0 + h) * S);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, efb_fbo);
        glReadPixels(x0 * S, y0 * S, w * S, h * S, GL_RGBA, GL_UNSIGNED_BYTE, px);
        for (size_t i = 0; i < n; i++) memcpy(rgb + 3 * i, px + 4 * i, 3);
        if (!gfx_png_write(path, rgb, w * S, h * S))
            printf("gfx: wrote %s (%dx%d, %llu draws)\n", path, w * S, h * S, (unsigned long long)draws);
    }
    free(px);
    free(rgb);
}

static void r_xfb(const cmd_xfb *c)
{
    int S = gl_rs, O = gfx_scale, x0 = c->x, y0 = c->y, w = c->w, h = c->h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x0 + w > EFB_W) w = EFB_W - x0;
    if (y0 + h > EFB_H) h = EFB_H - y0;
    if (w <= 0 || h <= 0) return;
    // ww x wh: the real window, or the stand-in that GBWII_GL_DUMP_WIN sets up for tests
    // ip_hold: interpolation shows the replays of this frame, so the frame itself only goes to the dump
    int ww = 0, wh = 0, real = 0, ov = ui_overlay_wanted(), show = c->show && !ip_hold;
#ifdef _WIN32
    RECT cr = {0, 0, 0, 0};
    if (win && show) GetClientRect(win, &cr);
    if (cr.right > 0 && cr.bottom > 0) ww = cr.right, wh = cr.bottom, real = 1;
    if (swap_interval && vsync_set != settings.vsync) swap_interval(vsync_set = settings.vsync);
#endif
    if (!real && emu_w > 0 && (show || c->path[0])) ww = emu_w, wh = emu_h;
    int feat = S != O || r_ms > 1 || settings.post_aa != AA_OFF || fabsf(settings.gamma - 1.0f) >= 1e-3f;
    if (ov && (ww > 0 || c->path[0])) {
        int ow = ww > 0 ? ww : w * O, oh = ww > 0 ? wh : h * O;
        overlay_frame(x0, y0, w, h, ow, oh, ww > 0);
        if (c->path[0]) dump_fbo(ov_fbo, ow, oh, c->path, c->draws);
#ifdef _WIN32
        if (real) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, ov_fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            glBlitFramebuffer(0, 0, ow, oh, 0, 0, ow, oh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            gq_stop();
            SwapBuffers(hdc);
            plat_win32_frame();
        }
#endif
        restore_draw_state();
        return;
    }
    if (!real && ww > 0) {
        GLuint t = target(ww, wh);
        present_into(t, ww, wh, 1, 1, x0, y0, w, h);
        if (c->path[0]) dump_fbo(t, ww, wh, c->path, c->draws);
    } else if (c->path[0] && feat) {
        GLuint t = target(w * O, h * O);
        present_into(t, w * O, h * O, 0, 1, x0, y0, w, h);
        dump_fbo(t, w * O, h * O, c->path, c->draws);
    } else if (c->path[0]) dump_raw(c->path, x0, y0, w, h, c->draws);
    if (c->path[0] && feat && dump_raw_too) {
        // GBWII_GL_DUMP_RAW: the EFB before the present pass, beside the dump, for tests
        char p[1120];
        snprintf(p, sizeof p, "%.*s_raw.png", (int)strlen(c->path) - 4, c->path);
        dump_raw(p, x0, y0, w, h, c->draws);
    }
#ifdef _WIN32
    if (real) {
        present_into(0, ww, wh, 1, 1, x0, y0, w, h);
        gq_stop();
        SwapBuffers(hdc);
        plat_win32_frame();
    }
#endif
    restore_draw_state();
}

static void host_sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000};
    nanosleep(&ts, 0);
#endif
}

// ---- frame interpolation: the last guest frame drawn again with blended matrices (GFX_V2.md) ----

static GLuint ip_snapbuf[2][NHANDLE], *ip_snap[2] = {ip_snapbuf[0], ip_snapbuf[1]};    // names at frame start: replay, record
static GLuint ip_sv_names[NHANDLE];
static int ip_sv_tw[NHANDLE], ip_sv_th[NHANDLE];
static uint8_t ip_sv_tgt[NHANDLE];
static struct iptmp { GLuint t; int w, h; } *ip_tmp;
static int nip_tmp, ip_tmp_cap, ip_shown, ip_rescaled, ip_dump_env = -1;
static double ip_cost;              // wall ns of a replay, smoothed
// over: a replay costs more than half a guest frame, so the real frames show and a replay runs only to measure
static int ip_over, ip_held, ip_probe;
// the replay EFB, swapped in for the length of a replay
static GLuint ia_fbo, ia_col, ia_z, ia_msfbo, ia_mscol, ia_msz;
static int ia_s, ia_ms = 1;
static GLuint ipq[8];
static int ipq_busy[8], ipq_up;

static void ip_swap_efb(void)
{
    GLuint t;
    t = efb_fbo; efb_fbo = ia_fbo; ia_fbo = t;
    t = efb_col; efb_col = ia_col; ia_col = t;
    t = efb_z; efb_z = ia_z; ia_z = t;
    t = ms_fbo; ms_fbo = ia_msfbo; ia_msfbo = t;
    t = ms_col; ms_col = ia_mscol; ia_mscol = t;
    t = ms_z; ms_z = ia_msz; ia_msz = t;
    int k = efb_s; efb_s = ia_s; ia_s = k;
    k = r_ms; r_ms = ia_ms; ia_ms = k;
    ms_rv_ok = v1rv_ok = 0;
}

// Render targets that a replay takes from the pool; they go back when it ends.
static void ip_tmp_add(GLuint t, int w, int h)
{
    if (!t) return;
    if (nip_tmp == ip_tmp_cap) {
        int c = ip_tmp_cap ? ip_tmp_cap * 2 : 256;
        struct iptmp *p = realloc(ip_tmp, sizeof *p * (size_t)c);
        if (!p) { ip_defer(t, w, h, 1); return; }
        ip_tmp = p;
        ip_tmp_cap = c;
    }
    ip_tmp[nip_tmp++] = (struct iptmp){t, w, h};
}

static void ipq_collect(void)
{
    for (int i = 0; i < 8; i++) {
        GLint done = 0;
        GLuint64 v = 0;
        if (!ipq_busy[i]) continue;
        glGetQueryObjectiv(ipq[i], GL_QUERY_RESULT_AVAILABLE, &done);
        if (!done) continue;
        glGetQueryObjectui64v(ipq[i], GL_QUERY_RESULT, &v);
        gi_gpu_ns(v);
        ipq_busy[i] = 0;
    }
}

static int ipq_begin(void)
{
    if (!gq_ok) return -1;
    if (!ipq_up) { glGenQueries(8, ipq); ipq_up = 1; }
    ipq_collect();
    for (int i = 0; i < 8; i++)
        if (!ipq_busy[i]) { glBeginQuery(GL_TIME_ELAPSED, ipq[i]); ipq_busy[i] = 1; return i; }
    return -1;
}

static void ip_rec_draw(const cmd_draw *c)
{
    if (!c->nverts) return;
    int raw = c->stride == 0;
    const uint8_t *src = c->big ? (const uint8_t *)c->big : (const uint8_t *)(c + 1);
    size_t xb = raw && c->xnew ? sizeof(gl_xubo) : 0;
    size_t vb = (size_t)c->nverts * (raw ? (size_t)c->vstride : c->stride * sizeof(float));
    size_t ib = raw ? (size_t)c->nidx * (c->idx16 ? 2 : 4) : 0;
    uint64_t k = fnv(&c->nverts, 4, 1469598103934665603ull);
    k = fnv(&c->nidx, 4, k);
    k = fnv(&c->stride, 4, k);
    k = fnv(&c->vstride, 4, k);
    k = fnv(c->voff, sizeof c->voff, k);
    // direct vertex data has no array base: its first bytes tell the objects apart
    if (c->ikey) k = fnv(&c->ikey, 4, k);
    else k = fnv(src + xb, vb < 64 ? vb : 64, k);
    gi_drawinfo di = {k, raw, raw && c->voff[12] < 0 ? (int)c->cmtx[0] : -1, raw ? &cur_x : 0};
    gi_record(C_DRAW, c, sizeof *c, src, xb + vb + ib, &di);
}

static void ip_rec(const qhdr *hd, const void *p)
{
    switch (hd->type) {
    case C_TEX: {
        // the upload itself is not kept: the replay takes the name it made, which stays alive
        struct { cmd_tex t; GLuint name; } r = {*(const cmd_tex *)p, names[((const cmd_tex *)p)->h]};
        gi_record(C_TEX, &r, sizeof r, 0, 0, 0);
        break;
    }
    case C_TEXFREE: case C_COPY: case C_COMPOSE: case C_CLEAR: case C_XFB:
        gi_record(hd->type, p, hd->size - sizeof *hd, 0, 0, 0);
        break;
    default: break;
    }
}

// The frame in replay at blend t into the window or the window stand-in, or into the dump path.
static void ip_replay(float t, const char *path, int forced)
{
    static gl_xubo sx, bx;
    static uint8_t sg[sizeof gst];
    uint64_t t0 = rt_host_ns(), cpu = 0;
    flush_draws();
    gq_stop();
    int gq_was = gq_ok, q = ipq_begin();
    gq_ok = 0;
    memcpy(sg, &gst, sizeof gst);
    memcpy(&sx, &cur_x, sizeof sx);
    memcpy(ip_sv_names, names, sizeof names);
    memcpy(ip_sv_tw, tw, sizeof tw);
    memcpy(ip_sv_th, th, sizeof th);
    memcpy(ip_sv_tgt, is_tgt, sizeof is_tgt);
    memcpy(names, ip_snap[0], sizeof names);
    ip_swap_efb();
    plain_state();
    if (!efb_fbo) glGenFramebuffers(1, &efb_fbo);
    if (efb_s != gl_rs || !efb_col) make_efb();
    else if (r_ms != ia_ms) make_ms();
    restore_draw_state();
    nip_tmp = 0;
    int n = gi_count();
    for (int i = 0; i < n; i++) {
        const void *hp, *dp;
        size_t hl, dl;
        int di;
        uint32_t type = gi_entry(i, &hp, &hl, &dp, &dl, &di);
        if (type != C_DRAW) flush_draws();
        switch (type) {
        case C_DRAW: {
            cmd_draw hc;
            const uint8_t *src = dp;
            if (!src) break;
            memcpy(&hc, hp, sizeof hc);
            if (!hc.stride) {
                if (hc.xnew) src += sizeof(gl_xubo);
                const void *x = di >= 0 ? gi_draw_x(di, &cur_x, t, &bx) : &cur_x;
                if (x != &cur_x && memcmp(&cur_x, x, sizeof cur_x)) { memcpy(&cur_x, x, sizeof cur_x); xoff_batch = -1; }
            }
            hc.xnew = 0;
            hc.big = (float *)(uintptr_t)src;
            r_draw(&hc);
            break;
        }
        case C_TEX: {
            const cmd_tex *ct = hp;
            int h = ct->h;
            if (ct->target) { names[h] = 0; is_tgt[h] = 0; r_tex(ct); ip_tmp_add(names[h], tw[h], th[h]); }
            else memcpy(&names[h], (const uint8_t *)hp + sizeof *ct, sizeof(GLuint));
            break;
        }
        case C_TEXFREE: names[*(const int32_t *)hp] = 0; break;
        case C_COPY: r_copy(hp); break;
        case C_COMPOSE: {
            int h = ((const cmd_compose *)hp)->h;
            names[h] = 0;
            is_tgt[h] = 0;
            r_compose(hp);
            ip_tmp_add(names[h], tw[h], th[h]);
            break;
        }
        case C_CLEAR: r_clear(hp); break;
        case C_XFB: {
            static cmd_xfb xc;
            if (q >= 0) { glEndQuery(GL_TIME_ELAPSED); q = -1; }
            gq_ok = gq_was;
            cpu = rt_host_ns() - t0;
            memcpy(&xc, hp, sizeof xc);
            xc.show = 1;
            snprintf(xc.path, sizeof xc.path, "%s", path ? path : "");
            r_xfb(&xc);
            break;
        }
        default: break;
        }
    }
    flush_draws();
    if (q >= 0) glEndQuery(GL_TIME_ELAPSED);
    gq_ok = gq_was;
    memcpy(names, ip_sv_names, sizeof names);
    memcpy(tw, ip_sv_tw, sizeof tw);
    memcpy(th, ip_sv_th, sizeof th);
    memcpy(is_tgt, ip_sv_tgt, sizeof is_tgt);
    for (int i = 0; i < nip_tmp; i++) pool_put(ip_tmp[i].t, ip_tmp[i].w, ip_tmp[i].h);
    for (int i = 0; i < 8; i++) st_tex[i] = (GLuint)-1;
    ip_swap_efb();
    memcpy(&cur_x, &sx, sizeof sx);
    xoff_batch = -1;
    memcpy(&gst, sg, sizeof gst);
    plain_state();
    restore_draw_state();
    if (path) return;
    ip_cost = ip_cost * 0.8 + (double)(rt_host_ns() - t0) * 0.2;
    gi_presented(rt_host_ns(), cpu ? cpu : rt_host_ns() - t0, forced);
    if (!forced) ip_shown++;
}

static int ip_window(void)
{
#ifdef _WIN32
    if (win) return 1;
#endif
    return emu_w > 0;
}

// A real XFB copy ends the frame in record. Turning on or off happens here, at a frame edge.
static void ip_frame(void)
{
    if (ip_dump_env < 0) ip_dump_env = getenv("GBWII_INTERP_DUMP") != 0;
    int paced = ip_window(), want = gi_wanted() && (paced || ip_dump_env);
    if (!want) {
        if (ip_on) { ip_on = ip_paced = 0; gi_reset(); ip_drain(1); }
        return;
    }
    ip_paced = paced;
    if (!ip_on) {
        ip_on = 1;
        ip_rescaled = 0;
        gi_reset();
        memcpy(ip_snap[1], names, sizeof names);
        printf("gl: frame interpolation on\n");
        return;
    }
    gi_frame_end(rt_host_ns(), !ip_rescaled);
    ip_rescaled = 0;
    GLuint *s = ip_snap[0];
    ip_snap[0] = ip_snap[1];
    ip_snap[1] = s;
    memcpy(ip_snap[1], names, sizeof names);
    ip_drain(0);
}

// After the real XFB: test dumps, and one replay per guest frame when the pacing clock gave none.
static void ip_after_xfb(const cmd_xfb *c)
{
    if (!ip_on || !gi_ready()) return;
    const char *dir = gi_dump_frame(c->frame) ? gfx_frame_dir() : 0;
    for (int k = 0; dir && k <= 2; k++) {
        char p[1100];
        snprintf(p, sizeof p, "%s/interp_%05llu_t%03d.png", dir, (unsigned long long)c->frame, 50 * k);
        ip_replay(0.5f * (float)k, p, 0);
    }
    int need = ip_held && !ip_shown;
    ip_shown = 0;
    // a probe replays at t = 1, which gives the real frame's picture
    if (need) ip_replay(ip_over ? 1.0f : gi_phase(rt_host_ns()), 0, 1);
    int over = ip_cost * (ip_over ? 3 : 2) > gi_frame_ns();     // resumes only below a third, so it does not flap
    if (over != ip_over) printf("gl: frame interpolation %s (%.1f ms per replay)\n", over ? "paused" : "resumed", ip_cost / 1e6);
    ip_over = over;
}

// Pacing clock: a replay when one is due and the render thread is not behind the guest.
// Between commands only when no guest waits on a fence and a replay costs under half a display frame.
static void ip_tick(int idle)
{
    uint64_t w;
    if (!idle && (fence_sent != fence_done || ip_cost * 2 > (double)gi_period())) return;
    if (ip_paced && !ip_over && frames_sent <= frames_done + 1 && gi_due(rt_host_ns(), &w)) ip_replay(gi_phase(rt_host_ns()), 0, 0);
}

static int start_status;
static pthread_cond_t start_cv = PTHREAD_COND_INITIALIZER;

static void *render_main(void *arg)
{
    (void)arg;
    int ok = ctx_init() == 0 && gl_setup() == 0;
    pthread_mutex_lock(&qmx);
    start_status = ok ? 1 : -1;
    pthread_cond_broadcast(&start_cv);
    pthread_mutex_unlock(&qmx);
    if (!ok) return 0;
    gl_debug = getenv("GBWII_GL_DEBUG") != 0;
    // test switch: a slow GPU, so the guest waits on the render thread
    gl_stall_ms = getenv("GBWII_GL_STALL_MS") ? atoi(getenv("GBWII_GL_STALL_MS")) : 0;
    const char *ew = getenv("GBWII_GL_DUMP_WIN");
    if (ew && sscanf(ew, "%dx%d", &emu_w, &emu_h) != 2) emu_w = emu_h = 0;
    dump_raw_too = getenv("GBWII_GL_DUMP_RAW") != 0;
    restore_draw_state();
    for (;;) {
        pthread_mutex_lock(&qmx);
        if (qtail == qhead && npd) {
            pthread_mutex_unlock(&qmx);
            uint64_t t0 = rt_host_ns();
            flush_draws();
            gfx_gl_ns += rt_host_ns() - t0;
            continue;
        }
        if (qtail == qhead) {
            // an open query would also count the idle time; the flush sends its end now, not after the idle wait
            pthread_mutex_unlock(&qmx);
            gq_stop();
            glFlush();
            pthread_mutex_lock(&qmx);
        }
        while (qtail == qhead) {
            // interpolation: wake for the next replay
            uint64_t w = 0;
            if (ip_paced && gi_due(rt_host_ns(), &w)) {
                pthread_mutex_unlock(&qmx);
                ip_tick(1);
                pthread_mutex_lock(&qmx);
                continue;
            }
            if (!w) { pthread_cond_wait(&qdata, &qmx); continue; }
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            uint64_t ns = (uint64_t)ts.tv_nsec + w;
            ts.tv_sec += (time_t)(ns / 1000000000u);
            ts.tv_nsec = (long)(ns % 1000000000u);
            pthread_cond_timedwait(&qdata, &qmx, &ts);
        }
        pthread_mutex_unlock(&qmx);
        if (ip_paced) ip_tick(0);
        uint64_t t0 = rt_host_ns();
        const qhdr *hd = (const qhdr *)(qbuf + qtail % QSIZE);
        const void *p = hd + 1;
        uint64_t fence = 0;
        int frame = 0, ph = -1;
        if (hd->type != C_DRAW && hd->type != C_WRAP) flush_draws();
        uint64_t t1 = rt_host_ns();
        switch (hd->type) {
        case C_DRAW:
            r_draw(p);
            if (ip_on) ip_rec_draw(p);
            free(((const cmd_draw *)p)->big);
            ph = 0;
            break;
        case C_TEX: gq_phase(GQ_TEX); r_tex(p); ph = 2; break;
        case C_TEXFREE: r_texfree(*(const int32_t *)p); ph = 2; break;
        case C_COPY: gq_phase(GQ_EFB); r_copy(p); ph = 3; break;
        case C_COMPOSE: gq_phase(GQ_EFB); r_compose(p); ph = 3; break;
        case C_READ: gq_phase(GQ_READ); r_read(p); ph = 4; break;
        case C_CLEAR: gq_phase(GQ_EFB); r_clear(p); ph = 3; break;
        case C_XFB:
            if (ip_on) ip_rec(hd, p);
            ip_frame();
            ip_hold = ip_held = ip_paced && gi_ready() && (!ip_over || ++ip_probe % 60 == 0);
            gq_phase(GQ_PRESENT);
            uint64_t tx = rt_host_ns();
            r_xfb(p);
            ip_hold = 0;
            hitch_cpu(rt_host_ns() - tx);
            gq_frame();
            pool_trim();
            stats_frame();
            var_spent = 0;
            if (gl_stall_ms > 0) host_sleep_ms(gl_stall_ms);
            frame = 1;
            ph = 5;
            break;
        case C_FENCE: fence = *(const uint64_t *)p; break;
        case C_RESCALE: r_rescale(*(const int32_t *)p); ip_rescaled = 1; break;
        default: break;
        }
        if (ip_on && hd->type != C_DRAW && hd->type != C_XFB) ip_rec(hd, p);
        uint64_t t2 = rt_host_ns();
        if (ph >= 0) gfx_gl_phase_ns[ph] += t2 - t1;
        if (hd->type != C_WRAP) gfx_gl_ns += t2 - t0;
        if (hd->type == C_XFB) ip_after_xfb(p);
        if (gl_debug) {
            GLenum e = glGetError();
            if (e != GL_NO_ERROR) fprintf(stderr, "gl: error %04x after command %u\n", e, hd->type);
        }
        pthread_mutex_lock(&qmx);
        qtail += hd->size;
        if (fence) fence_done = fence;
        if (frame) frames_done++;
        pthread_cond_signal(&qspace);
        if (fence || frame) pthread_cond_broadcast(&qdone);
        pthread_mutex_unlock(&qmx);
    }
    return 0;
}

int gfx_gl_start(void *hwnd)
{
#ifdef _WIN32
    win = (HWND)hwnd;
#else
    (void)hwnd;
#endif
    if (gfx_scale < 1) gfx_scale = 1;
    if (gfx_scale > 8) gfx_scale = 8;
    want_scale(&gl_rs, &gl_ms_req);
    qbuf = malloc(QSIZE);
    if (!qbuf) return -1;
    pthread_t t;
    if (pthread_create(&t, 0, render_main, 0)) return -1;
    pthread_mutex_lock(&qmx);
    while (!start_status) pthread_cond_wait(&start_cv, &qmx);
    pthread_mutex_unlock(&qmx);
    if (start_status < 0) return -1;
    gl_up = 1;
    printf("gl: render thread up, internal resolution %dx%d\n", EFB_W * gl_rs, EFB_H * gl_rs);
    return 0;
}
