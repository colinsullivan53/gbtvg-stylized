// hle_nand.c: NAND file API on a host folder saves/ next to the exe (profile saves, banner)
// SPDX-License-Identifier: GPL-3.0-or-later
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mk_dir(p) _mkdir(p)
#else
#define mk_dir(p) mkdir(p, 0755)
#endif
#include "rt.h"

#define R13 0x8076CDA0u
#define NAND_STATE (R13 - 0x4160)   // 2 = initialised, read by nandIsInitialized
#define NAND_HOME_GLOBAL 0x807566e0u
#define HOME "/title/00010000/52475145/data"

enum { NAND_OK = 0, NAND_ACCESS = -1, NAND_EXISTS = -6, NAND_INVALID = -8, NAND_MAXFD = -10,
       NAND_NOEXISTS = -12, NAND_FATAL = -128 };

static char root[1024], cwd[256] = HOME;
static FILE *fds[16];

static void log_nand(const char *what, const char *path, int r)
{
    if (rt_verbose || r < 0 || what[0] != 'R') printf("nand: %s %s -> %d\n", what, path, r);
}

static void guest_str(char *out, size_t n, uint32_t a)
{
    size_t i = 0;
    for (; i + 1 < n; i++) { char c = (char)rd8(a + (uint32_t)i); if (!c) break; out[i] = c; }
    out[i] = 0;
}

// Guest path to host path. /tmp stays unmapped: the stream cache there ran without NAND before.
static int host_path(uint32_t ga, char *out, size_t n, char *gp, size_t gn)
{
    char p[256];
    guest_str(p, sizeof p, ga);
    if (p[0] == '/') snprintf(gp, gn, "%s", p);
    else snprintf(gp, gn, "%s/%s", cwd, p);
    if (strstr(gp, "..") || !strncmp(gp, "/tmp", 4)) return -1;
    snprintf(out, n, "%s%s", root, gp);
    return 0;
}

static void mkdirs(const char *dir)
{
    char t[1300];
    snprintf(t, sizeof t, "%s", dir);
    for (char *s = t + 1; *s; s++)
        if (*s == '/') { *s = 0; mk_dir(t); *s = '/'; }
    mk_dir(t);
}

static FILE *fd_of(uint32_t info)
{
    uint32_t fd = rd32(info);
    return fd < 16 ? fds[fd] : 0;
}

// NANDInit: ISFS and ES are not modelled, so the state and home dir are set here
HLE(80378504)
{
    HLE_ENTER(80378504);
    if (!root[0]) {
        // a netplay client plays on a copy of the host's saves
        const char *e = getenv("GBWII_NAND_ROOT");
        if (e && *e) snprintf(root, sizeof root - 64, "%s", e);
        else {
            if (rt_exe_dir(root, sizeof root - 16)) snprintf(root, sizeof root, ".");
            strcat(root, "/saves");
        }
        char d[1300];
        snprintf(d, sizeof d, "%s%s", root, HOME);
        mkdirs(d);
        printf("nand: root %s\n", root);
    }
    memcpy(gptr(NAND_HOME_GLOBAL), HOME, sizeof HOME);
    wr32(NAND_STATE, 2);
    ctx->r[3] = NAND_OK;
}

// NANDGetHomeDir(buf)
HLE(80378ad8) { HLE_ENTER(80378ad8); memcpy(gptr(ctx->r[3]), HOME, sizeof HOME); ctx->r[3] = NAND_OK; }

// NANDGetCurrentDir(buf)
HLE(80378a5c) { HLE_ENTER(80378a5c); memcpy(gptr(ctx->r[3]), cwd, strlen(cwd) + 1); ctx->r[3] = NAND_OK; }

// NANDChangeDir(path)
HLE(8037899c)
{
    HLE_ENTER(8037899c);
    char hp[1300], gp[256];
    struct stat st;
    if (host_path(ctx->r[3], hp, sizeof hp, gp, sizeof gp) || stat(hp, &st)) { ctx->r[3] = NAND_NOEXISTS; return; }
    snprintf(cwd, sizeof cwd, "%s", gp);
    ctx->r[3] = NAND_OK;
}

// NANDOpen(path, info, mode): mode 1 read, 2 write, 3 both; a write never truncates
HLE(80377b84)
{
    HLE_ENTER(80377b84);
    char hp[1300], gp[256];
    int fd = 0;
    if (host_path(ctx->r[3], hp, sizeof hp, gp, sizeof gp)) { ctx->r[3] = NAND_FATAL; return; }
    while (fd < 16 && fds[fd]) fd++;
    if (fd == 16) { ctx->r[3] = NAND_MAXFD; log_nand("open", gp, NAND_MAXFD); return; }
    FILE *f = fopen(hp, (ctx->r[5] & 2) ? "r+b" : "rb");
    if (!f) { ctx->r[3] = NAND_NOEXISTS; log_nand("open", gp, NAND_NOEXISTS); return; }
    fds[fd] = f;
    wr32(ctx->r[4], (uint32_t)fd);
    wr8(ctx->r[4] + 0x8a, 1);
    ctx->r[3] = NAND_OK;
    log_nand("open", gp, fd);
}

