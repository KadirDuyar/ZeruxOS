/* =============================================================================
 * ZeruX OS — Linux programlarının soket çağrıları
 * File: kernel/arch/x86_64/linux_socket.c
 * =============================================================================
 * Yerel soketler kernel/net/unix.c'ye, TCP ve UDP (yalnızca IPv4) kernel/net/socket.c'ye gider.
 *
 * Beklerken programın tamponu tutulmaz: her deneme beklemeden yapılır, olmazsa görev uyur ve baştan
 * bakar. O sırada başka bir thread belleği kaldırabilir ya da fd'yi kapatabilir.
 * =============================================================================
 */
#include "linux_abi.h"
#include "events.h"
#include "fcntl.h"
#include "kheap.h"
#include "net.h"
#include "security.h"
#include "socket.h"
#include "tcp.h"
#include "udp.h"
#include "unix.h"
#include "vfs.h"

#define ENOTSOCK        88
#define EAFNOSUPPORT    97
#define AF_UNIX         1
#define MSG_NOSIGNAL    0x4000u
#define MSG_CLOEXEC     0x40000000u
#define PARTS           64u                  /* bir denemede işlenen iovec; akışta kalanı sonraki tur gönderir */
#define CONTROL         16u                  /* cmsghdr */

typedef struct { uint64_t name; uint32_t name_len, pad; uint64_t iov, count, ctl, ctl_len; uint32_t flags, pad2; } msghdr_t;
typedef struct { uint64_t len; int32_t level, type; } cmsghdr_t;
_Static_assert(sizeof(msghdr_t) == 56 && sizeof(cmsghdr_t) == CONTROL, "struct msghdr");

typedef struct { msghdr_t h; int single; uint64_t one[2]; } message_t;      /* single: iovec yerine one (adres, boy) */

static process_t *proc(void) { return task_get_current()->proc; }

/* ── Hangi soket ────────────────────────────────────────────────────────── */

typedef struct { int32_t kfd; int type, id; } sock_t;            /* id < 0: yerel soket, değilse TCP/UDP tablosundaki yeri */

static int sock_of(uintptr_t fd, sock_t *s) {
    s->kfd = proc_fd(proc(), fd);
    if (s->kfd == TASK_FD_FREE) return -ZX_EBADF;
    if (s->kfd < 0) return -ENOTSOCK;
    s->id = -1;
    s->type = unix_type(s->kfd);
    if (s->type < 0 && (s->id = socket_index(s->kfd, &s->type)) < 0) return -ENOTSOCK;
    return 0;
}

int linux_is_socket(uintptr_t fd) { sock_t s; return sock_of(fd, &s) == 0; }

static int nonblocking(const sock_t *s) { return vfs_get_node(s->kfd)->nonblock; }

/* ── Adresler ───────────────────────────────────────────────────────────── */

/* sockaddr_un -> kernel'in adı: soyut ad olduğu gibi, yol çalışma klasörüne göre tam. 0 | -errno */
static int unix_address(uintptr_t from, uint32_t len, int binding, char name[UNIX_NAME_MAX], uint32_t *name_len) {
    struct { uint16_t family; char path[UNIX_NAME_MAX + 1]; } a = { 0 };
    *name_len = 0;
    if (len < 2 || len > 2 + UNIX_NAME_MAX) return -ZX_EINVAL;
    if (linux_get(&a, from, len) < 0) return -ZX_EFAULT;
    if (a.family == 0 && !binding) return 0;                     /* AF_UNSPEC: bağı çöz */
    if (a.family != AF_UNIX) return binding ? -ZX_EINVAL : -ZX_EPROTOTYPE;
    len -= 2;
    if (!len) return -ZX_EINVAL;
    char full[sizeof(LINUX_ROOT) + ZX_PATH_MAX] = LINUX_ROOT, *path = full + sizeof(LINUX_ROOT) - 1;
    if (a.path[0]) {
        int r = vfs_path_normalize(linux_cwd(), a.path, path, ZX_PATH_MAX);
        if (r >= 0) r = sec_check_path(full, binding);
        if (r < 0) return r;
        len = kstrlen(path);
        if (len > UNIX_NAME_MAX) return -ZX_ENAMETOOLONG;
        struct zx_stat st;
        if (binding && syscall_stat(full, &st) == 0) return -ZX_EADDRINUSE;
    } else path = a.path;
    for (uint32_t i = 0; i < len; i++) name[i] = path[i];
    *name_len = len;
    return 0;
}

