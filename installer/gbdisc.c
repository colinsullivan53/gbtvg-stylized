// gbdisc.c: reads a Wii disc image (ISO or WBFS), decrypts the data partition and extracts sys/ and files/
// SPDX-License-Identifier: GPL-3.0-or-later
#include "wiicrypt.h"
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#define fseek64 _fseeki64
#else
#include <sys/stat.h>
#define fseek64 fseeko
#endif

#define WII_MAGIC 0x5D1C9EA3u
#define WII_SECTORS_PER_DISC (143432u * 2u)
#define CLUSTER 0x8000
#define CDATA 0x7C00

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static void die(const char *fmt, const char *a)
{
    fprintf(stderr, "gbdisc: error: ");
    fprintf(stderr, fmt, a);
    fprintf(stderr, "\n");
    exit(1);
}

// ---------- UTF-8 file names on Windows ----------

#ifdef _WIN32
static wchar_t *wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = malloc(sizeof(wchar_t) * (n ? n : 1));
    if (!w || !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n))
        die("bad file name %s", s);
    return w;
}

static FILE *xfopen(const char *p, const char *mode)
{
    wchar_t *wp = wide(p), wm[8];
    MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 8);
    FILE *f = _wfopen(wp, wm);
    free(wp);
    return f;
}

static int xmkdir(const char *p)
{
    wchar_t *wp = wide(p);
    int r = _wmkdir(wp);
    free(wp);
    return r;
}
#else
#define xfopen fopen
static int xmkdir(const char *p) { return mkdir(p, 0755); }
#endif

static void mkdir_p(const char *path)
{
    char *p = strdup(path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/' || *s == '\\') {
            char c = *s;
            *s = 0;
            xmkdir(p);
            *s = c;
        }
    if (xmkdir(p) && errno != EEXIST)
        die("cannot make folder %s", path);
    free(p);
}

// ---------- raw image: ISO or WBFS ----------

typedef struct {
    FILE *f;
    int wbfs;
    unsigned wss;           // log2 of the WBFS sector size
    uint16_t *wlba;         // disc sector -> file sector, 0 = not stored
    uint64_t n_wlba;
} image;

static void raw_read(image *im, uint64_t off, void *buf, size_t n)
{
    uint8_t *b = buf;
    while (n) {
        uint64_t fo = off;
        size_t k = n;
        if (im->wbfs) {
            uint64_t sec = off >> im->wss, in = off & ((1ull << im->wss) - 1);
            k = (size_t)((1ull << im->wss) - in);
            if (k > n)
                k = n;
            if (sec >= im->n_wlba || !im->wlba[sec]) {
                memset(b, 0, k);
                b += k, off += k, n -= k;
                continue;
            }
            fo = ((uint64_t)im->wlba[sec] << im->wss) + in;
        }
        if (fseek64(im->f, (int64_t)fo, SEEK_SET) || fread(b, 1, k, im->f) != k)
            die("%s", "cannot read the disc image (file too short?)");
        b += k, off += k, n -= k;
    }
}

static void image_open(image *im, const char *path)
{
    memset(im, 0, sizeof *im);
    im->f = xfopen(path, "rb");
    if (!im->f)
        die("cannot open %s", path);
    uint8_t h[0x200];
    raw_read(im, 0, h, 0x20);
    if (memcmp(h, "WBFS", 4))
        return;
    // One-disc WBFS file: header and disc table in hd sector 0, the disc info of slot 0 after it.
    unsigned hss = h[8], wss = h[9];
    if (hss < 9 || hss > 16 || wss < 15 || wss > 31)
        die("%s", "the WBFS header is not valid");
    uint64_t hd = 1ull << hss;
    im->n_wlba = ((uint64_t)WII_SECTORS_PER_DISC << 15) >> wss;
    uint64_t info = (0x100 + im->n_wlba * 2 + hd - 1) & ~(hd - 1);
    uint8_t *table = malloc((size_t)hd), *di = malloc((size_t)info);
    raw_read(im, 0, table, (size_t)hd);
    uint64_t slot = 0;
    while (12 + slot < hd && !table[12 + slot])
        slot++;
    if (12 + slot >= hd)
        die("%s", "the WBFS file holds no disc");
    raw_read(im, hd + slot * info, di, (size_t)info);
    im->wlba = malloc(sizeof(uint16_t) * im->n_wlba);
    for (uint64_t i = 0; i < im->n_wlba; i++)
        im->wlba[i] = be16(di + 0x100 + 2 * i);
    im->wss = wss;
    im->wbfs = 1;
    free(table);
    free(di);
}

// ---------- data partition ----------

