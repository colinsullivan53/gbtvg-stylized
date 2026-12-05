// gx_state.h: GX hardware state shadow (CP, XF, BP, TMEM) and the public renderer-core API.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GX_STATE_H
#define GX_STATE_H

#include <stddef.h>
#include <stdint.h>

// Attribute ids in vertex stream order.
enum {
    GX_A_PNMTXIDX = 0, GX_A_TEX0MTXIDX = 1, /* .. TEX7MTXIDX = 8 */
    GX_A_POS = 9, GX_A_NRM = 10, GX_A_CLR0 = 11, GX_A_CLR1 = 12,
    GX_A_TEX0 = 13, /* .. TEX7 = 20 */
    GX_A_COUNT = 21
};

enum { GX_NONE = 0, GX_DIRECT = 1, GX_INDEX8 = 2, GX_INDEX16 = 3 };
enum { GX_U8 = 0, GX_S8 = 1, GX_U16 = 2, GX_S16 = 3, GX_F32 = 4 };
enum { GX_RGB565 = 0, GX_RGB8 = 1, GX_RGBX8 = 2, GX_RGBA4 = 3, GX_RGBA6 = 4, GX_RGBA8 = 5 };

// Draw opcodes, high 5 bits of the command byte.
enum {
    GX_QUADS = 0x80, GX_QUADS2 = 0x88, GX_TRIANGLES = 0x90, GX_TRISTRIP = 0x98,
    GX_TRIFAN = 0xA0, GX_LINES = 0xA8, GX_LINESTRIP = 0xB0, GX_POINTS = 0xB8
};

// CP register addresses.
enum {
    GX_CP_MATIDX_A = 0x30, GX_CP_MATIDX_B = 0x40, GX_CP_VCD_LO = 0x50, GX_CP_VCD_HI = 0x60,
    GX_CP_VAT_A = 0x70, GX_CP_VAT_B = 0x80, GX_CP_VAT_C = 0x90,
    GX_CP_ARRAY_BASE = 0xA0, GX_CP_ARRAY_STRIDE = 0xB0
};

// XF register addresses (0x1000 and up); memory below 0x1000 holds matrices and lights.
enum {
    GX_XF_POSMTX = 0x000, GX_XF_NRMMTX = 0x400, GX_XF_POSTMTX = 0x500, GX_XF_LIGHTS = 0x600,
    GX_XF_REG = 0x1000, GX_XF_NUMCOLORS = 0x1009, GX_XF_AMBIENT0 = 0x100A, GX_XF_MATERIAL0 = 0x100C,
    GX_XF_COLOR0CNTRL = 0x100E, GX_XF_ALPHA0CNTRL = 0x1010, GX_XF_DUALTEX = 0x1012,
    GX_XF_MATIDX_A = 0x1018, GX_XF_MATIDX_B = 0x1019, GX_XF_VIEWPORT = 0x101A,
    GX_XF_PROJECTION = 0x1020, GX_XF_NUMTEXGENS = 0x103F, GX_XF_TEXMTXINFO = 0x1040,
    GX_XF_POSTMTXINFO = 0x1050
};

// BP register addresses used by the core.
enum {
    GX_BP_GENMODE = 0x00, GX_BP_IND_CMD = 0x10, GX_BP_SCISSOR_TL = 0x20, GX_BP_SCISSOR_BR = 0x21,
    GX_BP_TREF = 0x28, GX_BP_ZMODE = 0x40, GX_BP_BLENDMODE = 0x41, GX_BP_CONSTALPHA = 0x42,
    GX_BP_PE_CONTROL = 0x43, GX_BP_PE_DONE = 0x45, GX_BP_PE_TOKEN = 0x47, GX_BP_PE_TOKEN_INT = 0x48,
    GX_BP_EFB_TL = 0x49, GX_BP_EFB_WH = 0x4A, GX_BP_XFB_ADDR = 0x4B, GX_BP_COPY_EXEC = 0x52,
    GX_BP_SCISSOR_OFS = 0x59, GX_BP_TLUT_SRC = 0x64, GX_BP_TLUT_DST = 0x65,
    GX_BP_TX_MODE0 = 0x80, GX_BP_TX_MODE1 = 0x84, GX_BP_TX_IMAGE0 = 0x88, GX_BP_TX_IMAGE1 = 0x8C,
    GX_BP_TX_IMAGE2 = 0x90, GX_BP_TX_IMAGE3 = 0x94, GX_BP_TX_TLUT = 0x98,
    GX_BP_TEV_COLOR_ENV = 0xC0, GX_BP_TEV_ALPHA_ENV = 0xC1, GX_BP_TEV_REG = 0xE0,
    GX_BP_FOG_PARAM0 = 0xEE, GX_BP_FOG_PARAM3 = 0xF1, GX_BP_FOG_COLOR = 0xF2,
    GX_BP_ALPHACOMPARE = 0xF3, GX_BP_TEV_KSEL = 0xF6, GX_BP_MASK = 0xFE
};

#define GX_TMEM_SIZE (1u << 20)

