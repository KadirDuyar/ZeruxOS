/* =============================================================================
 * ZeruX OS — Dosya kilitleri
 * File: kernel/include/filelock.h
 * =============================================================================
 * Uyarı niteliğindedir: kilidi yalnızca soran görür, okumayı ve yazmayı engellemez.
 * Kilit düğüme bağlıdır; düğüm, onu kilitleyen fd açık kaldığı sürece yaşar.
 */
#ifndef FILELOCK_H
#define FILELOCK_H

#include <stdint.h>
#include "vfs.h"

#define FILELOCK_END 0xFFFFFFFFFFFFFFFFull            /* dosyanın sonuna kadar */
enum { FILELOCK_READ, FILELOCK_WRITE, FILELOCK_NONE };      /* Linux'un F_RDLCK, F_WRLCK, F_UNLCK'i */

/* Sahip: işlem (fcntl; işlem dosyanın herhangi bir fd'sini kapatınca düşer) ya da açık dosya (flock; son kopyasıyla düşer) */
#define FILELOCK_PROC(pid) ((uint32_t)(pid) << 1 | 1u)
#define FILELOCK_OPEN(kfd) ((uint32_t)(kfd) << 1)

/* whole: flock(2)'nin kilitleri; fcntl'ninkilerle birbirini görmez. 0 | -EAGAIN (başkasında) | -ENOLCK | -ENOMEM */
int  filelock_set(const vfs_node_t *node, int whole, uint32_t owner, int type, uint64_t first, uint64_t last);
/* Aynısı, kilit boşalana dek uyur; fd'yi çağıran açık tutmalıdır (held_fd). Sinyal: -EINTR */
int  filelock_wait(const vfs_node_t *node, int whole, uint32_t owner, int type, uint64_t first, uint64_t last);

typedef struct { int type; uint32_t owner; uint64_t first, last; } filelock_t;
int  filelock_test(const vfs_node_t *node, uint32_t owner, filelock_t *l);      /* 1: engelleyen var, l odur */
void filelock_drop(const vfs_node_t *node, uint32_t owner);
uint32_t filelock_count(void);

#endif /* FILELOCK_H */
