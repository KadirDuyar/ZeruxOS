#ifndef _USER_POLL_H
#define _USER_POLL_H

#include <stdint.h>
#include <zerux/abi.h>

#define POLLIN   ZX_POLLIN
#define POLLOUT  ZX_POLLOUT
#define POLLERR  ZX_POLLERR
#define POLLHUP  ZX_POLLHUP
#define POLLNVAL ZX_POLLNVAL

/* Düzen struct zx_pollfd ile aynıdır */
struct pollfd {
    int32_t fd;
    int16_t events;
    int16_t revents;
};

/* timeout_ms: 0 = hemen dön, -1 = süresiz bekle. Dönüş: hazır fd sayısı, hata -1. */
int poll(struct pollfd *fds, unsigned int nfds, int timeout_ms);

#endif
