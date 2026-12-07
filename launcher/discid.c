// discid.c: reads the game ID of a Wii disc image (ISO or WBFS)
// SPDX-License-Identifier: GPL-3.0-or-later
#include "discid.h"
#include <string.h>

#define WII_MAGIC 0x5D1C9EA3u
#define WII_SECTORS_PER_DISC (143432u * 2u)   // dual layer, as libwbfs counts it

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static const char *check_header(const uint8_t *h, char id[7], int *rev)
{
    if (be32(h + 0x18) != WII_MAGIC)
        return "This file is not a Wii disc image.";
    memcpy(id, h, 6);
    id[6] = 0;
    *rev = h[7];
    return NULL;
}

const char *disc_probe(disc_read_fn rd, void *ctx, char id[7], int *rev)
{
    uint8_t h[0x20];
    if (rd(ctx, 0, h, sizeof h))
        return "The file cannot be read.";
    if (memcmp(h, "WBFS", 4))
        return check_header(h, id, rev);

    // WBFS: sector 0 is the header and the disc table, then one disc info block per slot.
    unsigned hss = h[8], wss = h[9];
    if (hss < 9 || hss > 16 || wss < 15 || wss > 31)
        return "The WBFS header is not valid.";
    uint64_t hd_sec = 1ull << hss;
    uint64_t n_wbfs = ((uint64_t)WII_SECTORS_PER_DISC << 15) >> wss;
    uint64_t info_sz = (0x100 + n_wbfs * 2 + hd_sec - 1) & ~(hd_sec - 1);
    uint8_t table[512];
    size_t n = hd_sec - 12 < sizeof table ? (size_t)(hd_sec - 12) : sizeof table;
    if (rd(ctx, 12, table, n))
        return "The file cannot be read.";
    for (size_t i = 0; i < n; i++) {
        if (!table[i])
            continue;
        if (rd(ctx, hd_sec + i * info_sz, h, sizeof h))
            return "The file cannot be read.";
        return check_header(h, id, rev);
    }
    return "The WBFS file holds no disc.";
}