static int inet_address(uintptr_t from, uint32_t len, struct sockaddr_in *a) {
    if (len < sizeof(*a)) return -ZX_EINVAL;
    if (linux_get(a, from, sizeof(*a)) < 0) return -ZX_EFAULT;
    return a->sin_family == AF_INET ? 0 : -EAFNOSUPPORT;
}

/* Adresi sığdığı kadar yazar; *ulen gerçek boydur */
static int give_address(uintptr_t to, uint32_t room, uintptr_t ulen, const void *a, uint32_t len) {
    if (to && linux_put(to, a, len < room ? len : room) < 0) return -ZX_EFAULT;
    return ulen ? linux_put(ulen, &len, 4) : 0;
}

typedef struct { uint16_t family; char path[UNIX_NAME_MAX + 1]; } __attribute__((aligned(4))) sockaddr_un_t;

/* Yolun sonuna '\0' eklenir, Linux gibi. Adresin boyu */
static uint32_t unix_out(sockaddr_un_t *a, const char *name, uint32_t len) {
    *a = (sockaddr_un_t){ .family = AF_UNIX };
    for (uint32_t i = 0; i < len; i++) a->path[i] = name[i];
    return 2 + len + (len && name[0]);
}

static struct sockaddr_in inet_out(uint32_t ip, uint16_t port) {
    return (struct sockaddr_in){ .sin_family = AF_INET, .sin_port = htons(port), .sin_addr = htonl(ip) };
}

static intptr_t address_of(uintptr_t fd, int peer, uintptr_t to, uintptr_t ulen) {
    sock_t s;
    uint32_t room, len;
    int r = sock_of(fd, &s);
    if (r < 0) return r;
    if (linux_get(&room, ulen, 4) < 0) return -ZX_EFAULT;
    if (room > 0x7FFFFFFFu) return -ZX_EINVAL;
    if (s.id < 0) {
        char name[UNIX_NAME_MAX];
        sockaddr_un_t a;
        if ((r = unix_name(s.kfd, peer, name)) < 0) return r;
        len = unix_out(&a, name, (uint32_t)r);
        return give_address(to, room, ulen, &a, len);
    }
    uint32_t ip = 0;
    uint16_t port = 0, mine = 0;
    if (s.type == SOCK_STREAM) { mine = tcp_local_port(s.id); tcp_get_peer(s.id, &ip, &port); }
    else udp_sock_info(s.id, &mine, &ip, &port);
    if (peer && !port) return -ZX_ENOTCONN;
    struct sockaddr_in a = peer ? inet_out(ip, port) : inet_out(port ? net_source_ip(ip) : 0, mine);      /* bağlanmamış: 0.0.0.0 */
    return give_address(to, room, ulen, &a, sizeof(a));
}

/* ── Gönderme ───────────────────────────────────────────────────────────── */

/* İlk skip bayttan sonraki en çok PARTS parça. Toplam bayt | -errno */
static int64_t load_parts(const message_t *m, uint64_t skip, int receiving, unix_iov_t out[PARTS], uint32_t *count, int *more) {
    uint64_t total = 0;
    *count = 0;
    *more = 0;
    uint64_t all = m->single ? 1 : m->h.count;
    if (all > 1024) return -ZX_EMSGSIZE;
    for (uint64_t i = 0; i < all; i++) {
        uint64_t v[2] = { m->one[0], m->one[1] };
        if (!m->single && linux_get(v, m->h.iov + i * sizeof(v), sizeof(v)) < 0) return -ZX_EFAULT;
        if (skip >= v[1]) { skip -= v[1]; continue; }
        uint64_t at = v[0] + skip, len = v[1] - skip;
        skip = 0;
        if (*count == PARTS || total == 0x40000000u) { *more = 1; break; }
        if (len > 0x40000000u - total) len = 0x40000000u - total;
        if (!syscall_user_ok(at, len, receiving)) return -ZX_EFAULT;
        out[(*count)++] = (unix_iov_t){ (void *)at, (uint32_t)len };
        total += len;
    }
    return (int64_t)total;
}

