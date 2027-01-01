/* =============================================================================
 * ZeruX OS — ext2 dosya sistemi
 * File: kernel/include/ext2.h
 * =============================================================================
 * Dosya işlemleri VFS üzerindendir (vfs.h). Hangi bölümün bağlanacağına disk.c karar verir:
 * yalnızca sistem diskinin ikinci bölümü.
 */
#ifndef EXT2_H
#define EXT2_H

#include <stdint.h>

struct blk_dev;
struct task;

/* dev'in start..start+sectors bölümünü path'e bağlar. Bağlarken diske yazılmaz.
 * 0 | -EINVAL (ext2 değil, bozuk ya da desteklenmeyen özellik) | -EIO | -ENFILE | -ENOMEM */
int      ext2_mount(const char *path, struct blk_dev *dev, uint32_t start, uint32_t sectors);
/* force: aygıt yok, hiçbir şey yazılmaz; açık dosyalar -EIO verir. 0 | -EBUSY | -EINVAL (bağlı değil) | -EIO */
int      ext2_unmount(const char *path, int force);
/* Biriken yazmaları indirir (saniyede bir). closing: makine kapanıyor, birim "temiz" bırakılır */
void     ext2_sync_all(int closing);
typedef struct { uint32_t block_size, blocks, free_blocks, inodes, free_inodes; int read_only; } ext2_usage_t;
int      ext2_usage(const char *path, ext2_usage_t *out);    /* 0 | -EINVAL (bağlı değil) */
uint32_t ext2_size_mb(const char *path, int *read_only);     /* 0 = bağlı değil; read_only NULL olabilir */

int      ext2_lock_held_by(const struct task *t);
void     ext2_release_locks_of(struct task *t);

#endif /* EXT2_H */
