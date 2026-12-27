/* =============================================================================
 * ZeruX OS — libsound iç tanımları
 * File: user_apps/libsound/zs_internal.h
 * =============================================================================
 */
#ifndef ZS_INTERNAL_H
#define ZS_INTERNAL_H

#include "zsound.h"

/* Çözücülerin ortak başlığı; her çözücü kendi yapısının ilk alanı yapar */
struct zs_dec {
    int32_t (*read)(struct zs_dec *d, int16_t *out, uint32_t frames);
    zs_mem_t mem;
    zs_io_t  io;
    uint32_t rate, channels;
    int      type;
};

int zs_wav_open(zs_dec_t **out, const zs_io_t *io, const zs_mem_t *mem, const uint8_t head[12]);
int zs_mp3_open(zs_dec_t **out, const zs_io_t *io, const zs_mem_t *mem, const uint8_t head[12]);

/* n bayt ya da dosya sonu; hata: ZS_ERR_IO. Bozuk okuma işlevine karşı denetimli */
int32_t zs_io_full(const zs_io_t *io, void *buf, uint32_t n);
void   *zs_zalloc(const zs_mem_t *mem, size_t n);

static inline int16_t zs_clip16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

/* a * b / c; ara sonuç 64 bit, bölüm 32 bite sığmalı. i386'da libgcc'nin 64 bit
 * bölmesine (__udivdi3) gerek kalmasın diye doğrudan mul/div. */
static inline uint32_t zs_muldiv(uint32_t a, uint32_t b, uint32_t c) {
#if defined(__i386__)
    uint32_t q, hi;
    __asm__ ("mull %3; divl %4" : "=&a"(q), "=&d"(hi) : "0"(a), "rm"(b), "rm"(c) : "cc");
    return q;
#else
    return (uint32_t)((uint64_t)a * b / c);
#endif
}

#endif /* ZS_INTERNAL_H */
