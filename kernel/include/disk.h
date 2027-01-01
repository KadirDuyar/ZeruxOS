/* =============================================================================
 * ZeruX OS — Sabit diskler ve sistem diski
 * File: kernel/include/disk.h
 * =============================================================================
 */
#ifndef DISK_H
#define DISK_H

#include "blk.h"

#define LINUX_DIR "/linux"               /* sistem diskinin ikinci bölümü (ext2) varsa oraya bağlanır */

void       disk_init(void);              /* IDE ve AHCI denetleyicilerini tarar */
void       disk_add(blk_dev_t *d);       /* sürücüler bulduğu diski bildirir */
int        disk_mount_system(void);      /* SATA/IDE'deki açılış diskini /disk/fat0 yapar; 0 | -errno (-ZX_ENOENT: yok) */
int        disk_mount_usb(blk_dev_t *d); /* d açılış diski ise /disk/fat0 yapar: 1; değilse 0 */
int        disk_wait_usb(uint32_t ms);   /* usbd açılış belleğini bulana kadar bekler: 0 | -errno */
blk_dev_t *disk_system(void);            /* yoksa NULL */
int        disk_system_lost(void);       /* sistem diski çekildi ya da art arda hata veriyor */

/* SATA/IDE diskleri, sırayla; bitince NULL. Bölümler: dosya sisteminin adı (tanınmazsa "-") ve boyu */
const blk_dev_t *disk_get(uint32_t i);
const char *disk_part(uint32_t disk, uint32_t i, uint32_t *mb);

#endif /* DISK_H */
