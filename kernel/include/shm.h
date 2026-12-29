/* =============================================================================
 * ZeruX OS — Paylaşılan bellek dosyası (memfd)
 * File: kernel/include/shm.h
 * =============================================================================
 */
#ifndef SHM_H
#define SHM_H

#include "vfs.h"

int32_t   shm_create(void);                              /* boş, okunur ve yazılır -> kernel fd | -errno */
int       shm_resize(vfs_node_t *n, uint32_t bytes);     /* büyüyen yer sıfırdır; 0 | -errno */
int       shm_is(const vfs_node_t *n);
/* Dosyanın sayfası; yoksa sıfırlı ayrılır. Kesmeler kapalı çağrılır. adres | 0: dosyanın dışında ya da RAM yok */
uintptr_t shm_frame(vfs_node_t *n, uint32_t page);

#endif /* SHM_H */
