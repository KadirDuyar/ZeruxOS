/* =============================================================================
 * ZeruX OS — SHA-256 ve PBKDF2 (bkz. sha256.h)
 * File: user_apps/libc/sha256.c
 * =============================================================================
 */
#include "sha256.h"
#include "string.h"

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t ror(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }

static void mix_block(uint32_t h[8], const uint8_t *p) {
    uint32_t w[64], s[8];
    for (int i = 0; i < 16; i++, p += 4) w[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    for (int i = 16; i < 64; i++) {
        uint32_t a = w[i - 15], b = w[i - 2];
        w[i] = w[i - 16] + w[i - 7] + (ror(a, 7) ^ ror(a, 18) ^ (a >> 3)) + (ror(b, 17) ^ ror(b, 19) ^ (b >> 10));
    }
    for (int i = 0; i < 8; i++) s[i] = h[i];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = s[7] + (ror(s[4], 6) ^ ror(s[4], 11) ^ ror(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + K[i] + w[i];
        uint32_t t2 = (ror(s[0], 2) ^ ror(s[0], 13) ^ ror(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        for (int k = 7; k > 0; k--) s[k] = s[k - 1];
        s[4] += t1;
        s[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += s[i];
}

void sha256_init(sha256_t *c) {
    static const uint32_t H[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    for (int i = 0; i < 8; i++) c->h[i] = H[i];
    c->size = 0;
}

void sha256_add(sha256_t *c, const void *data, uint32_t n) {
    for (const uint8_t *p = data; n--; ) {
        c->block[c->size++ & 63] = *p++;
        if (!(c->size & 63)) mix_block(c->h, c->block);
    }
}

void sha256_end(sha256_t *c, uint8_t out[SHA256_LEN]) {
    static const uint8_t pad = 0x80, zero = 0;
    uint32_t bits = c->size << 3, high = c->size >> 29;
    uint8_t len[8] = { 0, 0, 0, (uint8_t)high, (uint8_t)(bits >> 24), (uint8_t)(bits >> 16), (uint8_t)(bits >> 8), (uint8_t)bits };
    sha256_add(c, &pad, 1);
    while ((c->size & 63) != 56) sha256_add(c, &zero, 1);
    sha256_add(c, len, 8);
    for (int i = 0; i < SHA256_LEN; i++) out[i] = (uint8_t)(c->h[i / 4] >> (24 - i % 4 * 8));
}

/* HMAC: inner ve outer, anahtar bloğu işlenmiş durumdadır; her turda yeniden hesaplanmaz */
static void hmac_end(sha256_t *in, const sha256_t *outer, uint8_t out[SHA256_LEN]) {
    sha256_t o = *outer;
    sha256_end(in, out);
    sha256_add(&o, out, SHA256_LEN);
    sha256_end(&o, out);
}

static void hmac_start(const void *pass, uint32_t n, sha256_t *inner, sha256_t *outer) {
    uint8_t key[64];
    sha256_t c;
    memset(key, 0, sizeof(key));
    if (n > 64) { sha256_init(&c); sha256_add(&c, pass, n); sha256_end(&c, key); }
    else memcpy(key, pass, (int)n);
    for (int i = 0; i < 64; i++) key[i] ^= 0x36;
    sha256_init(inner);
    sha256_add(inner, key, 64);
    for (int i = 0; i < 64; i++) key[i] ^= 0x36 ^ 0x5C;
    sha256_init(outer);
    sha256_add(outer, key, 64);
}

void hmac_sha256(const void *key, uint32_t key_len, const void *data, uint32_t n, uint8_t out[SHA256_LEN]) {
    sha256_t inner, outer;
    hmac_start(key, key_len, &inner, &outer);
    sha256_add(&inner, data, n);
    hmac_end(&inner, &outer, out);
}

void pbkdf2_sha256(const char *pass, const uint8_t *salt, uint32_t salt_len, uint32_t rounds, uint8_t out[SHA256_LEN]) {
    static const uint8_t first[4] = { 0, 0, 0, 1 };
    uint8_t u[SHA256_LEN];
    sha256_t inner, outer, c;
    hmac_start(pass, (uint32_t)strlen(pass), &inner, &outer);

    c = inner;
    sha256_add(&c, salt, salt_len);
    sha256_add(&c, first, 4);
    hmac_end(&c, &outer, u);
    memcpy(out, u, SHA256_LEN);
    while (rounds-- > 1) {
        c = inner;
        sha256_add(&c, u, SHA256_LEN);
        hmac_end(&c, &outer, u);
        for (int i = 0; i < SHA256_LEN; i++) out[i] ^= u[i];
    }
}
