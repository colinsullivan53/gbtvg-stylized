// hle_talkguard.c: drops a Wwise end-of-talk callback whose character was already deleted
// SPDX-License-Identifier: GPL-3.0-or-later
#include "rt.h"

#define DOL_TEXT_LO 0x80006760u
#define DOL_DATA_LO 0x8043e960u   // end of text, start of the data sections
#define DOL_BSS_LO 0x8050db40u
#define CHARACTER_CLASS 0x806a7db4u

void fn_8016147c(ppc_ctx *ctx, uint8_t *mem);
void fn_801c919c(ppc_ctx *ctx, uint8_t *mem);

// 0x800614D0(type, info): type 1 = end of event, info+0 = cookie (the character), info+8 = playing id.
// A level change can free the character before Wwise ends its line, so check the vtable first.
HLE(800614d0)
{
    HLE_ENTER(800614d0);
    if (ctx->r[3] != 1) return;
    uint32_t info = ctx->r[4], obj = rd32(info);
    uint32_t vt = obj ? rd32(obj) : 0, f = (vt >= DOL_DATA_LO && vt < DOL_BSS_LO) ? rd32(vt + 8) : 0;
    if (obj && (f < DOL_TEXT_LO || f >= DOL_DATA_LO)) {
        printf("talkguard: end-of-talk for freed object %08x (vtable %08x) dropped\n", obj, vt);
        return;
    }
    ctx->r[3] = obj;
    ctx->r[4] = rd32(CHARACTER_CLASS);
    fn_8016147c(ctx, mem);
    if (!ctx->r[3]) return;
    ctx->r[4] = rd32(info + 8);
    fn_801c919c(ctx, mem);
}