typedef struct gx_state {
    uint32_t cp[256];
    uint32_t xf_mem[0x1000];
    uint32_t xf_reg[0x100];
    uint32_t bp[256];
    uint32_t bp_mask;
    // TEV konst colours share BP 0xE0..0xE7 with the TEV registers; bit 23 picks which.
    int16_t tev_reg[4][4];
    int16_t tev_konst[4][4];
    uint8_t tmem[GX_TMEM_SIZE];
} gx_state;

typedef struct gx_vertex {
    float pos[3], nrm[3], bin[3], tan[3];
    float uv[8][2];
    uint8_t clr[2][4];
    uint8_t pnmtx, texmtx[8];
    uint8_t flags;          // GX_VF_*
} gx_vertex;

enum { GX_VF_SKIP = 1 };    // position index was 0xFF / 0xFFFF

enum { GX_KIND_POINT = 1, GX_KIND_LINE = 2, GX_KIND_TRI = 3 };

typedef struct gx_draw {
    uint8_t prim, vat, kind;
    uint32_t attrs;         // bit n = attribute n present
    uint32_t nverts;
    const gx_vertex *v;
    uint32_t nidx;          // kind * primitive count
    const uint32_t *idx;
} gx_draw;

typedef const uint8_t *(*gx_mem_reader)(void *user, uint32_t addr, uint32_t size);

typedef struct gx_events {
    void *user;
    void (*draw)(void *user, const gx_state *st, const gx_draw *d);
    void (*token)(void *user, uint16_t token, int interrupt);
    void (*draw_done)(void *user);
    void (*breakpoint)(void *user);
    void (*bp_write)(void *user, uint8_t reg, uint32_t val);
    void (*error)(void *user, const char *what, uint32_t val);
} gx_events;

typedef struct gx_stats {
    uint64_t cmds, draws, verts, prims, dl_calls, bp, cp, xf, unknown, mem_miss;
} gx_stats;

typedef struct gx_ctx gx_ctx;

// gx_state.c
gx_ctx *gx_create(void);
void gx_destroy(gx_ctx *c);
gx_state *gx_get_state(gx_ctx *c);
const gx_stats *gx_get_stats(gx_ctx *c);
void gx_set_mem_reader(gx_ctx *c, gx_mem_reader cb, void *user);
// Fast path before the reader: addr & mask below size reads base + (addr & mask). The reader gets the rest.
void gx_set_mem_flat(gx_ctx *c, const uint8_t *base, uint32_t mask, uint32_t size);
void gx_set_events(gx_ctx *c, const gx_events *ev);
void gx_cp_write(gx_ctx *c, uint8_t reg, uint32_t val);
void gx_xf_write(gx_ctx *c, uint16_t addr, uint32_t val);
void gx_bp_write(gx_ctx *c, uint32_t cmd);

// gx_fifo.c
void gx_fifo_write(gx_ctx *c, const void *data, size_t n);
size_t gx_fifo_pending(const gx_ctx *c);
uint64_t gx_fifo_read_pos(const gx_ctx *c);
uint64_t gx_fifo_write_pos(const gx_ctx *c);
void gx_fifo_set_breakpoint(gx_ctx *c, uint64_t stream_pos);
void gx_fifo_clear_breakpoint(gx_ctx *c);
void gx_run_display_list(gx_ctx *c, uint32_t addr, uint32_t size);

// gx_vtx.c
uint32_t gx_vtx_size(const gx_state *st, int vat);
int gx_vtx_load(gx_ctx *c, int vat, const uint8_t *src, uint32_t count, gx_vertex *out,
                uint32_t *attrs);
uint32_t gx_prim_indices(uint8_t prim, uint32_t n, uint32_t *out, uint8_t *kind);

// gx_tex.c
enum {
    GX_TF_I4 = 0, GX_TF_I8 = 1, GX_TF_IA4 = 2, GX_TF_IA8 = 3, GX_TF_RGB565 = 4,
    GX_TF_RGB5A3 = 5, GX_TF_RGBA8 = 6, GX_TF_C4 = 8, GX_TF_C8 = 9, GX_TF_C14X2 = 10,
    GX_TF_CMPR = 14
};
enum { GX_TL_IA8 = 0, GX_TL_RGB565 = 1, GX_TL_RGB5A3 = 2 };
enum { GX_TEXF_CMPR_THIRDS = 1 };   // 1/3 CMPR blend, for tools that do not match hardware

typedef struct gx_texinfo {
    uint32_t addr, width, height, format, tlut_tmem, tlut_format;
} gx_texinfo;

uint32_t gx_tex_size(uint32_t fmt, uint32_t w, uint32_t h);
int gx_tex_decode(uint8_t *dst, const uint8_t *src, uint32_t fmt, uint32_t w, uint32_t h,
                  const uint8_t *tlut, uint32_t tlut_fmt, unsigned flags);
void gx_tex_info(const gx_state *st, int unit, gx_texinfo *out);

// gx_tev.c
typedef struct gx_shader {
    char *text;
    size_t len;
    uint64_t hash;          // FNV-1a 64 of text
    int unsupported;        // count of state the generator does not model (indirect)
} gx_shader;

int gx_tev_gen(const gx_state *st, gx_shader *out);
void gx_shader_free(gx_shader *s);
uint64_t gx_fnv1a(uint64_t h, const void *p, size_t n);
#define GX_FNV_INIT 0xcbf29ce484222325ull

#endif
