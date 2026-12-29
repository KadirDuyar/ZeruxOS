/* =============================================================================
 * ZeruX OS - POSIX-like Socket API Wrapper Implementation
 * File: kernel/net/socket.c
 * =============================================================================
 */

#include "socket.h"
#include "tcp.h"
#include "udp.h"
#include "fcntl.h"
#include "cpu.h"
#include "zerux/abi.h"
#include "net.h"
#include "vfs.h"
#include "poll.h"
#include "kheap.h"
#include "security.h"

#define MAX_BSD_SOCKETS 64
static struct socket g_sockets[MAX_BSD_SOCKETS];
static char g_owner[MAX_BSD_SOCKETS][ZX_USER_MAX];   /* açan kullanıcı (sec_quota_take) */

/* Allocate a BSD socket structure */
static struct socket* alloc_socket(void) {
    uint32_t fl = irq_save();
    for (int i = 0; i < MAX_BSD_SOCKETS; i++) {
        if (g_sockets[i].state == 0) {
            if (!sec_quota_take(g_owner[i], g_owner[0], ZX_USER_MAX, MAX_BSD_SOCKETS, SEC_USER_SOCKETS, SEC_ALL_SOCKETS)) break;
            g_sockets[i].state = 1; /* Allocated */
            g_sockets[i].ops = NULL;
            g_sockets[i].sk = NULL;
            g_sockets[i].file = NULL;
            irq_restore(fl);
            return &g_sockets[i];
        }
    }
    irq_restore(fl);
    return NULL;
}

static void free_socket(struct socket *sock) {
    if (sock) {
        g_owner[sock - g_sockets][0] = '\0';
        sock->state = 0;
        sock->sk = NULL;
        sock->ops = NULL;
        sock->file = NULL;
    }
}

static int no_wait(const struct socket *sock) { return sock->file && ((const vfs_node_t *)sock->file)->nonblock ? O_NONBLOCK : 0; }

/* =============================================================================
 * VFS Operations for Sockets
 * ============================================================================= */
static int32_t socket_vfs_read(struct vfs_node *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)offset;
    struct socket *sock = (struct socket*)node->device_data;
    if (!sock || !sock->ops || !sock->ops->recvmsg) return -1;
    return sock->ops->recvmsg(sock, buffer, size, no_wait(sock));
}

static int32_t socket_vfs_write(struct vfs_node *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    (void)offset;
    struct socket *sock = (struct socket*)node->device_data;
    if (!sock || !sock->ops || !sock->ops->sendmsg) return -1;
    return sock->ops->sendmsg(sock, buffer, size, no_wait(sock));
}

static void socket_vfs_close(struct vfs_node *node) {
    struct socket *sock = (struct socket*)node->device_data;
    if (sock) {
        if (sock->ops && sock->ops->close) {
            sock->ops->close(sock);
        }
        free_socket(sock);
    }
    kfree(node);
}

static int socket_vfs_poll(struct vfs_node *node, short events) {
    struct socket *sock = (struct socket*)node->device_data;
    if (!sock || !sock->ops || !sock->ops->poll) return 0; // or POLLERR
    return sock->ops->poll(sock, events);
}

static uint32_t socket_vfs_pulse(struct vfs_node *node, short events) {
    struct socket *sock = (struct socket *)node->device_data;
    return sock && sock->ops && sock->ops->pulse ? sock->ops->pulse(sock, events) : 0;
}

static vfs_node_ops_t g_socket_ops = {
    .pulse = socket_vfs_pulse,
    .read = socket_vfs_read,
    .write = socket_vfs_write,
    .open = NULL,
    .close = socket_vfs_close,
    .readdir = NULL,
    .finddir = NULL,
    .poll = socket_vfs_poll
};

/* =============================================================================
 * TCP Protocol Socket Ops
 * ============================================================================= */