/* Denetim bilgisindeki açık dosyalar: SCM_RIGHTS. Sayısı | -errno */
static int sent_files(const msghdr_t *m, int32_t fds[UNIX_MSG_FDS]) {
    uint32_t n = 0;
    for (uint64_t at = 0; m->ctl && at + CONTROL <= m->ctl_len; ) {
        cmsghdr_t c;
        if (linux_get(&c, m->ctl + at, sizeof(c)) < 0) return -ZX_EFAULT;
        if (c.len < CONTROL || c.len > m->ctl_len - at || c.level != 1) return -ZX_EINVAL;
        if (c.type == 1) {
            for (uint64_t k = CONTROL; k + 4 <= c.len; k += 4) {
                int32_t fd;
                if (n == UNIX_MSG_FDS) return -ZX_EINVAL;
                if (linux_get(&fd, m->ctl + at + k, 4) < 0) return -ZX_EFAULT;
                fds[n] = fd < 0 ? TASK_FD_FREE : proc_fd(proc(), (uint32_t)fd);
                if (fds[n++] < 0) return -ZX_EBADF;              /* kapalı ya da konsol */
            }
        } else if (c.type != 2) return -ZX_EINVAL;               /* 2: SCM_CREDENTIALS; kimliği kernel yazar */
        at += (c.len + 7) & ~7ull;
    }
    return (int)n;
}

static int32_t inet_failed(const sock_t *s, int32_t otherwise) {
    int e = s->type == SOCK_STREAM ? tcp_take_error(s->id) : 0;
    return e ? -e : otherwise;
}

static int32_t inet_send(const sock_t *s, const unix_iov_t *v, uint32_t count, uint32_t total, const struct sockaddr_in *to) {
    int32_t done = 0;
    if (s->type == SOCK_STREAM) {
        for (uint32_t i = 0; i < count; i++) {
            int32_t r = tcp_send(s->id, v[i].base, v[i].len, O_NONBLOCK);
            if (r < 0) return done ? done : r == -1 ? inet_failed(s, -ZX_EPIPE) : r;
            done += r;
            if ((uint32_t)r < v[i].len) break;
        }
        return done;
    }
    if (total > ZX_UDP_MAX) return -ZX_EMSGSIZE;
    uint8_t packet[ZX_UDP_MAX];
    for (uint32_t i = 0; i < count; done += (int32_t)v[i++].len) kmemcpy(packet + done, v[i].base, v[i].len);
    return udp_sock_send(s->id, packet, total, to ? ntohl(to->sin_addr) : 0, to ? ntohs(to->sin_port) : 0);
}

static intptr_t send_message(uintptr_t fd, const message_t *msg, uint32_t flags) {
    const msghdr_t *m = &msg->h;
    intptr_t done = 0;
    for (;;) {
        sock_t s;
        unix_iov_t v[PARTS];
        int32_t fds[UNIX_MSG_FDS];
        uint32_t count;
        int more, r = sock_of(fd, &s);
        if (r < 0) return done ? done : r;
        int64_t total = load_parts(msg, (uint64_t)done, 0, v, &count, &more);
        if (total < 0) return done ? done : total;
        if (more && s.type != SOCK_STREAM) return -ZX_EMSGSIZE;
        if (s.id < 0) {
            unix_msg_t u = { .iov = v, .iovcnt = count, .fds = fds };
            if (!done && (r = sent_files(m, fds)) < 0) return r;
            u.nfds = done ? 0 : (uint32_t)r;
            if (m->name && s.type == SOCK_DGRAM && (r = unix_address(m->name, m->name_len, 0, u.name, &u.name_len)) < 0) return r;
            r = unix_sendmsg(s.kfd, &u, UNIX_MSG_DONTWAIT);
        } else {
            struct sockaddr_in to;
            int named = m->name && s.type == SOCK_DGRAM;
            if (named && (r = inet_address(m->name, m->name_len, &to)) < 0) return r;
            r = inet_send(&s, v, count, (uint32_t)total, named ? &to : NULL);
        }
        if (r >= 0) {
            done += r;
            if (s.type != SOCK_STREAM || (r == total && !more)) return done;
            if (r == total) continue;
        } else if (r != -ZX_EAGAIN) {
            if (r == -ZX_EPIPE && !done && !(flags & MSG_NOSIGNAL)) linux_signal_pipe();
            return done ? done : r;
        }
        if (nonblocking(&s) || (flags & UNIX_MSG_DONTWAIT)) return done ? done : r < 0 ? r : done;
        if (poll_wait(1000) < 0) return done ? done : -ZX_EINTR;
    }
}

/* ── Alma ───────────────────────────────────────────────────────────────── */

