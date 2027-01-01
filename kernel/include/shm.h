/* =============================================================================
 * ZeruX OS — Paylaşılan bellek dosyası (memfd)
 * File: kernel/include/shm.h
 * =============================================================================
 */
#ifndef SHM_H
#define SHM_H

#include "vfs.h"

vfs_node_t *shm_new(void);                /* fd'siz; ops->close ile bırakılır. NULL: bellek yok */
/* Birden çok fd'nin ve /dev/shm'deki adın paylaştığı dosya: her sahip ops->close ile bırakır */
void      shm_ref(vfs_node_t *n);
typedef struct { uint32_t files, pages, max; } shm_quota_t;      /* ortak sayfa payı; files: payı kullanan dosya */
void      shm_set_quota(vfs_node_t *n, shm_quota_t *q);          /* boş dosyaya; q son dosya kapanana dek durmalı */
int32_t   shm_create(void);                              /* boş, okunur ve yazılır -> kernel fd | -errno */
int       shm_resize(vfs_node_t *n, uint32_t bytes);     /* büyüyen yer sıfırdır; 0 | -errno */
int       shm_is(const vfs_node_t *n);
/* Dosyanın sayfası; yoksa sıfırlı ayrılır. Kesmeler kapalı çağrılır. adres | 0: dosyanın dışında ya da RAM yok */
uintptr_t shm_frame(vfs_node_t *n, uint32_t page);

#endif /* SHM_H */
