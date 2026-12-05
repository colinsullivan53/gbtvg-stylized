// gx_state.c: GX register shadow writes (CP, XF, BP) and the context lifetime.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"

gx_ctx *gx_create(void)
{
    gx_ctx *c = calloc(1, sizeof *c);
    if (c)
        c->st.bp_mask = 0xFFFFFF;
    return c;
}

void gx_destroy(gx_ctx *c)
{
    if (!c)
        return;
    free(c->buf);
    free(c->vtx);
    free(c->idx);
    free(c);
}

gx_state *gx_get_state(gx_ctx *c) { return &c->st; }
const gx_stats *gx_get_stats(gx_ctx *c) { return &c->stats; }

void gx_set_mem_reader(gx_ctx *c, gx_mem_reader cb, void *user)
{
    c->mem = cb;
    c->mem_user = user;
}

void gx_set_events(gx_ctx *c, const gx_events *ev)
{
    if (ev)
        c->ev = *ev;
    else
        memset(&c->ev, 0, sizeof c->ev);
}

void gx_error(gx_ctx *c, const char *what, uint32_t val)
{
    if (c->ev.error)
        c->ev.error(c->ev.user, what, val);
}

void gx_set_mem_flat(gx_ctx *c, const uint8_t *base, uint32_t mask, uint32_t size)
{
    c->flat = base;
    c->flat_mask = mask;
    c->flat_size = size;
}

const uint8_t *gx_mem_slow(gx_ctx *c, uint32_t addr, uint32_t size)
{
    const uint8_t *p = c->mem ? c->mem(c->mem_user, addr, size) : NULL;
    if (!p) {
        c->stats.mem_miss++;
        gx_error(c, "guest memory read outside the mapped range", addr);
    }
    return p;
}

void gx_cp_write(gx_ctx *c, uint8_t reg, uint32_t val)
{
    c->stats.cp++;
    c->st.cp[reg] = val;
}

void gx_xf_write(gx_ctx *c, uint16_t addr, uint32_t val)
{
    c->stats.xf++;
    if (addr < 0x1000)
        c->st.xf_mem[addr] = val;
    else if (addr < 0x1100)
        c->st.xf_reg[addr - 0x1000] = val;
    else
        gx_error(c, "XF write outside 0x0000..0x10FF", addr);
}

static int16_t s11(uint32_t v) { return (int16_t)((int32_t)(v << 21) >> 21); }

static void tlut_load(gx_ctx *c, uint32_t dst)
{
    uint32_t src = (c->st.bp[GX_BP_TLUT_SRC] & 0xFFFFFF) << 5;
    uint32_t tm = (dst & 0x3FF) << 9, bytes = gx_bits(dst, 10, 11) * 32;
    if (tm + bytes > GX_TMEM_SIZE) {
        gx_error(c, "TLUT load past TMEM", dst);
        return;
    }
    const uint8_t *p = bytes ? gx_mem(c, src, bytes) : NULL;
    if (p)
        memcpy(c->st.tmem + tm, p, bytes);
}

void gx_bp_write(gx_ctx *c, uint32_t cmd)
{
    gx_state *st = &c->st;
    uint8_t reg = cmd >> 24;
    uint32_t val = cmd & 0xFFFFFF;
    c->stats.bp++;
    if (reg == GX_BP_MASK) {
        st->bp_mask = val;
        st->bp[reg] = val;
        return;
    }
    val = (st->bp[reg] & ~st->bp_mask) | (val & st->bp_mask);
    st->bp_mask = 0xFFFFFF;
    st->bp[reg] = val;

    if (reg >= GX_BP_TEV_REG && reg < GX_BP_TEV_REG + 8) {
        int i = (reg - GX_BP_TEV_REG) >> 1;
        int16_t (*r)[4] = (val >> 23) & 1 ? st->tev_konst : st->tev_reg;
        if (reg & 1) {
            r[i][2] = s11(val);
            r[i][1] = s11(val >> 12);
        } else {
            r[i][0] = s11(val);
            r[i][3] = s11(val >> 12);
        }
    }
    switch (reg) {
    case GX_BP_PE_DONE:
        if (c->ev.draw_done)
            c->ev.draw_done(c->ev.user);
        break;
    case GX_BP_PE_TOKEN:
    case GX_BP_PE_TOKEN_INT:
        if (c->ev.token)
            c->ev.token(c->ev.user, val & 0xFFFF, reg == GX_BP_PE_TOKEN_INT);
        break;
    case GX_BP_TLUT_DST:
        tlut_load(c, val);
        break;
    default:
        break;
    }
    if (c->ev.bp_write)
        c->ev.bp_write(c->ev.user, reg, val);
}