static int tcp_sock_bind(struct socket *sock, const struct sockaddr *addr, uint32_t addrlen) {
    if (addrlen < sizeof(struct sockaddr_in)) return -1;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;
    int tcp_id = (int)(uintptr_t)sock->sk;
    return tcp_bind(tcp_id, ntohs(sin->sin_port));
}

static int tcp_sock_listen(struct socket *sock, int backlog) {
    int tcp_id = (int)(uintptr_t)sock->sk;
    return tcp_listen(tcp_id, backlog);
}

static int tcp_sock_accept(struct socket *sock, struct socket *newsock, struct sockaddr *addr, uint32_t *addrlen) {
    int tcp_id = (int)(uintptr_t)sock->sk;
    if (no_wait(sock) && tcp_poll(tcp_id, POLLIN) == 0) return -ZX_EAGAIN;
    int child = tcp_accept(tcp_id);
    if (child < 0) return -1;
    
    newsock->sk = (void*)(uintptr_t)child;
    
    if (addr && addrlen && *addrlen >= sizeof(struct sockaddr_in)) {
        struct sockaddr_in *sin = (struct sockaddr_in *)addr;
        uint32_t ip; uint16_t port;
        tcp_get_peer(child, &ip, &port);
        if (ip == g_local_ip) ip = 0x7F000001u;     /* bu makineden: her zaman 127.0.0.1 */
        sin->sin_family = AF_INET;
        sin->sin_port   = htons(port);
        sin->sin_addr   = htonl(ip);
        for (uint32_t i = 0; i < sizeof(sin->sin_zero); i++) sin->sin_zero[i] = 0;
        *addrlen = sizeof(struct sockaddr_in);
    }
    return child;
}

static int tcp_sock_connect(struct socket *sock, const struct sockaddr *addr, uint32_t addrlen) {
    if (addrlen < sizeof(struct sockaddr_in)) return -1;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;
    int tcp_id = (int)(uintptr_t)sock->sk;
    return (no_wait(sock) ? tcp_connect_start : tcp_connect)(tcp_id, ntohl(sin->sin_addr), ntohs(sin->sin_port));
}

static int tcp_sock_sendmsg(struct socket *sock, const void *buf, size_t len, int flags) {
    int tcp_id = (int)(uintptr_t)sock->sk;
    return tcp_send(tcp_id, buf, (uint32_t)len, flags);
}

static int tcp_sock_recvmsg(struct socket *sock, void *buf, size_t len, int flags) {
    int tcp_id = (int)(uintptr_t)sock->sk;
    return tcp_recv(tcp_id, buf, (uint32_t)len, flags);
}

static int tcp_sock_poll(struct socket *sock, short events) {
    int tcp_id = (int)(uintptr_t)sock->sk;
    return tcp_poll(tcp_id, events);
}

static uint32_t tcp_sock_pulse(struct socket *sock, short events) { return tcp_pulse((int)(uintptr_t)sock->sk, events); }

static int tcp_sock_close(struct socket *sock) {
    int tcp_id = (int)(uintptr_t)sock->sk;
    tcp_close(tcp_id);
    return 0;
}

struct sock_ops g_tcp_sock_ops = {
    .bind = tcp_sock_bind,
    .listen = tcp_sock_listen,
    .accept = tcp_sock_accept,
    .connect = tcp_sock_connect,
    .sendmsg = tcp_sock_sendmsg,
    .recvmsg = tcp_sock_recvmsg,
    .poll = tcp_sock_poll,
    .pulse = tcp_sock_pulse,
    .close = tcp_sock_close
};

/* =============================================================================
 * UDP Protocol Socket Ops
 * ============================================================================= */
static int udp_id(struct socket *sock) { return (int)(uintptr_t)sock->sk; }

static int udp_op_bind(struct socket *sock, const struct sockaddr *addr, uint32_t addrlen) {
    if (addrlen < sizeof(struct sockaddr_in)) return -ZX_EINVAL;
    return udp_sock_bind(udp_id(sock), ntohs(((const struct sockaddr_in *)addr)->sin_port));
}