typedef struct {
    image *im;
    uint64_t base;          // partition offset on the disc
    uint64_t data;          // data offset on the disc
    uint64_t data_size;
    uint8_t enc_key[16], title_id[8];
    int key_index;
    aes128_ctx aes;
    int64_t cached;         // cluster in buf, -1 for none
    uint8_t raw[CLUSTER], buf[CDATA];
    uint64_t verified;
} partition;

static void part_find(image *im, partition *p)
{
    uint8_t h[0x20], t[0x20];
    raw_read(im, 0, h, sizeof h);
    if (be32(h + 0x18) != WII_MAGIC)
        die("%s", "this file is not a Wii disc image");
    for (int g = 0; g < 4; g++) {
        raw_read(im, 0x40000 + 8 * g, t, 8);
        uint32_t n = be32(t);
        uint64_t off = (uint64_t)be32(t + 4) << 2;
        for (uint32_t i = 0; i < n && i < 64; i++) {
            uint8_t e[8];
            raw_read(im, off + 8 * i, e, 8);
            if (be32(e + 4) != 0)
                continue;
            memset(p, 0, sizeof *p);
            p->im = im;
            p->base = (uint64_t)be32(e) << 2;
            uint8_t tik[0x2C0];
            raw_read(im, p->base, tik, sizeof tik);
            memcpy(p->enc_key, tik + 0x1BF, 16);
            memcpy(p->title_id, tik + 0x1DC, 8);
            p->key_index = tik[0x1F1];
            p->data = p->base + ((uint64_t)be32(tik + 0x2B8) << 2);
            p->data_size = (uint64_t)be32(tik + 0x2BC) << 2;
            p->cached = -1;
            return;
        }
    }
    die("%s", "the disc has no data partition");
}

static void part_set_title_key(partition *p, const uint8_t key[16]) { aes128_init_dec(&p->aes, key); }

static void part_set_common_key(partition *p, const uint8_t common[16])
{
    aes128_ctx c;
    uint8_t iv[16] = { 0 }, tk[16];
    memcpy(iv, p->title_id, 8);
    aes128_init_dec(&c, common);
    aes128_cbc_dec(&c, iv, p->enc_key, tk, 16);
    part_set_title_key(p, tk);
}

// Decrypts one cluster and checks the 31 H0 hashes. A wrong key fails here, at the first cluster.
static int part_cluster(partition *p, uint64_t cl)
{
    if ((int64_t)cl == p->cached)
        return 0;
    raw_read(p->im, p->data + cl * CLUSTER, p->raw, CLUSTER);
    uint8_t hb[0x400], zero[16] = { 0 };
    aes128_cbc_dec(&p->aes, zero, p->raw, hb, 0x400);
    aes128_cbc_dec(&p->aes, p->raw + 0x3D0, p->raw + 0x400, p->buf, CDATA);
    for (int i = 0; i < 31; i++) {
        uint8_t d[20];
        sha1(p->buf + 0x400 * i, 0x400, d);
        if (memcmp(d, hb + 20 * i, 20)) {
            p->cached = -1;
            return -1;
        }
    }
    p->verified++;
    p->cached = (int64_t)cl;
    return 0;
}

static void part_read(partition *p, uint64_t off, void *buf, size_t n)
{
    uint8_t *b = buf;
    while (n) {
        uint64_t cl = off / CDATA, in = off % CDATA;
        size_t k = CDATA - in < n ? (size_t)(CDATA - in) : n;
        if (part_cluster(p, cl)) {
            char m[64];
            snprintf(m, sizeof m, "%llu", (unsigned long long)cl);
            die("hash check failed at partition cluster %s: the key is wrong or the image is damaged", m);
        }
        memcpy(b, p->buf + in, k);
        b += k, off += k, n -= k;
    }
}

// ---------- keys ----------

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Takes the first run of exactly 32 hex digits.
static int parse_hex16(const char *s, size_t n, uint8_t out[16])
{
    for (size_t i = 0; i < n; i++) {
        size_t j = i;
        while (j < n && hexval((unsigned char)s[j]) >= 0)
            j++;
        if (j - i == 32) {
            for (int k = 0; k < 16; k++)
                out[k] = (uint8_t)(hexval((unsigned char)s[i + 2 * k]) << 4 | hexval((unsigned char)s[i + 2 * k + 1]));
            return 0;
        }
        i = j;
    }
    return -1;
}

// The Wii common key is not in this program. It comes from the user's key file:
// BootMii keys.bin (1024 bytes, common key at 0x114), 16 raw bytes, or text with 32 hex digits.
static void load_key_file(const char *path, uint8_t key[16])
{
    FILE *f = xfopen(path, "rb");
    if (!f)
        die("cannot open the key file %s", path);
    static char d[65536];
    size_t n = fread(d, 1, sizeof d, f);
    fclose(f);
    if (n == 1024 && !memcmp(d, "BackupMii", 9)) {
        memcpy(key, d + 0x114, 16);
        return;
    }
    if (n == 16) {
        memcpy(key, d, 16);
        return;
    }
    if (parse_hex16(d, n, key))
        die("%s", "the key file has no key: give BootMii keys.bin, 16 bytes, or 32 hex digits");
}

