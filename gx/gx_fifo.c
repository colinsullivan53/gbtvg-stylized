// gx_fifo.c: GX command stream parser for the gather pipe and for display lists.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"

static void indexed_xf(gx_ctx *c, uint8_t cmd, uint32_t v)
{
    int arr = (cmd >> 3) + 8;
    uint32_t index = v >> 16, n = gx_bits(v, 12, 4) + 1, addr = v & 0xFFF;
    uint32_t src = c->st.cp[GX_CP_ARRAY_BASE + arr] + index * c->st.cp[GX_CP_ARRAY_STRIDE + arr];
    const uint8_t *p = gx_mem(c, src, n * 4);
    if (!p)
        return;
    for (uint32_t i = 0; i < n; i++)
        gx_xf_write(c, (uint16_t)(addr + i), gx_be32(p + 4 * i));
}

static void call_dl(gx_ctx *c, uint32_t addr, uint32_t size);

// Size of the command at p, or 0 when fewer than that many bytes are present.
static size_t cmd_size(gx_ctx *c, const uint8_t *p, size_t n)
{
    uint8_t cmd = p[0];
    switch (cmd) {
    case 0x00: case 0x48: case 0x44:
        return 1;
    case 0x08:
        return n >= 6 ? 6 : 0;
    case 0x10:
        return n >= 5 && n >= 5 + 4 * ((size_t)gx_be16(p + 1) + 1) ? 5 + 4 * ((size_t)gx_be16(p + 1) + 1) : 0;
    case 0x20: case 0x28: case 0x30: case 0x38: case 0x61:
        return n >= 5 ? 5 : 0;
    case 0x40:
        return n >= 9 ? 9 : 0;
    default:
        if (cmd & 0x80) {
            if (n < 3)
                return 0;
            size_t need = 3 + (size_t)gx_be16(p + 1) * gx_vtx_size(&c->st, cmd & 7);
            return n >= need ? need : 0;
        }
        return 1;
    }
}

// Bytes that the command at p needs in total, when n is too few for cmd_size; n + 1 if its header is cut.
static size_t cmd_need(gx_ctx *c, const uint8_t *p, size_t n)
{
    uint8_t cmd = p[0];
    if (cmd == 0x10 && n >= 5)
        return 5 + 4 * ((size_t)gx_be16(p + 1) + 1);
    if ((cmd & 0x80) && n >= 3)
        return 3 + (size_t)gx_be16(p + 1) * gx_vtx_size(&c->st, cmd & 7);
    return n + 1;
}

// Executes one complete command of length sz.
static void exec(gx_ctx *c, const uint8_t *p, size_t sz)
{
    uint8_t cmd = p[0];
    c->stats.cmds++;
    switch (cmd) {
    case 0x00: case 0x44:
        break;
    case 0x48:
        break;  // vertex cache invalidate: nothing is cached here
    case 0x08:
        gx_cp_write(c, p[1], gx_be32(p + 2));
        break;
    case 0x10: {
        uint32_t addr = gx_be16(p + 3), n = (uint32_t)(sz - 5) / 4;
        for (uint32_t i = 0; i < n; i++)
            gx_xf_write(c, (uint16_t)(addr + i), gx_be32(p + 5 + 4 * i));
        break;
    }
    case 0x20: case 0x28: case 0x30: case 0x38:
        indexed_xf(c, cmd, gx_be32(p + 1));
        break;
    case 0x40:
        call_dl(c, gx_be32(p + 1), gx_be32(p + 5));
        break;
    case 0x61:
        gx_bp_write(c, gx_be32(p + 1));
        break;
    default:
        if (cmd & 0x80)
            gx_draw_cmd(c, cmd, p + 3, gx_be16(p + 1));
        else {
            c->stats.unknown++;
            gx_error(c, "unknown GX opcode", cmd);
        }
    }
}

static void call_dl(gx_ctx *c, uint32_t addr, uint32_t size)
{
    c->stats.dl_calls++;
    if (c->dl_depth >= GX_DL_DEPTH_MAX) {
        gx_error(c, "display list nesting too deep", addr);
        return;
    }
    const uint8_t *p = size ? gx_mem(c, addr, size) : NULL;
    if (!p)
        return;
    c->dl_depth++;
    size_t o = 0;
    while (o < size) {
        size_t sz = cmd_size(c, p + o, size - o);
        if (!sz) {
            gx_error(c, "display list ends inside a command", addr + (uint32_t)o);
            break;
        }
        exec(c, p + o, sz);
        o += sz;
    }
    c->dl_depth--;
}

