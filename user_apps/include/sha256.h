/* =============================================================================
 * ZeruX OS — SHA-256 (FIPS 180-4) ve PBKDF2-HMAC-SHA256 (RFC 8018)
 * File: user_apps/include/sha256.h
 * =============================================================================
 */
#ifndef _SHA256_H
#define _SHA256_H

#include <stdint.h>

#define SHA256_LEN 32

typedef struct {
    uint32_t h[8], size;                 /* size: işlenen bayt (en çok 512 MB) */
    uint8_t  block[64];
} sha256_t;

void sha256_init(sha256_t *c);
void sha256_add(sha256_t *c, const void *data, uint32_t n);
void sha256_end(sha256_t *c, uint8_t out[SHA256_LEN]);

/* HMAC-SHA256: anahtarı bilenin data için hesaplayabildiği özet */
void hmac_sha256(const void *key, uint32_t key_len, const void *data, uint32_t n, uint8_t out[SHA256_LEN]);

/* Paroladan yavaş hesaplanan özet: dosyayı ele geçiren her denemede rounds kadar iş yapar */
void pbkdf2_sha256(const char *pass, const uint8_t *salt, uint32_t salt_len, uint32_t rounds, uint8_t out[SHA256_LEN]);

#endif /* _SHA256_H */