// ---------- extract ----------

typedef struct {
    partition *p;
    const char *out;
    uint8_t *fst;
    uint32_t n_ent, strtab;
    uint64_t total, done, last_report;
    unsigned files;
} extractor;

static void progress(extractor *x, int force)
{
    if (force || x->done - x->last_report >= (64u << 20)) {
        printf("progress %llu %llu\n", (unsigned long long)x->done, (unsigned long long)x->total);
        fflush(stdout);
        x->last_report = x->done;
    }
}

static void write_part_range(extractor *x, const char *path, uint64_t off, uint64_t size)
{
    FILE *f = xfopen(path, "wb");
    if (!f)
        die("cannot write %s", path);
    static uint8_t buf[CDATA * 32];
    while (size) {
        size_t k = size < sizeof buf ? (size_t)size : sizeof buf;
        part_read(x->p, off, buf, k);
        if (fwrite(buf, 1, k, f) != k)
            die("cannot write %s (disk full?)", path);
        off += k, size -= k, x->done += k;
        progress(x, 0);
    }
    if (fclose(f))
        die("cannot write %s (disk full?)", path);
    x->files++;
}

static void write_buf(const char *path, const void *b, size_t n)
{
    FILE *f = xfopen(path, "wb");
    if (!f || fwrite(b, 1, n, f) != n || fclose(f))
        die("cannot write %s", path);
}

static char *join(const char *a, const char *b)
{
    char *s = malloc(strlen(a) + strlen(b) + 2);
    sprintf(s, "%s/%s", a, b);
    return s;
}

// Walks FST entries [first, end) inside one directory. Returns the index after the directory.
static uint32_t walk(extractor *x, uint32_t first, uint32_t end, const char *dir, int count_only)
{
    uint32_t i = first;
    while (i < end) {
        const uint8_t *e = x->fst + 12 * i;
        const char *name = (const char *)x->fst + x->strtab + (be32(e) & 0xFFFFFF);
        if (strchr(name, '/') || strchr(name, '\\') || !strcmp(name, "..") || !strcmp(name, "."))
            die("bad name in the file table: %s", name);
        char *path = join(dir, name);
        if (e[0]) {
            uint32_t next = be32(e + 8);
            if (next <= i || next > x->n_ent)
                die("%s", "the file table is not valid");
            if (!count_only)
                mkdir_p(path);
            walk(x, i + 1, next, path, count_only);
            i = next;
        } else {
            uint64_t off = (uint64_t)be32(e + 4) << 2, size = be32(e + 8);
            if (count_only)
                x->total += size;
            else
                write_part_range(x, path, off, size);
            i++;
        }
        free(path);
    }
    return i;
}

static uint64_t dol_size(const uint8_t *h)
{
    uint64_t end = 0x100;
    for (int i = 0; i < 18; i++) {
        uint64_t e = (uint64_t)be32(h + 4 * i) + be32(h + 0x90 + 4 * i);
        if (be32(h + 0x90 + 4 * i) && e > end)
            end = e;
    }
    return end;
}

static int key_args(partition *p, int argc, char **argv, int i)
{
    uint8_t k[16];
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "--key-file") && i + 1 < argc) {
            if (p->key_index != 0)
                die("%s", "this disc uses the Korean common key; only the normal key is supported");
            load_key_file(argv[++i], k);
            part_set_common_key(p, k);
            return 0;
        }
        if (!strcmp(argv[i], "--title-key") && i + 1 < argc) {
            if (parse_hex16(argv[i + 1], strlen(argv[i + 1]), k))
                die("%s", "--title-key needs 32 hex digits");
            part_set_title_key(p, k);
            return 0;
        }
    }
    return -1;
}

static void cmd_info(const char *path)
{
    image im;
    partition p;
    image_open(&im, path);
    part_find(&im, &p);
    uint8_t h[0x100];
    raw_read(&im, 0, h, sizeof h);
    printf("format %s\nid %.6s\nrevision %d\ndisc %d\nname %.64s\n", im.wbfs ? "wbfs" : "iso", h, h[7], h[6], h + 0x20);
    printf("data_partition 0x%llx\ndata_size 0x%llx\ncommon_key_index %d\n", (unsigned long long)p.base,
           (unsigned long long)p.data_size, p.key_index);
}