static int32_t inet_receive(const sock_t *s, const unix_iov_t *v, uint32_t count, uint32_t flags, struct sockaddr_in *from) {
    int32_t done = 0;
    if (s->type == SOCK_STREAM) {
        for (uint32_t i = 0; i < count; i++) {
            int32_t r = tcp_recv(s->id, v[i].base, v[i].len, O_NONBLOCK | (flags & UNIX_MSG_PEEK ? TCP_PEEK : 0));
            if (r <= 0) return done ? done : r == 0 || r == -1 ? inet_failed(s, r ? -ZX_ENOTCONN : 0) : r;
            done += r;
            if ((uint32_t)r < v[i].len || (flags & UNIX_MSG_PEEK)) break;
        }
        return done;
    }
    if (flags & UNIX_MSG_PEEK) return -ZX_EOPNOTSUPP;
    uint8_t packet[ZX_UDP_MAX];
    uint32_t ip = 0;
    uint16_t port = 0;
    int32_t n = udp_sock_recv(s->id, packet, sizeof(packet), &ip, &port, false);
    if (n < 0) return n;
    *from = inet_out(ip, port);
    for (uint32_t i = 0; i < count && done < n; i++) {
        uint32_t part = (uint32_t)(n - done) < v[i].len ? (uint32_t)(n - done) : v[i].len;
        kmemcpy(v[i].base, packet + done, part);
        done += (int32_t)part;
    }
    return done;
}

/* Denetim bilgisini yazar: istenmişse gönderenin kimliği, sonra gelen açık dosyalar. m->ctl_len yazılan boydur */
#define CRED_SPACE 32u                       /* cmsghdr, üç sayı ve hizalama */
static void give_control(msghdr_t *m, const unix_cred_t *from, const int32_t *fds, uint32_t n, uint32_t flags) {
    uint64_t room = m->ctl ? m->ctl_len : 0, at = 0;
    uint32_t done = 0;
    if (from) {
        struct { cmsghdr_t c; uint32_t pid, uid, gid, pad; } cred = { { CRED_SPACE - 4, 1, 2 }, from->pid, LINUX_UID, LINUX_UID, 0 };
        if (room >= CRED_SPACE - 4 && linux_put(m->ctl, &cred, CRED_SPACE - 4) == 0) at = room < CRED_SPACE ? room : CRED_SPACE;
        else m->flags |= UNIX_MSG_CTRUNC;
    }
    for (uint32_t i = 0; i < n; i++) {
        int fd = syscall_fd_give(fds[i], flags & MSG_CLOEXEC ? ZX_O_CLOEXEC : 0);
        if (fd < 0) m->flags |= UNIX_MSG_CTRUNC;
        else if (linux_put(m->ctl + at + CONTROL + done * 4, &fd, 4) == 0) done++;
    }
    cmsghdr_t c = { .len = CONTROL + done * 4, .level = 1, .type = 1 };
    if (done && linux_put(m->ctl + at, &c, sizeof(c)) == 0) at += (c.len + 7) & ~7ull;
    m->ctl_len = at < room ? at : room;
}

