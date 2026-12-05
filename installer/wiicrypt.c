// wiicrypt.c: AES-128 CBC decrypt, SHA-1 and SHA-256 for the disc reader and the installer
// SPDX-License-Identifier: GPL-3.0-or-later
#include "wiicrypt.h"
#include <string.h>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#define HAVE_NI 1
#endif

// ---------- AES-128 ----------

static uint8_t sb[256], isb[256];
static uint32_t td[4][256];
static int tables_done;

static uint8_t xt(uint8_t x) { return (uint8_t)(x << 1 ^ (x & 0x80 ? 0x1b : 0)); }

static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    for (; b; b >>= 1, a = xt(a))
        if (b & 1)
            r ^= a;
    return r;
}

static uint8_t rotl8(uint8_t x, int n) { return (uint8_t)(x << n | x >> (8 - n)); }
static uint32_t ror32(uint32_t x, int n) { return x >> n | x << (32 - n); }

// The tables come from the field arithmetic, so no table constant can be mistyped.
static void make_tables(void)
{
    if (tables_done)
        return;
    for (int x = 0; x < 256; x++) {
        uint8_t inv = 0;
        if (x) {
            uint8_t p = (uint8_t)x;
            inv = 1;
            for (int e = 254; e; e >>= 1, p = gmul(p, p))
                if (e & 1)
                    inv = gmul(inv, p);
        }
        uint8_t s = inv ^ rotl8(inv, 1) ^ rotl8(inv, 2) ^ rotl8(inv, 3) ^ rotl8(inv, 4) ^ 0x63;
        sb[x] = s;
        isb[s] = (uint8_t)x;
    }
    for (int x = 0; x < 256; x++) {
        uint8_t s = isb[x];
        uint32_t t = (uint32_t)gmul(s, 14) << 24 | (uint32_t)gmul(s, 9) << 16 | (uint32_t)gmul(s, 13) << 8 | gmul(s, 11);
        for (int k = 0; k < 4; k++)
            td[k][x] = ror32(t, 8 * k);
    }
    tables_done = 1;
}

static uint32_t ld32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void st32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void expand(const uint8_t key[16], uint32_t w[44])
{
    static const uint8_t rcon[10] = { 1, 2, 4, 8, 16, 32, 64, 128, 0x1b, 0x36 };
    for (int i = 0; i < 4; i++)
        w[i] = ld32(key + 4 * i);
    for (int i = 4; i < 44; i++) {
        uint32_t t = w[i - 1];
        if (i % 4 == 0) {
            t = (uint32_t)sb[t >> 16 & 255] << 24 | (uint32_t)sb[t >> 8 & 255] << 16 | (uint32_t)sb[t & 255] << 8 | sb[t >> 24];
            t ^= (uint32_t)rcon[i / 4 - 1] << 24;
        }
        w[i] = w[i - 4] ^ t;
    }
}

static uint32_t inv_mix(uint32_t w)
{
    return td[0][sb[w >> 24]] ^ td[1][sb[w >> 16 & 255]] ^ td[2][sb[w >> 8 & 255]] ^ td[3][sb[w & 255]];
}

#ifdef HAVE_NI
__attribute__((target("aes,sse2"))) static void ni_keys(const uint32_t w[44], uint8_t out[176])
{
    uint8_t enc[176];
    for (int i = 0; i < 44; i++)
        st32(enc + 4 * i, w[i]);
    memcpy(out, enc + 160, 16);
    for (int r = 1; r < 10; r++)
        _mm_storeu_si128((__m128i *)(out + 16 * r), _mm_aesimc_si128(_mm_loadu_si128((const __m128i *)(enc + 16 * (10 - r)))));
    memcpy(out + 160, enc, 16);
}

__attribute__((target("aes,sse2"))) static void ni_cbc(const uint8_t *k, const uint8_t iv[16], const uint8_t *in,
                                                       uint8_t *out, size_t n)
{
    __m128i rk[11];
    for (int r = 0; r < 11; r++)
        rk[r] = _mm_loadu_si128((const __m128i *)(k + 16 * r));
    __m128i prev = _mm_loadu_si128((const __m128i *)iv);
    for (size_t i = 0; i < n; i += 16) {
        __m128i c = _mm_loadu_si128((const __m128i *)(in + i));
        __m128i x = _mm_xor_si128(c, rk[0]);
        for (int r = 1; r < 10; r++)
            x = _mm_aesdec_si128(x, rk[r]);
        x = _mm_aesdeclast_si128(x, rk[10]);
        _mm_storeu_si128((__m128i *)(out + i), _mm_xor_si128(x, prev));
        prev = c;
    }
}
#endif

void aes128_init_dec(aes128_ctx *c, const uint8_t key[16])
{
    make_tables();
    uint32_t w[44];
    expand(key, w);
    for (int j = 0; j < 4; j++) {
        c->dk[j] = w[40 + j];
        c->dk[40 + j] = w[j];
    }
    for (int r = 1; r < 10; r++)
        for (int j = 0; j < 4; j++)
            c->dk[4 * r + j] = inv_mix(w[4 * (10 - r) + j]);
    c->use_ni = 0;
#ifdef HAVE_NI
    __builtin_cpu_init();
    if (__builtin_cpu_supports("aes")) {
        ni_keys(w, c->ni);
        c->use_ni = 1;
    }
#endif
}

