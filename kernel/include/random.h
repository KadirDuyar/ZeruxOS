/* =============================================================================
 * ZeruX OS — Güvenli rastgele sayı (kernel/security/random.c)
 * =============================================================================
 */
#ifndef RANDOM_H
#define RANDOM_H

#include <stdint.h>

void     random_init(void);                      /* saat ve PIC kurulduktan sonra, kesmeler kapalı */
void     random_irq(int irq);                    /* her donanım kesmesinde: geliş anı havuza katılır */
int      random_ready(void);                     /* 256 bitlik belirsizlik toplandı mı */
void     random_wait(void);                      /* toplanana dek uyur (açılışta en çok ~10 sn) */
void     random_bytes(void *out, uint32_t n);    /* her yerden çağrılır; anahtar üretecek olan önce random_wait() */
uint32_t random_u32(void);

/* Yapı taşları (testler için açık) */
void blake2s(uint8_t out[32], const void *in, uint32_t len);
void chacha20_block(uint8_t out[64], const uint32_t key[8], uint32_t counter, const uint32_t nonce[3]);

#endif
