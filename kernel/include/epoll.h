/* =============================================================================
 * ZeruX OS — epoll ve eventfd
 * File: kernel/include/epoll.h
 * =============================================================================
 */
#ifndef EPOLL_H
#define EPOLL_H

#include "vfs.h"
#include "zerux/abi.h"

int32_t epoll_open(void);                                /* kernel fd | -errno */
int32_t eventfd_open(uint64_t count, uint32_t flags);    /* ZX_EFD_*; kernel fd | -errno */
int     epoll_is(const vfs_node_t *n);
int     epoll_ctl(vfs_node_t *ep, int op, int32_t fd, int32_t kfd, uint32_t events, uint64_t data);
/* Hazır olanları yazar, beklemez: sayı. Kesmeler kapalı çağrılır */
int     epoll_collect(vfs_node_t *ep, struct zx_epoll_event *out, uint32_t max);
void    epoll_forget(int32_t kfd);                       /* açık dosya son kez kapandı: izlemelerden çıkar */

#endif /* EPOLL_H */
