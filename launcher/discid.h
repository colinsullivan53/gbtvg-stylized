// discid.h: reads the game ID of a Wii disc image (ISO or WBFS)
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DISCID_H
#define DISCID_H
#include <stddef.h>
#include <stdint.h>

// Reads len bytes at off into buf. Returns 0 on success.
typedef int (*disc_read_fn)(void *ctx, uint64_t off, void *buf, size_t len);

// Fills id (6 chars + NUL) and rev. Returns NULL, or a message when it is not a Wii disc image.
const char *disc_probe(disc_read_fn rd, void *ctx, char id[7], int *rev);

#endif