void aes128_force_soft(aes128_ctx *c) { c->use_ni = 0; }

static void dec_block(const uint32_t *k, const uint8_t in[16], uint8_t out[16])
{
    uint32_t s0 = ld32(in) ^ k[0], s1 = ld32(in + 4) ^ k[1], s2 = ld32(in + 8) ^ k[2], s3 = ld32(in + 12) ^ k[3];
    for (int r = 1; r < 10; r++) {
        const uint32_t *rk = k + 4 * r;
        uint32_t t0 = td[0][s0 >> 24] ^ td[1][s3 >> 16 & 255] ^ td[2][s2 >> 8 & 255] ^ td[3][s1 & 255] ^ rk[0];
        uint32_t t1 = td[0][s1 >> 24] ^ td[1][s0 >> 16 & 255] ^ td[2][s3 >> 8 & 255] ^ td[3][s2 & 255] ^ rk[1];
        uint32_t t2 = td[0][s2 >> 24] ^ td[1][s1 >> 16 & 255] ^ td[2][s0 >> 8 & 255] ^ td[3][s3 & 255] ^ rk[2];
        uint32_t t3 = td[0][s3 >> 24] ^ td[1][s2 >> 16 & 255] ^ td[2][s1 >> 8 & 255] ^ td[3][s0 & 255] ^ rk[3];
        s0 = t0, s1 = t1, s2 = t2, s3 = t3;
    }
    const uint32_t *rk = k + 40;
#define LAST(a, b, c, d) ((uint32_t)isb[(a) >> 24] << 24 | (uint32_t)isb[(b) >> 16 & 255] << 16 | (uint32_t)isb[(c) >> 8 & 255] << 8 | isb[(d) & 255])
    st32(out, LAST(s0, s3, s2, s1) ^ rk[0]);
    st32(out + 4, LAST(s1, s0, s3, s2) ^ rk[1]);
    st32(out + 8, LAST(s2, s1, s0, s3) ^ rk[2]);
    st32(out + 12, LAST(s3, s2, s1, s0) ^ rk[3]);
#undef LAST
}

void aes128_cbc_dec(const aes128_ctx *c, const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t n)
{
#ifdef HAVE_NI
    if (c->use_ni) {
        ni_cbc(c->ni, iv, in, out, n);
        return;
    }
#endif
    uint8_t prev[16], cur[16];
    memcpy(prev, iv, 16);
    for (size_t i = 0; i < n; i += 16) {
        memcpy(cur, in + i, 16);
        dec_block(c->dk, cur, out + i);
        for (int j = 0; j < 16; j++)
            out[i + j] ^= prev[j];
        memcpy(prev, cur, 16);
    }
}

void aes128_enc_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    make_tables();
    uint32_t w[44];
    expand(key, w);
    uint8_t s[16];
    for (int i = 0; i < 16; i++)
        s[i] = in[i] ^ (uint8_t)(w[i / 4] >> (24 - 8 * (i % 4)));
    for (int r = 1; r <= 10; r++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++)
            t[i] = sb[s[(i + 4 * (i % 4)) % 16]];   // SubBytes and ShiftRows, column-major state
        if (r < 10)
            for (int c = 0; c < 4; c++) {
                uint8_t *p = t + 4 * c, a = p[0], b = p[1], d = p[2], e = p[3];
                p[0] = xt(a) ^ xt(b) ^ b ^ d ^ e;
                p[1] = a ^ xt(b) ^ xt(d) ^ d ^ e;
                p[2] = a ^ b ^ xt(d) ^ xt(e) ^ e;
                p[3] = xt(a) ^ a ^ b ^ d ^ xt(e);
            }
        for (int i = 0; i < 16; i++)
            s[i] = t[i] ^ (uint8_t)(w[4 * r + i / 4] >> (24 - 8 * (i % 4)));
    }
    memcpy(out, s, 16);
}

// ---------- SHA-1 ----------

static uint32_t rol(uint32_t x, int n) { return x << n | x >> (32 - n); }

static void sha1_block(uint32_t h[5], const uint8_t *p)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = ld32(p + 4 * i);
    for (int i = 16; i < 80; i++)
        w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) f = (b & c) | (~b & d), k = 0x5a827999;
        else if (i < 40) f = b ^ c ^ d, k = 0x6ed9eba1;
        else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8f1bbcdc;
        else f = b ^ c ^ d, k = 0xca62c1d6;
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d, d = c, c = rol(b, 30), b = a, a = t;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
}

