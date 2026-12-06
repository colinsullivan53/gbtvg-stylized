// mem.c: guest memory, DOL loader and the low-memory globals the SDK reads at boot
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include "rt.h"

// One 512 MB reservation covers the lifter mask: MEM1 at phys 0, MEM2 at phys 0x10000000.
uint8_t *gmem;

static uint8_t *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(*n);
    if (fread(b, 1, *n, f) != *n) { perror(path); exit(1); }
    fclose(f);
    return b;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

uint32_t mem_load_dol(const char *path)
{
#ifdef _WIN32
    // Committed pages read as zero and take host memory only when touched, as with mmap.
    gmem = VirtualAlloc(NULL, PPC_MEM_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!gmem) { fprintf(stderr, "VirtualAlloc of guest memory failed\n"); exit(1); }
#else
    gmem = mmap(NULL, PPC_MEM_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (gmem == MAP_FAILED) { perror("mmap"); exit(1); }
#endif
    size_t n;
    uint8_t *d = slurp(path, &n);
    // The bss range spans the small-data sections, so zero it before the copy.
    uint32_t bss = be32(d + 0xD8), bsz = be32(d + 0xDC), entry = be32(d + 0xE0);
    memset(gptr(bss), 0, bsz);
    for (int i = 0; i < 18; i++) {
        uint32_t off = be32(d + 4 * i), addr = be32(d + 0x48 + 4 * i), size = be32(d + 0x90 + 4 * i);
        if (!size) continue;
        memcpy(gptr(addr), d + off, size);
        printf("dol: %s%d %08x size %06x\n", i < 7 ? "text" : "data", i < 7 ? i : i - 7, addr, size);
    }
    printf("dol: bss %08x size %06x entry %08x\n", bss, bsz, entry);
    free(d);
    return entry;
}

void mem_setup_lowmem(const char *sysdir)
{
    char p[1024];
    size_t n;
    snprintf(p, sizeof p, "%s/boot.bin", sysdir);
    uint8_t *boot = slurp(p, &n);
    memcpy(gptr(0x80000000), boot, 0x20);   // disc ID RGQE70, Wii magic at 0x18
    free(boot);
    wr32(0x80000020, 0x0D15EA5E);           // boot magic
    wr32(0x80000024, 1);
    wr32(0x80000028, 0x01800000);           // physical MEM1 size
    wr32(0x8000002C, 0x00000023);           // console type: retail Wii
    wr32(0x80000030, 0);                    // arena lo: OSInit picks the end of the stack
    wr32(0x80000034, 0x81700000);
    wr32(0x800000CC, 0);                    // video mode NTSC
    wr32(0x800000F0, 0x01800000);
    wr32(0x800000F4, 0);                    // no debugger info block
    wr32(0x800000F8, 243000000);            // bus clock
    wr32(0x800000FC, 729000000);            // CPU clock
    wr32(0x800030D8, 0);
    wr32(0x80003100, 0x01800000);
    wr32(0x80003104, 0x01800000);
    wr32(0x80003108, 0x81800000);
    wr32(0x8000310C, 0);
    wr32(0x80003110, 0x81700000);           // MEM1 arena hi, below the FST copy
    wr32(0x80003118, 0x04000000);
    wr32(0x8000311C, 0x04000000);
    wr32(0x80003120, 0x93400000);
    wr32(0x80003124, 0x90000800);           // MEM2 arena lo and hi as IOS leaves them
    wr32(0x80003128, 0x933E0000);
    wr32(0x80003130, 0x933E0000);
    wr32(0x80003134, 0x93400000);
    wr32(0x80003138, 0x00000011);
    wr32(0x80003140, 0x00241520);           // IOS36; OSInit compares it to 0x3188
    wr32(0x80003188, 0x00241520);
    memcpy(gptr(0x80003180), "RGQE", 4);
    wr8(0x80003184, 0x80);                  // application type: disc
    snprintf(p, sizeof p, "%s/fst.bin", sysdir);
    uint8_t *fst = slurp(p, &n);
    uint32_t fa = (0x81800000u - (uint32_t)n) & ~0x1Fu;
    memcpy(gptr(fa), fst, n);
    free(fst);
    wr32(0x80000038, fa);
    wr32(0x8000003C, (uint32_t)n);
    printf("lowmem: FST at %08x size %zu\n", fa, n);
}