static int udp_op_connect(struct socket *sock, const struct sockaddr *addr, uint32_t addrlen) {
    if (addrlen < sizeof(struct sockaddr_in)) return -ZX_EINVAL;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;
    return udp_sock_connect(udp_id(sock), ntohl(sin->sin_addr), ntohs(sin->sin_port));
}

static int udp_op_sendmsg(struct socket *sock, const void *buf, size_t len, int flags) {
    (void)flags;
    return udp_sock_send(udp_id(sock), buf, (uint32_t)len, 0, 0);
}

static int udp_op_recvmsg(struct socket *sock, void *buf, size_t len, int flags) {
    return udp_sock_recv(udp_id(sock), buf, (uint32_t)len, NULL, NULL, !(flags & O_NONBLOCK));
}

static int udp_op_poll(struct socket *sock, short events) { return udp_sock_poll(udp_id(sock), events); }
static uint32_t udp_op_pulse(struct socket *sock, short events) { return udp_sock_pulse(udp_id(sock), events); }
static int udp_op_close(struct socket *sock) { udp_sock_close(udp_id(sock)); return 0; }

static struct sock_ops g_udp_sock_ops = {
    .bind    = udp_op_bind,
    .connect = udp_op_connect,
    .sendmsg = udp_op_sendmsg,
    .recvmsg = udp_op_recvmsg,
    .poll    = udp_op_poll,
    .pulse   = udp_op_pulse,
    .close   = udp_op_close
};

/* =============================================================================
 * BSD Socket API
 * ============================================================================= */
int socket(int domain, int type, int protocol) {
    (void)protocol;
    uint32_t flags = ZX_O_RDWR | ((uint32_t)type & O_NONBLOCK);
    type &= ~O_NONBLOCK;
    if (domain != AF_INET || (type != SOCK_STREAM && type != SOCK_DGRAM)) return -1;

    struct socket *sock = alloc_socket();
    if (!sock) return -1;

    int id = (type == SOCK_STREAM) ? tcp_socket_open() : udp_sock_open();
    if (id < 0) {
        free_socket(sock);
        return -1;
    }
    sock->type = type;
    sock->ops = (type == SOCK_STREAM) ? &g_tcp_sock_ops : &g_udp_sock_ops;
    sock->sk = (void*)(uintptr_t)id;
    
    vfs_node_t *node = (vfs_node_t *)kmalloc(sizeof(vfs_node_t));
    if (!node) {
        sock->ops->close(sock);
        free_socket(sock);
        return -1;
    }
    
    /* Zero out node memory and set name safely */
    uint8_t *node_ptr = (uint8_t*)node;
    for(uint32_t i=0; i<sizeof(vfs_node_t); i++) node_ptr[i] = 0;
    
    const char *s_name = "socket";
    for (int i = 0; s_name[i]; i++) node->name[i] = s_name[i];
    
    node->flags = 0;
    node->device_data = sock; /* Link VFS to BSD socket */
    node->ops = &g_socket_ops;
    
    sock->file = node;
    
    int fd = vfs_alloc_fd(node, flags);
    if (fd < 0) {
        sock->ops->close(sock);
        free_socket(sock);
        kfree(node);
        return -1;
    }
    
    return fd;
}

int bind(int sockfd, const struct sockaddr *addr, uint32_t addrlen) {
    vfs_node_t *node = vfs_get_node(sockfd);
    if (!node || node->ops != &g_socket_ops) return -1;
    struct socket *sock = (struct socket*)node->device_data;
    if (!sock || !sock->ops || !sock->ops->bind) return -1;
    return sock->ops->bind(sock, addr, addrlen);
}

