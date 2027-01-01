/* =============================================================================
 * ZeruX OS - POSIX-like Socket API Wrapper
 * File: kernel/include/socket.h
 * =============================================================================
 */

#ifndef SOCKET_H
#define SOCKET_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define AF_INET     2
#define SOCK_STREAM 1
#define SOCK_DGRAM  2
#define SOCK_SEQPACKET 5            /* yalnızca yerel soketler (unix.h) */

/* Generic socket address structure */
struct sockaddr {
    uint16_t sa_family;
    char     sa_data[14];
};

/* IPv4 socket address structure */
struct sockaddr_in {
    uint16_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    char     sin_zero[8];
};

/* BSD Socket Abstraction */
struct socket;

struct sock_ops {
    int (*bind)(struct socket *sock, const struct sockaddr *addr, uint32_t addrlen);
    int (*listen)(struct socket *sock, int backlog);
    int (*accept)(struct socket *sock, struct socket *newsock, struct sockaddr *addr, uint32_t *addrlen);
    int (*connect)(struct socket *sock, const struct sockaddr *addr, uint32_t addrlen);
    int (*sendmsg)(struct socket *sock, const void *buf, size_t len, int flags);
    int (*recvmsg)(struct socket *sock, void *buf, size_t len, int flags);
    int (*poll)(struct socket *sock, short events);
    uint32_t (*pulse)(struct socket *sock, short events);      /* bkz. vfs_node_ops_t.pulse */
    int (*close)(struct socket *sock);
};

struct socket {
    int state;
    short type;
    struct sock_ops *ops;
    void *sk; /* Protocol specific socket (e.g. tcp_socket_t) */
    void *file; /* pointer to vfs_node */
};

/* fd bir soketse protokol tablosundaki sırası, değilse -1. type: SOCK_STREAM | SOCK_DGRAM */
int socket_index(int fd, int *type);
int socket_error(int sockfd);       /* bekleyen hata (errno) ve sıfırlar | 0 | -errno */

int socket(int domain, int type, int protocol);
int bind(int sockfd, const struct sockaddr *addr, uint32_t addrlen);
int listen(int sockfd, int backlog);
int accept(int sockfd, struct sockaddr *addr, uint32_t *addrlen);
int connect(int sockfd, const struct sockaddr *addr, uint32_t addrlen);
int close(int sockfd);

/* Yalnızca SOCK_DGRAM. Adresler makine bayt sırasında; ip = port = 0: connect() adresi */
int sendto(int sockfd, const void *buf, size_t len, uint32_t ip, uint16_t port);
int recvfrom(int sockfd, void *buf, size_t len, uint32_t *ip, uint16_t *port, bool wait);

#endif /* SOCKET_H */