// NANDClose(info)
HLE(80377e04)
{
    HLE_ENTER(80377e04);
    FILE *f = fd_of(ctx->r[3]);
    if (!f) { ctx->r[3] = NAND_INVALID; return; }
    fclose(f);
    fds[rd32(ctx->r[3])] = 0;
    wr8(ctx->r[3] + 0x8a, 0);
    ctx->r[3] = NAND_OK;
}

static int32_t nand_rw(uint32_t info, uint32_t buf, uint32_t len, int wr)
{
    FILE *f = fd_of(info);
    if (!f) return NAND_INVALID;
    fseek(f, 0, SEEK_CUR);
    size_t n = wr ? fwrite(gptr(buf), 1, len, f) : fread(gptr(buf), 1, len, f);
    if (wr) fflush(f);
    if (wr || rt_verbose) printf("nand: %s fd %u len %x -> %zx\n", wr ? "write" : "read", rd32(info), len, n);
    return (int32_t)n;
}

// NANDRead(info, buf, len) and NANDWrite(info, buf, len) return the byte count
HLE(80377070) { HLE_ENTER(80377070); ctx->r[3] = (uint32_t)nand_rw(ctx->r[3], ctx->r[4], ctx->r[5], 0); }
HLE(80377150) { HLE_ENTER(80377150); ctx->r[3] = (uint32_t)nand_rw(ctx->r[3], ctx->r[4], ctx->r[5], 1); }

// NANDReadAsync(info, buf, len, cb, block): cb(result, block) runs from the interrupt queue
HLE(803770d8)
{
    HLE_ENTER(803770d8);
    int32_t r = nand_rw(ctx->r[3], ctx->r[4], ctx->r[5], 0);
    if (ctx->r[6]) irq_post(ctx->r[6], (uint32_t)r, ctx->r[7]);
    ctx->r[3] = NAND_OK;
}

// NANDSeek(info, offset, whence 0/1/2): the new position, as ISFS_Seek gives it
HLE(80377230)
{
    HLE_ENTER(80377230);
    FILE *f = fd_of(ctx->r[3]);
    int w = ctx->r[5] == 1 ? SEEK_CUR : ctx->r[5] == 2 ? SEEK_END : SEEK_SET;
    if (!f || fseek(f, (long)(int32_t)ctx->r[4], w)) { ctx->r[3] = NAND_INVALID; return; }
    ctx->r[3] = (uint32_t)ftell(f);
}

// NANDGetLength(info, &len)
HLE(803775f4)
{
    HLE_ENTER(803775f4);
    FILE *f = fd_of(ctx->r[3]);
    if (!f) { ctx->r[3] = NAND_INVALID; return; }
    long p = ftell(f);
    fseek(f, 0, SEEK_END);
    wr32(ctx->r[4], (uint32_t)ftell(f));
    fseek(f, p, SEEK_SET);
    ctx->r[3] = NAND_OK;
}

// NANDCreate(path, perm, attr)
HLE(80376d08)
{
    HLE_ENTER(80376d08);
    char hp[1300], gp[256];
    struct stat st;
    if (host_path(ctx->r[3], hp, sizeof hp, gp, sizeof gp)) { ctx->r[3] = NAND_FATAL; return; }
    if (!stat(hp, &st)) { ctx->r[3] = NAND_EXISTS; log_nand("create", gp, NAND_EXISTS); return; }
    FILE *f = fopen(hp, "wb");
    ctx->r[3] = f ? NAND_OK : NAND_ACCESS;
    if (f) fclose(f);
    log_nand("create", gp, (int32_t)ctx->r[3]);
}

// NANDCreateDir(path, perm, attr)
HLE(80377380)
{
    HLE_ENTER(80377380);
    char hp[1300], gp[256];
    struct stat st;
    if (host_path(ctx->r[3], hp, sizeof hp, gp, sizeof gp)) { ctx->r[3] = NAND_FATAL; return; }
    ctx->r[3] = !stat(hp, &st) ? NAND_EXISTS : mk_dir(hp) ? NAND_ACCESS : NAND_OK;
    log_nand("mkdir", gp, (int32_t)ctx->r[3]);
}

// NANDDelete(path)
HLE(80376e68)
{
    HLE_ENTER(80376e68);
    char hp[1300], gp[256];
    if (host_path(ctx->r[3], hp, sizeof hp, gp, sizeof gp)) { ctx->r[3] = NAND_FATAL; return; }
    ctx->r[3] = remove(hp) ? (errno == ENOENT ? NAND_NOEXISTS : NAND_ACCESS) : NAND_OK;
    log_nand("delete", gp, (int32_t)ctx->r[3]);
}

// NANDCheck(fsBlock, inode, &answer): 0 = the new files fit
HLE(80379158) { HLE_ENTER(80379158); wr32(ctx->r[5], 0); ctx->r[3] = NAND_OK; }

// Free space query (0x80379260, &blocks, &inodes): the most the game area allows
HLE(80379260) { HLE_ENTER(80379260); wr32(ctx->r[3], 0x400); wr32(ctx->r[4], 0x20); ctx->r[3] = NAND_OK; }