static void cmd_extract(const char *path, const char *out, int argc, char **argv)
{
    image im;
    static partition p;
    image_open(&im, path);
    part_find(&im, &p);
    if (key_args(&p, argc, argv, 0))
        die("%s", "extract needs --key-file FILE or --title-key HEX");
    uint8_t disc[0x100];
    raw_read(&im, 0, disc, sizeof disc);

    extractor x = { &p, out, NULL, 0, 0, 0, 0, 0, 0 };
    uint8_t boot[0x440], bi2[0x2000], al[0x20];
    part_read(&p, 0, boot, sizeof boot);
    part_read(&p, 0x440, bi2, sizeof bi2);
    part_read(&p, 0x2440, al, sizeof al);
    uint64_t al_size = 0x20 + (uint64_t)be32(al + 0x14) + be32(al + 0x18);
    uint64_t dol_off = (uint64_t)be32(boot + 0x420) << 2, fst_off = (uint64_t)be32(boot + 0x424) << 2;
    uint64_t fst_size = (uint64_t)be32(boot + 0x428) << 2;
    uint8_t dolh[0x100];
    part_read(&p, dol_off, dolh, sizeof dolh);
    uint64_t dsz = dol_size(dolh);
    if (fst_size < 12 || fst_size > (64u << 20))
        die("%s", "the file table size is not valid");
    x.fst = malloc((size_t)fst_size);
    part_read(&p, fst_off, x.fst, (size_t)fst_size);
    x.n_ent = be32(x.fst + 8);
    if ((uint64_t)x.n_ent * 12 > fst_size)
        die("%s", "the file table is not valid");
    x.strtab = x.n_ent * 12;
    x.total = al_size + dsz;
    walk(&x, 1, x.n_ent, "", 1);

    char *sys = join(out, "sys"), *files = join(out, "files"), *dd = join(out, "disc");
    mkdir_p(sys);
    mkdir_p(files);
    mkdir_p(dd);
    char *q;
    write_buf(q = join(dd, "header.bin"), disc, sizeof disc), free(q);
    write_buf(q = join(sys, "boot.bin"), boot, sizeof boot), free(q);
    write_buf(q = join(sys, "bi2.bin"), bi2, sizeof bi2), free(q);
    write_buf(q = join(sys, "fst.bin"), x.fst, (size_t)fst_size), free(q);
    write_part_range(&x, q = join(sys, "apploader.img"), 0x2440, al_size), free(q);
    write_part_range(&x, q = join(sys, "main.dol"), dol_off, dsz), free(q);
    walk(&x, 1, x.n_ent, files, 0);
    progress(&x, 1);
    printf("done %u files, %llu bytes, %llu clusters hash-checked\n", x.files + 4, (unsigned long long)x.done,
           (unsigned long long)p.verified);
}

static void cmd_sha256(const char *path)
{
    FILE *f = xfopen(path, "rb");
    if (!f)
        die("cannot open %s", path);
    static uint8_t b[1 << 20];
    sha256_ctx c;
    sha256_init(&c);
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0)
        sha256_update(&c, b, n);
    fclose(f);
    uint8_t d[32];
    sha256_final(&c, d);
    for (int i = 0; i < 32; i++)
        printf("%02x", d[i]);
    printf("  %s\n", path);
}

static int usage(void)
{
    fprintf(stderr, "usage: gbdisc info IMAGE\n"
                    "       gbdisc extract IMAGE OUTDIR (--key-file FILE | --title-key HEX)\n"
                    "       gbdisc sha256 FILE...\n"
                    "       gbdisc selftest\n");
    return 2;
}

static int run(int argc, char **argv)
{
    const char *e = wiicrypt_selftest();
    if (e)
        die("crypto self test failed: %s", e);
    if (argc >= 2 && !strcmp(argv[1], "selftest")) {
        aes128_ctx c;
        uint8_t k[16] = { 0 };
        aes128_init_dec(&c, k);
        printf("selftest ok (aes-ni %s)\n", c.use_ni ? "yes" : "no");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "info")) {
        cmd_info(argv[2]);
        return 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "extract")) {
        cmd_extract(argv[2], argv[3], argc - 4, argv + 4);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "sha256")) {
        for (int i = 2; i < argc; i++)
            cmd_sha256(argv[i]);
        return 0;
    }
    return usage();
}

#ifdef _WIN32
int wmain(int argc, wchar_t **wargv)
{
    char **argv = malloc(sizeof(char *) * (argc + 1));
    for (int i = 0; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
        argv[i] = malloc(n);
        WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, argv[i], n, NULL, NULL);
    }
    argv[argc] = NULL;
    return run(argc, argv);
}
#else
int main(int argc, char **argv) { return run(argc, argv); }
#endif
