/* =============================================================================
 * ZeruX OS — Blok aygıt katmanı
 * File: kernel/include/blk.h
 * =============================================================================
 * Dosya sistemi diskin ne olduğunu bilmez (ATA, USB bellek, testteki bellek diski).
 * Sektör her zaman 512 bayttır. Dönüş: 0 | -1. Çağıran, birimin kilidini tutar.
 */
#ifndef BLK_H
#define BLK_H

#include <stdint.h>
#include "wait.h"

#define BLK_SECTOR   512u
#define BLK_MAX      256u                /* bir istekte en çok sektör */
#define BLK_MAX_PART 16u

typedef struct blk_dev {
    const char *name, *model;            /* model bilinmiyorsa NULL */
    uint32_t    sectors;
    int       (*read)(struct blk_dev *d, uint32_t lba, uint32_t n, uint8_t *buf);
    int       (*write)(struct blk_dev *d, uint32_t lba, uint32_t n, const uint8_t *buf);
    int       (*flush)(struct blk_dev *d);   /* aygıtın kendi önbelleğini kalıcı yap */
    void       *priv;
    volatile uint8_t gone;                   /* çıkarıldı: her istek hemen hata verir */
    uint8_t     dirty;
    volatile uint8_t fails;                  /* arka arkaya hata veren istek; başarılı istek sıfırlar */
    struct task *volatile owner;             /* komutu süren görev */
    struct blk_dev   *held_next;
    wait_queue_head_t waiters;
} blk_dev_t;

typedef struct { uint32_t start, sectors; } blk_part_t;

int blk_read(blk_dev_t *d, uint32_t lba, uint32_t n, uint8_t *buf);
int blk_write(blk_dev_t *d, uint32_t lba, uint32_t n, const uint8_t *buf);
int blk_flush(blk_dev_t *d);

/* Bir aygıtta aynı anda tek komut. Yukarıdaki üçü kendisi alır; iç içe alınamaz */
void blk_lock(blk_dev_t *d);
void blk_unlock(blk_dev_t *d);
void blk_release_locks_of(struct task *t);   /* görev komutun ortasında öldü */

/* Dosya sistemi bulunabilecek yerler: bölümler (MBR birincil ya da GPT); hiç yoksa
 * diskin tamamı. Diskin dışına taşan kayıtlar atlanır. Sayı | -1 (okunamadı) */
int blk_partitions(blk_dev_t *d, blk_part_t *out, uint32_t max);

/* start'taki dosya sisteminin adı ("FAT32", "NTFS", "ext2/3/4"...), tanınmazsa "-" */
const char *blk_fs_name(blk_dev_t *d, uint32_t start);

#endif /* BLK_H */
