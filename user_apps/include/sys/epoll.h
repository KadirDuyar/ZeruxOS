#ifndef _USER_SYS_EPOLL_H
#define _USER_SYS_EPOLL_H

#include <stdint.h>
#include <zerux/abi.h>

#define EPOLL_CTL_ADD ZX_EPOLL_CTL_ADD
#define EPOLL_CTL_DEL ZX_EPOLL_CTL_DEL
#define EPOLL_CTL_MOD ZX_EPOLL_CTL_MOD

#define EPOLLIN      ZX_EPOLLIN
#define EPOLLPRI     ZX_EPOLLPRI
#define EPOLLOUT     ZX_EPOLLOUT
#define EPOLLERR     ZX_EPOLLERR
#define EPOLLHUP     ZX_EPOLLHUP
#define EPOLLRDHUP   ZX_EPOLLRDHUP
#define EPOLLONESHOT ZX_EPOLLONESHOT
#define EPOLLET      ZX_EPOLLET

typedef union epoll_data { void *ptr; int fd; uint32_t u32; uint64_t u64; } epoll_data_t;
struct epoll_event { uint32_t events; epoll_data_t data; } __attribute__((packed));   /* struct zx_epoll_event ile aynı */

#define EPOLL_CLOEXEC ZX_O_CLOEXEC

int epoll_create1(int flags);                             /* flags: 0 | EPOLL_CLOEXEC */
int epoll_ctl(int epfd, int op, int fd, struct epoll_event *ev);
int epoll_wait(int epfd, struct epoll_event *evs, int max, int timeout_ms);     /* <0: süresiz */

#endif