/* Gönderenin adresi m->name'e yazılır, m->name_len gerçek boyu olur */
static intptr_t receive_message(uintptr_t fd, message_t *msg, uint32_t flags) {
    msghdr_t *m = &msg->h;
    intptr_t done = 0;
    const uint32_t pass = flags & (UNIX_MSG_PEEK | UNIX_MSG_TRUNC);
    m->flags = flags & MSG_CLOEXEC;
    for (;;) {
        sock_t s;
        unix_iov_t v[PARTS];
        int32_t fds[UNIX_MSG_FDS];
        uint32_t count, room = m->name_len;
        int more, r = sock_of(fd, &s);
        if (r < 0) return done ? done : r;
        int64_t total = load_parts(msg, (uint64_t)done, 1, v, &count, &more);
        if (total < 0) return done ? done : total;
        if (m->name && !syscall_user_ok(m->name, room ? room : 1, 1)) return -ZX_EFAULT;
        int cred = s.id < 0 && unix_pass_cred(s.kfd, -1) > 0;
        uint32_t lead = CONTROL + (cred ? CRED_SPACE : 0);
        uint64_t space = m->ctl && m->ctl_len > lead ? (m->ctl_len - lead) / 4 : 0;
        if (space > UNIX_MSG_FDS) space = UNIX_MSG_FDS;
        if (space && !syscall_user_ok(m->ctl, lead + space * 4, 1)) return -ZX_EFAULT;
        unix_cred_t from_cred = { 0 };
        uint32_t got_fds = 0;
        if (s.id < 0) {
            unix_msg_t u = { .iov = v, .iovcnt = count, .fds = fds, .nfds = (uint32_t)space };
            r = unix_recvmsg(s.kfd, &u, UNIX_MSG_DONTWAIT | pass);
            if (r >= 0) {
                sockaddr_un_t a;
                m->flags |= u.flags;
                got_fds = u.nfds;
                from_cred = u.from;
                uint32_t len = u.name_len ? unix_out(&a, u.name, u.name_len) : 0;
                if (m->name && len) linux_put(m->name, &a, len < room ? len : room);
                m->name_len = len;
            }
        } else {
            struct sockaddr_in from = { 0 };
            r = inet_receive(&s, v, count, flags, &from);
            if (r >= 0) {
                uint32_t len = s.type == SOCK_DGRAM ? sizeof(from) : 0;
                if (m->name && len) linux_put(m->name, &from, len < room ? len : room);
                m->name_len = len;
            }
        }
        if (r >= 0) {
            done += r;
            cred = cred && from_cred.pid;
            if (got_fds || cred) { give_control(m, cred ? &from_cred : NULL, fds, got_fds, flags); return done; }
            int again = (flags & UNIX_MSG_WAITALL) && s.type == SOCK_STREAM && !(flags & UNIX_MSG_PEEK) && r && (r < total || more);
            if (!again) { m->ctl_len = 0; return done; }
            if (r == total) continue;
        } else if (r != -ZX_EAGAIN) return done ? done : r;
        if (nonblocking(&s) || (flags & UNIX_MSG_DONTWAIT)) { if (done) m->ctl_len = 0; return done ? done : r; }
        if (poll_wait(1000) < 0) return done ? done : -ZX_EINTR;
    }
}

intptr_t linux_socket_rw(uintptr_t fd, uintptr_t iov, uintptr_t count, int write) {
    message_t m = { .h = { .iov = iov, .count = count } };
    return write ? send_message(fd, &m, 0) : receive_message(fd, &m, 0);
}

intptr_t linux_socket_rw1(uintptr_t fd, uintptr_t buf, uintptr_t len, int write) {
    message_t m = { .single = 1, .one = { buf, len } };
    return write ? send_message(fd, &m, 0) : receive_message(fd, &m, 0);
}

int linux_socket_waiting(uintptr_t fd) {
    sock_t s;
    int r = sock_of(fd, &s);
    if (r < 0) return r;
    if (s.id < 0) return -ZX_EOPNOTSUPP;
    return s.type == SOCK_STREAM ? tcp_waiting(s.id) : udp_sock_waiting(s.id);
}

static intptr_t message_call(uintptr_t fd, uintptr_t uheader, uint32_t flags, int write) {
    message_t m = { 0 };
    if (linux_get(&m.h, uheader, sizeof(m.h)) < 0) return -ZX_EFAULT;
    if (!write && !syscall_user_ok(uheader, sizeof(m.h), 1)) return -ZX_EFAULT;
    intptr_t r = write ? send_message(fd, &m, flags) : receive_message(fd, &m, flags);
    if (r >= 0 && !write) linux_put(uheader, &m.h, sizeof(m.h));
    return r;
}

/* sendmmsg: glibc'nin ad çözücüsü iki sorguyu birden yollar. Gönderilen mesaj sayısı */
static intptr_t send_many(uintptr_t fd, uintptr_t vec, uint32_t count, uint32_t flags) {
    enum { ENTRY = sizeof(msghdr_t) + 8 };
    uint32_t i = 0;
    for (; i < count && i < 1024; i++) {
        intptr_t r = message_call(fd, vec + i * ENTRY, flags, 1);
        uint32_t len = (uint32_t)r;
        if (r >= 0) r = linux_put(vec + i * ENTRY + sizeof(msghdr_t), &len, 4);
        if (r < 0) return i ? (intptr_t)i : r;
    }
    return (intptr_t)i;
}

static intptr_t receive_from(const registers_t *r) {
    message_t m = { .h = { .name = r->r8 }, .single = 1, .one = { r->rsi, r->rdx } };
    if (r->r8 && linux_get(&m.h.name_len, r->r9, 4) < 0) return -ZX_EFAULT;
    if (r->r8 && m.h.name_len > 0x7FFFFFFFu) return -ZX_EINVAL;
    intptr_t n = receive_message(r->rdi, &m, (uint32_t)r->r10);
    if (n >= 0 && r->r8) linux_put(r->r9, &m.h.name_len, 4);
    return n;
}

