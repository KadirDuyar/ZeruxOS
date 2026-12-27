/* =============================================================================
 * ZeruX OS — Sabit diskler ve sistem diski
 * File: kernel/include/disk.h
 * =============================================================================
 */
#ifndef DISK_H
#define DISK_H

#include "blk.h"

void       disk_init(void);              /* IDE ve AHCI denetleyicilerini tarar */
void       disk_add(blk_dev_t *d);       /* sürücüler bulduğu diski bildirir */
int        disk_mount_system(void);      /* açılış diskini /disk/fat0 yapar; 0 | -errno */
blk_dev_t *disk_system(void);            /* yoksa NULL */

#endif /* DISK_H */
