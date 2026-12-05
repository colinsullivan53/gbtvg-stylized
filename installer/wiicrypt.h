// wiicrypt.h: AES-128 CBC decrypt, SHA-1 and SHA-256 for the disc reader and the installer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef WIICRYPT_H
#define WIICRYPT_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t dk[44];    // decryption round keys, equivalent inverse cipher order
    uint8_t ni[176];    // the same keys for AES-NI
    int use_ni;
} aes128_ctx;

void aes128_init_dec(aes128_ctx *c, const uint8_t key[16]);
// n is a multiple of 16. in and out can be the same buffer.
void aes128_cbc_dec(const aes128_ctx *c, const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t n);
// Encrypts one block. Only the self test uses it.
void aes128_enc_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void aes128_force_soft(aes128_ctx *c);

typedef struct { uint32_t h[5]; uint64_t len; uint8_t buf[64]; size_t n; } sha1_ctx;
void sha1_init(sha1_ctx *c);
void sha1_update(sha1_ctx *c, const void *p, size_t n);
void sha1_final(sha1_ctx *c, uint8_t out[20]);
void sha1(const void *p, size_t n, uint8_t out[20]);

typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; } sha256_ctx;
void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *p, size_t n);
void sha256_final(sha256_ctx *c, uint8_t out[32]);

// Known-answer tests. Returns NULL, or the name of the failed test.
const char *wiicrypt_selftest(void);

#endif