/* ── Kurma ve bağlanma ──────────────────────────────────────────────────── */

static uint32_t new_flags(uint32_t type) { return type & LINUX_CLOEXEC ? ZX_O_CLOEXEC : 0; }

static intptr_t create(uint32_t family, uint32_t type, uint32_t protocol) {
    uint32_t kind = type & 0xF, wait = type & LINUX_NONBLOCK ? ZX_O_NONBLOCK : 0;
    if (type & ~(0xFu | LINUX_NONBLOCK | LINUX_CLOEXEC)) return -ZX_EINVAL;
    int32_t kfd;
    if (family == AF_UNIX) {
        if (protocol > 1) return -ZX_EPROTONOSUPPORT;
        kfd = unix_socket((int)(kind | wait));
    } else if (family == AF_INET) {
        if (!(kind == SOCK_STREAM && (protocol == 0 || protocol == 6)) && !(kind == SOCK_DGRAM && (protocol == 0 || protocol == 17))) return -ZX_EPROTONOSUPPORT;
        kfd = socket(AF_INET, (int)(kind | wait), 0);
        if (kfd == -1) kfd = -ZX_ENFILE;
    } else return -EAFNOSUPPORT;
    return kfd < 0 ? kfd : syscall_fd_give(kfd, new_flags(type));
}

static intptr_t create_pair(uint32_t family, uint32_t type, uint32_t protocol, uintptr_t to) {
    int32_t kfd[2], fd[2];
    if (family != AF_UNIX) return family == AF_INET ? -ZX_EOPNOTSUPP : -EAFNOSUPPORT;
    if ((type & ~(0xFu | LINUX_NONBLOCK | LINUX_CLOEXEC)) || protocol > 1) return -ZX_EINVAL;
    if (!syscall_user_ok(to, sizeof(fd), 1)) return -ZX_EFAULT;
    int r = unix_socketpair((int)((type & 0xF) | (type & LINUX_NONBLOCK ? ZX_O_NONBLOCK : 0)), kfd);
    if (r < 0) return r;
    fd[0] = syscall_fd_give(kfd[0], new_flags(type));
    if (fd[0] < 0) { vfs_close(kfd[1]); return fd[0]; }
    fd[1] = syscall_fd_give(kfd[1], new_flags(type));
    if (fd[1] < 0) { syscall_native(SYS_CLOSE, (uintptr_t)fd[0], 0, 0); return fd[1]; }
    return linux_put(to, fd, sizeof(fd));
}

static intptr_t bind_to(uintptr_t fd, uintptr_t addr, uint32_t len) {
    sock_t s;
    int r = sock_of(fd, &s);
    if (r < 0) return r;
    if (s.id < 0) {
        char name[UNIX_NAME_MAX];
        uint32_t n;
        r = unix_address(addr, len, 1, name, &n);
        return r < 0 ? r : unix_bind(s.kfd, name, n);
    }
    struct sockaddr_in a;
    if ((r = inet_address(addr, len, &a)) < 0) return r;
    if (a.sin_port && (r = sec_check_port(ntohs(a.sin_port))) < 0) return r;
    return s.type == SOCK_DGRAM ? udp_sock_bind(s.id, ntohs(a.sin_port)) : a.sin_port ? tcp_bind(s.id, ntohs(a.sin_port)) : 0;
}

static intptr_t connect_to(uintptr_t fd, uintptr_t addr, uint32_t len) {
    task_t *t = task_get_current();
    sock_t s;
    int r = sock_of(fd, &s);
    if (r < 0) return r;
    if (s.id < 0) {
        char name[UNIX_NAME_MAX];
        uint32_t n;
        if ((r = unix_address(addr, len, 0, name, &n)) < 0) return r;
        if (vfs_fd_ref(s.kfd) >= 0) t->held_fd = s.kfd + 1;      /* karşının kuyruğu doluysa uyur */
        r = unix_connect(s.kfd, name, n);
        task_drop_held(t);
        return r;
    }
    struct sockaddr_in a;
    if ((r = inet_address(addr, len, &a)) < 0) return r;
    uint32_t ip = ntohl(a.sin_addr) ? ntohl(a.sin_addr) : 0x7F000001u;
    if (s.type == SOCK_DGRAM) return udp_sock_connect(s.id, ip, ntohs(a.sin_port));
    r = tcp_connect_start(s.id, ip, ntohs(a.sin_port));
    while (r == -ZX_EINPROGRESS && !nonblocking(&s)) {
        int ready = tcp_poll(s.id, POLLOUT);
        if (ready) return inet_failed(&s, ready & POLLHUP ? -ZX_ECONNREFUSED : 0);
        if (poll_wait(1000) < 0) return -ZX_EINTR;
        if (sock_of(fd, &s) < 0) return -ZX_EBADF;
    }
    return r == -1 ? -ZX_EINVAL : r;
}

