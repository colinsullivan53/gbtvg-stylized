// discid_test.c: Linux check of disc_probe on image files given as arguments
// SPDX-License-Identifier: GPL-3.0-or-later
#define _FILE_OFFSET_BITS 64
#include "discid.h"
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

static int rd(void *ctx, uint64_t off, void *buf, size_t len)
{
    return pread(*(int *)ctx, buf, len, (off_t)off) != (ssize_t)len;
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_RDONLY);
        char id[7] = "";
        int rev = -1;
        const char *err = fd < 0 ? "open failed" : disc_probe(rd, &fd, id, &rev);
        printf("%s: %s id=%s rev=%d\n", argv[i], err ? err : "ok", id, rev);
        if (fd >= 0)
            close(fd);
    }
    return 0;
}