void sha1_init(sha1_ctx *c)
{
    static const uint32_t iv[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

// The SHA-1 and SHA-256 padding is the same: 0x80, zeros, the bit length big-endian.
#define MD_UPDATE(c, p, n, blockfn)                                     \
    do {                                                                \
        const uint8_t *q = (const uint8_t *)(p);                        \
        size_t m = (n);                                                 \
        (c)->len += m;                                                  \
        while (m) {                                                     \
            if ((c)->n == 0 && m >= 64) {                               \
                blockfn((c)->h, q);                                     \
                q += 64, m -= 64;                                       \
                continue;                                               \
            }                                                           \
            size_t k = 64 - (c)->n < m ? 64 - (c)->n : m;               \
            memcpy((c)->buf + (c)->n, q, k);                            \
            (c)->n += k, q += k, m -= k;                                \
            if ((c)->n == 64) { blockfn((c)->h, (c)->buf); (c)->n = 0; } \
        }                                                               \
    } while (0)

#define MD_FINAL(c, blockfn, words, out)                                \
    do {                                                                \
        uint64_t bits = (c)->len * 8;                                   \
        (c)->buf[(c)->n++] = 0x80;                                      \
        if ((c)->n > 56) {                                              \
            memset((c)->buf + (c)->n, 0, 64 - (c)->n);                  \
            blockfn((c)->h, (c)->buf);                                  \
            (c)->n = 0;                                                 \
        }                                                               \
        memset((c)->buf + (c)->n, 0, 56 - (c)->n);                      \
        st32((c)->buf + 56, (uint32_t)(bits >> 32));                    \
        st32((c)->buf + 60, (uint32_t)bits);                            \
        blockfn((c)->h, (c)->buf);                                      \
        for (int i = 0; i < (words); i++)                               \
            st32((out) + 4 * i, (c)->h[i]);                             \
    } while (0)

void sha1_update(sha1_ctx *c, const void *p, size_t n) { MD_UPDATE(c, p, n, sha1_block); }
void sha1_final(sha1_ctx *c, uint8_t out[20]) { MD_FINAL(c, sha1_block, 5, out); }

void sha1(const void *p, size_t n, uint8_t out[20])
{
    sha1_ctx c;
    sha1_init(&c);
    sha1_update(&c, p, n);
    sha1_final(&c, out);
}

// ---------- SHA-256 ----------

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static void sha256_block(uint32_t h[8], const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ld32(p + 4 * i);
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ w[i - 15] >> 3;
        uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ w[i - 2] >> 10;
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = k + (ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        k = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += k;
}

void sha256_init(sha256_ctx *c)
{
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

void sha256_update(sha256_ctx *c, const void *p, size_t n) { MD_UPDATE(c, p, n, sha256_block); }
void sha256_final(sha256_ctx *c, uint8_t out[32]) { MD_FINAL(c, sha256_block, 8, out); }

// ---------- self test ----------

static int hexeq(const uint8_t *b, size_t n, const char *hex)
{
    static const char dig[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++)
        if (hex[2 * i] != dig[b[i] >> 4] || hex[2 * i + 1] != dig[b[i] & 15])
            return 0;
    return 1;
}

const char *wiicrypt_selftest(void)
{
    uint8_t out[32], key[16], pt[16], ct[16], back[16], zero[16] = { 0 };
    sha1("abc", 3, out);
    if (!hexeq(out, 20, "a9993e364706816aba3e25717850c26c9cd0d89d"))
        return "sha1";
    sha256_ctx s;
    sha256_init(&s);
    sha256_update(&s, "abc", 3);
    sha256_final(&s, out);
    if (!hexeq(out, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"))
        return "sha256";
    // FIPS-197 appendix C.1
    for (int i = 0; i < 16; i++)
        key[i] = (uint8_t)i, pt[i] = (uint8_t)(i * 0x11);
    aes128_enc_block(key, pt, ct);
    if (!hexeq(ct, 16, "69c4e0d86a7b0430d8cdb78070b4c55a"))
        return "aes encrypt";
    aes128_ctx c;
    for (int pass = 0; pass < 2; pass++) {
        aes128_init_dec(&c, key);
        if (pass) {
            if (!c.use_ni)
                break;
            aes128_force_soft(&c);
        }
        aes128_cbc_dec(&c, zero, ct, back, 16);
        if (memcmp(back, pt, 16))
            return pass ? "aes decrypt (table)" : "aes decrypt";
    }
    // CBC chaining over random-like data, both code paths
    uint8_t buf[256], a[256], b[256], iv[16];
    for (int i = 0; i < 256; i++)
        buf[i] = (uint8_t)(i * 167 + 13);
    for (int i = 0; i < 16; i++)
        iv[i] = (uint8_t)(i * 31);
    aes128_init_dec(&c, key);
    aes128_cbc_dec(&c, iv, buf, a, 256);
    aes128_force_soft(&c);
    aes128_cbc_dec(&c, iv, buf, b, 256);
    if (memcmp(a, b, 256))
        return "aes cbc paths";
    uint8_t prev[16];
    memcpy(prev, iv, 16);
    for (int k = 0; k < 256; k += 16) {
        uint8_t x[16], y[16];
        for (int i = 0; i < 16; i++)
            x[i] = a[k + i] ^ prev[i];
        aes128_enc_block(key, x, y);
        if (memcmp(y, buf + k, 16))
            return "aes cbc round trip";
        memcpy(prev, buf + k, 16);
    }
    return NULL;
}