static intptr_t accept_from(uintptr_t fd, uintptr_t addr, uintptr_t ulen, uint32_t flags) {
    sock_t s;
    int r;
    uint32_t room = 0;
    if (flags & ~(LINUX_NONBLOCK | LINUX_CLOEXEC)) return -ZX_EINVAL;
    if (addr && (linux_get(&room, ulen, 4) < 0 || !syscall_user_ok(ulen, 4, 1))) return -ZX_EFAULT;
    for (;;) {
        if ((r = sock_of(fd, &s)) < 0) return r;
        if (s.type == SOCK_DGRAM) return -ZX_EOPNOTSUPP;
        if (syscall_poll_one((int32_t)fd, ZX_POLLIN)) break;
        if (nonblocking(&s)) return -ZX_EAGAIN;
        if (poll_wait(1000) < 0) return -ZX_EINTR;
    }
    int32_t kfd;
    if (s.id < 0) {
        sockaddr_un_t a;
        char name[UNIX_NAME_MAX];
        kfd = unix_accept(s.kfd, flags & LINUX_NONBLOCK ? ZX_O_NONBLOCK : 0);
        if (kfd < 0) return kfd;
        int n = unix_name(kfd, 1, name);
        uint32_t len = unix_out(&a, name, n > 0 ? (uint32_t)n : 0);
        r = addr ? give_address(addr, room, ulen, &a, len) : 0;
    } else {
        struct sockaddr_in a = { 0 };
        uint32_t len = sizeof(a);
        kfd = accept(s.kfd, (struct sockaddr *)&a, &len);
        if (kfd < 0) return kfd == -1 ? -ZX_EINVAL : kfd;
        if (flags & LINUX_NONBLOCK) vfs_fd_set_flags(kfd, ZX_O_NONBLOCK);
        r = addr ? give_address(addr, room, ulen, &a, sizeof(a)) : 0;
    }
    if (r < 0) { vfs_close(kfd); return r; }
    return syscall_fd_give(kfd, new_flags(flags));
}

/* ── Seçenekler ─────────────────────────────────────────────────────────── */

/* Davranışı zaten böyle olanlar ya da yalnızca hız ipucu olanlar kabul edilir, ötekiler -ENOPROTOOPT */
static intptr_t set_option(uintptr_t fd, uint32_t level, uint32_t name, uintptr_t from, uint32_t len) {
    sock_t s;
    int32_t value;
    int r = sock_of(fd, &s);
    if (r < 0) return r;
    if (len < 4) return -ZX_EINVAL;
    if (linux_get(&value, from, 4) < 0) return -ZX_EFAULT;
    if (level == 1) switch (name) {
        case 2: case 7: case 8: case 9: case 12: return 0;      /* REUSEADDR, SNDBUF, RCVBUF, KEEPALIVE, PRIORITY */
        case 16: if (s.id >= 0) break; unix_pass_cred(s.kfd, value != 0); return 0;      /* PASSCRED */
        case 13: return value ? -ZX_ENOPROTOOPT : 0;             /* LINGER: kapatmak beklemez */
    }
    if (level == 6 && s.id >= 0 && s.type == SOCK_STREAM) switch (name) {
        case 1: case 4: case 5: case 6: return 0;                /* NODELAY: küçük veri zaten bekletilmez; KEEPIDLE, KEEPINTVL, KEEPCNT */
    }
    if (level == 0 && s.id >= 0) switch (name) {
        case 1: case 10: return 0;                               /* TOS, MTU_DISCOVER */
        case 11: return 0;                                       /* RECVERR: ICMP hatası hiç bildirilmez, hata kuyruğu hep boştur. glibc'nin ad çözücüsü onsuz başlamaz */
    }
    return -ZX_ENOPROTOOPT;
}