void gx_run_display_list(gx_ctx *c, uint32_t addr, uint32_t size) { call_dl(c, addr, size); }

static int bp_stop(gx_ctx *c)
{
    if (c->bp_hit)
        return 1;
    if (!c->bp_armed || c->rd_pos < c->bp_pos)
        return 0;
    c->bp_hit = 1;
    if (c->ev.breakpoint)
        c->ev.breakpoint(c->ev.user);
    return 1;
}

static void append(gx_ctx *c, const uint8_t *p, size_t n, int front)
{
    if (c->len + n > c->cap) {
        size_t cap = c->cap ? c->cap : 4096;
        while (cap < c->len + n)
            cap *= 2;
        uint8_t *b = realloc(c->buf, cap);
        if (!b) {
            gx_error(c, "out of memory for FIFO bytes", (uint32_t)n);
            return;
        }
        c->buf = b;
        c->cap = cap;
    }
    if (front) {
        memmove(c->buf + n, c->buf, c->len);
        memcpy(c->buf, p, n);
    } else if (n == 4)
        memcpy(c->buf + c->len, p, 4);   // the common gather pipe write, without a libc call
    else
        memcpy(c->buf + c->len, p, n);
    c->len += n;
}

// Parses buffered bytes one command at a time; callbacks may append more meanwhile.
static void drain(gx_ctx *c)
{
    size_t o = 0;
    c->in_parse = 1;
    while (o < c->len && !bp_stop(c)) {
        size_t sz = cmd_size(c, c->buf + o, c->len - o);
        if (!sz) {
            c->need = cmd_need(c, c->buf + o, c->len - o);
            break;
        }
        // Copy out: a callback can grow and move buf while the command runs.
        uint8_t small[64];
        const uint8_t *p = c->buf + o;
        uint8_t *heap = NULL;
        if (sz <= sizeof small)
            p = memcpy(small, p, sz);
        else if ((heap = malloc(sz)))
            p = memcpy(heap, p, sz);
        o += sz;
        c->rd_pos += sz;
        exec(c, p, sz);
        free(heap);
    }
    if (o)
        memmove(c->buf, c->buf + o, c->len - o);
    c->len -= o;
    c->in_parse = 0;
}

// The gather pipe sends a large draw a few bytes at a time: parse again only when it can be complete.
static int wait_more(const gx_ctx *c, size_t n)
{
    return c->len && !c->in_parse && !c->bp_armed && !c->bp_hit && c->len + n < c->need;
}

void gx_fifo_write(gx_ctx *c, const void *data, size_t n)
{
    const uint8_t *p = data;
    c->wr_pos += n;
    if (wait_more(c, n)) {
        append(c, p, n, 0);
        return;
    }
    if (c->len || c->in_parse || c->bp_hit) {
        append(c, p, n, 0);
        if (!c->in_parse)
            drain(c);
        return;
    }
    size_t o = 0;
    c->in_parse = 1;
    while (o < n && !bp_stop(c)) {
        size_t sz = cmd_size(c, p + o, n - o);
        if (!sz)
            break;
        c->rd_pos += sz;
        exec(c, p + o, sz);
        o += sz;
    }
    c->in_parse = 0;
    if (o < n && !c->bp_hit)
        c->need = cmd_need(c, p + o, n - o);
    if (o < n)
        append(c, p + o, n - o, 1);
    if (c->len > n - o)
        drain(c);   // a callback wrote while the direct path ran
}

size_t gx_fifo_pending(const gx_ctx *c) { return c->len; }
uint64_t gx_fifo_read_pos(const gx_ctx *c) { return c->rd_pos; }
uint64_t gx_fifo_write_pos(const gx_ctx *c) { return c->wr_pos; }

void gx_fifo_set_breakpoint(gx_ctx *c, uint64_t stream_pos)
{
    c->bp_pos = stream_pos;
    c->bp_armed = 1;
    c->bp_hit = 0;
}

void gx_fifo_clear_breakpoint(gx_ctx *c)
{
    c->bp_armed = 0;
    c->bp_hit = 0;
    if (c->len && !c->in_parse)
        drain(c);
}