int listen(int sockfd, int backlog) {
    vfs_node_t *node = vfs_get_node(sockfd);
    if (!node || node->ops != &g_socket_ops) return -1;
    struct socket *sock = (struct socket*)node->device_data;
    if (!sock || !sock->ops || !sock->ops->listen) return -1;
    return sock->ops->listen(sock, backlog);
}

int accept(int sockfd, struct sockaddr *addr, uint32_t *addrlen) {
    vfs_node_t *node = vfs_get_node(sockfd);
    if (!node || node->ops != &g_socket_ops) return -1;
    struct socket *sock = (struct socket*)node->device_data;
    if (!sock || !sock->ops || !sock->ops->accept) return -1;
    
    struct socket *newsock = alloc_socket();
    if (!newsock) return -1;
    newsock->type = sock->type;
    newsock->ops = sock->ops;
    
    int ret = sock->ops->accept(sock, newsock, addr, addrlen);
    if (ret < 0) {
        free_socket(newsock);
        return ret;
    }
    
    vfs_node_t *cnode = (vfs_node_t *)kmalloc(sizeof(vfs_node_t));
    if (!cnode) {
        if (newsock->ops->close) newsock->ops->close(newsock);
        free_socket(newsock);
        return -1;
    }
    
    uint8_t *cnode_ptr = (uint8_t*)cnode;
    for(uint32_t i=0; i<sizeof(vfs_node_t); i++) cnode_ptr[i] = 0;
    
    const char *c_name = "socket_child";
    for (int i=0; c_name[i]; i++) cnode->name[i] = c_name[i];
    
    cnode->ops = &g_socket_ops;
    cnode->device_data = newsock;
    newsock->file = cnode;
    
    int cfd = vfs_alloc_fd(cnode, ZX_O_RDWR);
    if (cfd < 0) {
        if (newsock->ops->close) newsock->ops->close(newsock);
        free_socket(newsock);
        kfree(cnode);
        return -1;
    }
    
    return cfd;
}

int connect(int sockfd, const struct sockaddr *addr, uint32_t addrlen) {
    vfs_node_t *node = vfs_get_node(sockfd);
    if (!node || node->ops != &g_socket_ops) return -1;
    struct socket *sock = (struct socket*)node->device_data;
    if (!sock || !sock->ops || !sock->ops->connect) return -1;
    return sock->ops->connect(sock, addr, addrlen);
}


/* UDP soketi | NULL */
static struct socket *dgram_socket(int sockfd) {
    vfs_node_t *node = vfs_get_node(sockfd);
    if (!node || node->ops != &g_socket_ops) return NULL;
    struct socket *sock = (struct socket*)node->device_data;
    return (sock && sock->type == SOCK_DGRAM) ? sock : NULL;
}

int sendto(int sockfd, const void *buf, size_t len, uint32_t ip, uint16_t port) {
    struct socket *sock = dgram_socket(sockfd);
    return sock ? udp_sock_send(udp_id(sock), buf, (uint32_t)len, ip, port) : -ZX_EOPNOTSUPP;
}

int recvfrom(int sockfd, void *buf, size_t len, uint32_t *ip, uint16_t *port, bool wait) {
    struct socket *sock = dgram_socket(sockfd);
    return sock ? udp_sock_recv(udp_id(sock), buf, (uint32_t)len, ip, port, wait && !no_wait(sock)) : -ZX_EOPNOTSUPP;
}

int socket_error(int sockfd) {
    int type, id = socket_index(sockfd, &type);
    return id < 0 ? -ZX_EOPNOTSUPP : type == SOCK_STREAM ? tcp_take_error(id) : 0;
}

int close(int sockfd) {
    vfs_close(sockfd);
    return 0;
}

int socket_index(int fd, int *type) {
    vfs_node_t *node = fd >= 0 ? vfs_get_node(fd) : NULL;
    const struct socket *sock = node && node->ops == &g_socket_ops ? (const struct socket *)node->device_data : NULL;
    if (!sock) return -1;
    *type = sock->type;
    return (int)(uintptr_t)sock->sk;
}