static intptr_t get_option(uintptr_t fd, uint32_t level, uint32_t name, uintptr_t to, uintptr_t ulen) {
    sock_t s;
    uint32_t room;
    int32_t v[3], r = sock_of(fd, &s);
    uint32_t len = 4;
    if (r < 0) return r;
    if (linux_get(&room, ulen, 4) < 0 || !syscall_user_ok(ulen, 4, 1)) return -ZX_EFAULT;
    if (room > 0x7FFFFFFFu) return -ZX_EINVAL;
    if (room && !syscall_user_ok(to, room < sizeof(v) ? room : sizeof(v), 1)) return -ZX_EFAULT;      /* SO_ERROR okununca silinir */
    if (level == 6 && name == 1 && s.id >= 0) v[0] = 1;
    else if (level != 1) return -ZX_ENOPROTOOPT;
    else switch (name) {
        case 3:  v[0] = s.type; break;
        case 4:  v[0] = s.id < 0 ? unix_error(s.kfd) : inet_failed(&s, 0); if (v[0] < 0) v[0] = -v[0]; break;
        case 7: case 8: v[0] = s.id < 0 ? (int32_t)UNIX_BUF : name == 8 ? (int32_t)tcp_rx_size() : TCP_TX_BUF_SIZE; break;
        case 16: if (s.id >= 0) return -ZX_ENOPROTOOPT; v[0] = unix_pass_cred(s.kfd, -1); break;
        case 17: {
            unix_cred_t c;
            if (s.id >= 0) return -ZX_ENOPROTOOPT;
            if ((r = unix_peer_cred(s.kfd, &c)) < 0) return r;
            v[0] = (int32_t)c.pid;
            v[1] = v[2] = LINUX_UID;
            len = 12;
            break;
        }
        case 38: v[0] = s.id < 0 ? 0 : s.type == SOCK_STREAM ? 6 : 17; break;
        case 39: v[0] = s.id < 0 ? AF_UNIX : AF_INET; break;
        default: return -ZX_ENOPROTOOPT;
    }
    if (len > room) len = room;
    return (len && linux_put(to, v, len) < 0) || linux_put(ulen, &len, 4) < 0 ? -ZX_EFAULT : 0;
}

/* ── Dağıtım ────────────────────────────────────────────────────────────── */

intptr_t linux_socket_call(uint32_t n, const registers_t *r) {
    uintptr_t fd = r->rdi, b = r->rsi, c = r->rdx;
    sock_t s;
    int e;
    switch (n) {
        case 41: return create((uint32_t)fd, (uint32_t)b, (uint32_t)c);
        case 42: return connect_to(fd, b, (uint32_t)c);
        case 43: return accept_from(fd, b, c, 0);
        case 44: {
            message_t m = { .h = { .name = r->r8, .name_len = (uint32_t)r->r9 }, .single = 1, .one = { b, c } };
            return send_message(fd, &m, (uint32_t)r->r10);
        }
        case 45: return receive_from(r);
        case 46: return message_call(fd, b, (uint32_t)c, 1);
        case 47: return message_call(fd, b, (uint32_t)c, 0);
        case 48:
            if ((e = sock_of(fd, &s)) < 0) return e;
            return s.id < 0 ? unix_shutdown(s.kfd, (int)b) : -ZX_EOPNOTSUPP;      /* TCP'nin tek yönünü kapatmak henüz yok */
        case 49: return bind_to(fd, b, (uint32_t)c);
        case 50:
            if ((e = sock_of(fd, &s)) < 0) return e;
            if (s.id < 0) return unix_listen(s.kfd, (int)b);
            if (s.type != SOCK_STREAM) return -ZX_EOPNOTSUPP;
            if (!tcp_local_port(s.id)) return -ZX_EACCES;                          /* port seçilmemiş */
            return tcp_listen(s.id, (int)b) < 0 ? -ZX_EINVAL : 0;
        case 51: return address_of(fd, 0, b, c);
        case 52: return address_of(fd, 1, b, c);
        case 53: return create_pair((uint32_t)fd, (uint32_t)b, (uint32_t)c, r->r10);
        case 54: return set_option(fd, (uint32_t)b, (uint32_t)c, r->r10, (uint32_t)r->r8);
        case 55: return get_option(fd, (uint32_t)b, (uint32_t)c, r->r10, r->r8);
        case 288: return accept_from(fd, b, c, (uint32_t)r->r10);
        default: return send_many(fd, b, (uint32_t)c, (uint32_t)r->r10);         /* 307 */
    }
}
