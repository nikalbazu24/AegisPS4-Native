// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_COMPAT_COMMON_DIGEST_H
#define AEGIS_COMPAT_COMMON_DIGEST_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define CC_SHA1_DIGEST_LENGTH 20
typedef uint32_t CC_LONG;

typedef struct {
    uint32_t state[5];
    uint64_t count;
    uint8_t buffer[64];
} CC_SHA1_CTX;

static inline uint32_t aegis_sha1_rol(uint32_t v, unsigned int b) {
    return (v << b) | (v >> (32u - b));
}

static inline void aegis_sha1_block(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 80; i++) {
        w[i] = aegis_sha1_rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t tmp = aegis_sha1_rol(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = aegis_sha1_rol(b, 30);
        b = a;
        a = tmp;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

static inline int CC_SHA1_Init(CC_SHA1_CTX *c) {
    c->state[0] = 0x67452301u;
    c->state[1] = 0xEFCDAB89u;
    c->state[2] = 0x98BADCFEu;
    c->state[3] = 0x10325476u;
    c->state[4] = 0xC3D2E1F0u;
    c->count = 0;
    return 1;
}

static inline int CC_SHA1_Update(CC_SHA1_CTX *c, const void *data, CC_LONG len) {
    const uint8_t *p = (const uint8_t *)data;
    size_t idx = (size_t)(c->count & 63u);
    c->count += len;
    if (idx > 0 && idx + len >= 64) {
        memcpy(c->buffer + idx, p, 64 - idx);
        aegis_sha1_block(c->state, c->buffer);
        p += 64 - idx;
        len -= (CC_LONG)(64 - idx);
        idx = 0;
    }
    while (len >= 64) {
        aegis_sha1_block(c->state, p);
        p += 64;
        len -= 64;
    }
    if (len > 0) {
        memcpy(c->buffer + idx, p, len);
    }
    return 1;
}

static inline int CC_SHA1_Final(unsigned char *md, CC_SHA1_CTX *c) {
    uint64_t total_bits = c->count * 8ULL;
    uint8_t pad = 0x80;
    CC_SHA1_Update(c, &pad, 1);
    uint8_t zero = 0x00;
    while ((c->count & 63u) != 56u) {
        CC_SHA1_Update(c, &zero, 1);
    }
    uint8_t len_be[8];
    for (int i = 0; i < 8; i++) {
        len_be[i] = (uint8_t)(total_bits >> (56 - i * 8));
    }
    CC_SHA1_Update(c, len_be, 8);
    for (int i = 0; i < 5; i++) {
        md[i * 4]     = (uint8_t)(c->state[i] >> 24);
        md[i * 4 + 1] = (uint8_t)(c->state[i] >> 16);
        md[i * 4 + 2] = (uint8_t)(c->state[i] >> 8);
        md[i * 4 + 3] = (uint8_t)(c->state[i]);
    }
    return 1;
}

static inline unsigned char *CC_SHA1(const void *data, CC_LONG len, unsigned char *md) {
    CC_SHA1_CTX ctx;
    CC_SHA1_Init(&ctx);
    CC_SHA1_Update(&ctx, data, len);
    CC_SHA1_Final(md, &ctx);
    return md;
}

#endif
