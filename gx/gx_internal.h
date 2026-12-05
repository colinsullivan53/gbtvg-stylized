// gx_internal.h: the renderer-core context shared by the gx_*.c files.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GX_INTERNAL_H
#define GX_INTERNAL_H

#include "gx_state.h"

#define GX_DL_DEPTH_MAX 8

struct gx_ctx {
    gx_state st;
    gx_mem_reader mem;
    void *mem_user;
    const uint8_t *flat;    // optional: guest memory as one buffer (gx_set_mem_flat)
    uint32_t flat_mask, flat_size;
    gx_events ev;
    gx_stats stats;
    uint8_t *buf;           // FIFO bytes not yet parsed
    size_t len, cap;
    uint64_t rd_pos, wr_pos;
    uint64_t bp_pos;
    int bp_armed, bp_hit, in_parse, dl_depth;
    size_t need;            // the buffered command is incomplete below this many bytes
    gx_vertex *vtx;         // scratch for one draw
    uint32_t *idx;
    uint32_t vtx_cap, idx_cap;
};

static inline uint32_t gx_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline uint16_t gx_be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static inline uint32_t gx_bits(uint32_t v, int lo, int n) { return (v >> lo) & ((1u << n) - 1); }

void gx_error(gx_ctx *c, const char *what, uint32_t val);
const uint8_t *gx_mem_slow(gx_ctx *c, uint32_t addr, uint32_t size);

static inline const uint8_t *gx_mem(gx_ctx *c, uint32_t addr, uint32_t size)
{
    uint32_t a = addr & c->flat_mask;
    if (c->flat && (uint64_t)a + size <= c->flat_size)
        return c->flat + a;
    return gx_mem_slow(c, addr, size);
}
void gx_draw_cmd(gx_ctx *c, uint8_t cmd, const uint8_t *data, uint32_t count);

#endif
