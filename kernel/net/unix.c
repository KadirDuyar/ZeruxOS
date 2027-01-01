/* =============================================================================
 * ZeruX OS — Yerel (AF_UNIX) soketler
 * File: kernel/net/unix.c
 * =============================================================================
 * Gönderilen veri alıcının kuyruğuna mesaj olarak girer. STREAM okurken mesaj sınırına bakmaz,
 * ötekilerde her okuma bir mesajdır. Yer bekleyen gönderen alıcının room kuyruğunda uyur.
 *
 * Mesajdaki açık dosyanın referansı (vfs_fd_ref) mesajındır. Kendi kuyruğunda duran bir soketi
 * kimse kapatamaz; collect() böyle halkaları bulup kuyruklarını boşaltır.
 *
 * Bekleyen görev öldürülebilir: uyurken bellek ya da referans tutulmaz, uyanınca her şeye
 * yeniden bakılır. Her şey kesmeler kapalıyken yapılır.
 * =============================================================================
 */
#include "unix.h"
#include "cpu.h"
#include "kheap.h"
#include "libc.h"
#include "poll.h"
#include "security.h"
#include "task.h"
#include "vfs.h"
#include "wait.h"

#define STREAM_PART  16384u                  /* STREAM'de bir mesajın verisi */
#define STREAM_MIN   4096u                   /* bu kadar yer açılmadan (ya da kalan sığmadan) yazılmaz */
#define USER_BYTES   (8u * 1024 * 1024)      /* bir kullanıcının soketlerinde bekleyen toplam veri */

typedef struct umsg {
    struct umsg *next;
    uint32_t     len, off;                   /* off: STREAM'de okunan kısım */
    uint32_t     nfds, name_len, charge;
    unix_cred_t  from;
    int32_t     *fds;                        /* üçü de bu ayırmanın devamında */
    char        *name;
    uint8_t     *data;
} umsg_t;

enum { ST_NEW, ST_LISTEN, ST_CONN };

typedef struct usock {
    vfs_node_t        node;                  /* ilk alan */
    int               type, state, err;
    uint32_t          slot;
    int32_t           fd;                    /* -1: henüz accept edilmedi */
    uint8_t           shut_rd, shut_wr;
    uint8_t           linked;                /* adı tabloda bulunur */
    uint8_t           gone;                  /* DGRAM: bağlı olduğu soket kapandı */
    uint8_t           mark;                  /* collect() */
    uint8_t           pass_cred;             /* SO_PASSCRED: alınan mesajda gönderenin kimliği de istenir */
    uint32_t          inflight;              /* mesajlarda bekleyen referans sayısı */
    uint32_t          out_seq;               /* karşı uç değiştikçe de artan yazma sayacı (pulse) */
    struct usock     *peer;                  /* STREAM, SEQPACKET: karşılıklı. DGRAM: tek yönlü */
    struct usock     *conn, *next;           /* dinleyende: accept bekleyenler (next ile bağlı) */
    struct usock     *todo;                  /* collect(): bakılacaklar */
    uint32_t          pending, backlog;
    umsg_t           *head, *tail;
    uint32_t          used;
    wait_queue_head_t readers, room;
    uint32_t          name_len;
    char              name[UNIX_NAME_MAX];
    unix_cred_t       me, cred;              /* listen() anındaki kendisi; karşı uç */
} usock_t;

static struct { char owner[ZX_USER_MAX]; usock_t *s; } g_slots[UNIX_MAX];
static uint32_t g_inflight, g_bytes;
static umsg_t  *g_drop;                      /* dosyaları kapatılacak mesajlar */
static vfs_node_ops_t g_ops;

/* Bütün beklemeler buradan geçer: 0 | -errno */
static int sleep_on(wait_queue_head_t *q) {
    return wait_event_signal(q, WAIT_FOREVER) < 0 ? -ZX_EINTR : 0;
}

static void copy(void *dst, const void *src, uint32_t len) {
    uintptr_t n = len;
    __asm__ volatile ("rep movsb" : "+D"(dst), "+S"(src), "+c"(n) : : "memory");
}

static usock_t *from_fd(int32_t fd) {
    vfs_node_t *n = vfs_get_node(fd);
    return n && n->ops == &g_ops ? (usock_t *)n : NULL;
}

static int not_unix(int32_t fd) { return vfs_get_node(fd) ? -ZX_EOPNOTSUPP : -ZX_EBADF; }

static unix_cred_t self(void) {
    const process_t *p = task_get_current()->proc;
    unix_cred_t c = { .pid = p->pid };
    copy(c.user, p->user, sizeof(c.user));
    return c;
}

/* ── Açma, kapatma ──────────────────────────────────────────────────────── */

static int sock_new(int type, usock_t **out) {
    uint32_t i = 0;
    while (i < UNIX_MAX && g_slots[i].s) i++;
    if (i == UNIX_MAX) return -ZX_ENFILE;
    usock_t *s = kzalloc(sizeof(*s));
    if (!s) return -ZX_ENOMEM;
    if (!sec_quota_take(g_slots[i].owner, g_slots[0].owner, sizeof(g_slots[0]), UNIX_MAX, SEC_USER_UNIX, SEC_ALL_UNIX)) {
        kfree(s);
        return -ZX_ENFILE;
    }
    s->node = (vfs_node_t){ .name = "unix", .ops = &g_ops };
    s->type = type;
    s->slot = i;
    s->fd = -1;
    g_slots[i].s = s;
    *out = s;
    return 0;
}

static void link_peers(usock_t *a, usock_t *b) {
    a->peer = b;
    b->peer = a;
    a->state = b->state = ST_CONN;
    a->out_seq++;
    b->out_seq++;
}

static void unlink_peer(usock_t *s) {
    if (!s->peer) return;
    s->out_seq += s->peer->room.seq + 1;
    s->peer = NULL;
}

static void inflight(int32_t fd, int d) {
    usock_t *s = from_fd(fd);
    if (!s) return;
    s->inflight += (uint32_t)d;
    g_inflight += (uint32_t)d;
}

/* Okunmamış mesajlar g_drop'a geçer */
static void purge(usock_t *s) {
    umsg_t *q;
    while ((q = s->head)) {
        s->head = q->next;
        for (uint32_t i = 0; i < q->nfds; i++) inflight(q->fds[i], -1);
        q->next = g_drop;
        g_drop = q;
    }
    g_bytes -= s->used;
    s->used = 0;
}

/* Kapatılan dosya da dolu kuyruklu bir soket olabilir: o da g_drop'a ekler, iç içe girilmez */
static void drain(void) {
    static int busy;
    if (busy) return;
    busy = 1;
    umsg_t *q;
    while ((q = g_drop)) {
        g_drop = q->next;
        for (uint32_t i = 0; i < q->nfds; i++) vfs_close(q->fds[i]);
        kfree(q);
    }
    busy = 0;
}

static void release(usock_t *s) {
    usock_t *c, *p = s->peer;
    int reset = s->head || s->fd < 0;
    g_slots[s->slot].s = NULL;
    g_slots[s->slot].owner[0] = '\0';
    purge(s);
    while ((c = s->conn)) {                                  /* bunların kendi bekleyeni yoktur */
        s->conn = c->next;
        release(c);
    }
    if (s->type == SOCK_DGRAM) {
        for (uint32_t i = 0; i < UNIX_MAX; i++) {
            usock_t *u = g_slots[i].s;
            if (!u || u->peer != s) continue;
            unlink_peer(u);
            u->gone = 1;
        }
    } else if (p) {
        unlink_peer(p);
        p->shut_rd = p->shut_wr = 1;
        if (reset) p->err = ZX_ECONNRESET;
        wake_up_all(&p->readers);
    }
    wake_up_all(&s->room);
    kfree(s);
}

/* ── Halkalar ───────────────────────────────────────────────────────────── */

static void mark(usock_t *s, usock_t **todo) {
    if (!s || s->mark) return;
    s->mark = 1;
    s->todo = *todo;
    *todo = s;
}

/* Bütün referansları mesajlarda olan ve tutulan hiçbir soketin kuyruğundan ulaşılamayan soketler boşaltılır */
static void collect(void) {
    usock_t *s, *todo = NULL;
    int suspect = 0;
    if (!g_inflight) return;
    for (uint32_t i = 0; i < UNIX_MAX; i++) {
        if (!(s = g_slots[i].s)) continue;
        s->mark = 0;
        if (s->fd < 0) continue;
        if (vfs_fd_refs(s->fd) > s->inflight) mark(s, &todo);
        else suspect = 1;
    }
    if (!suspect) return;
    while ((s = todo)) {
        todo = s->todo;
        for (umsg_t *q = s->head; q; q = q->next)
            for (uint32_t i = 0; i < q->nfds; i++) mark(from_fd(q->fds[i]), &todo);
        for (usock_t *c = s->conn; c; c = c->next) mark(c, &todo);
    }
    for (uint32_t i = 0; i < UNIX_MAX; i++) if ((s = g_slots[i].s) && !s->mark) purge(s);
    drain();
}

static void u_close(vfs_node_t *n) {
    uint32_t fl = irq_save();
    release((usock_t *)n);                                   /* vfs_close() bundan sonra node'a dokunmaz */
    drain();
    collect();
    irq_restore(fl);
}

/* ── Adlar ──────────────────────────────────────────────────────────────── */

/* Adın kullanılacak uzunluğu | -errno */
static int name_check(const char *name, uint32_t len) {
    if (!name || !len || len > UNIX_NAME_MAX) return -ZX_EINVAL;
    if (!name[0]) return (int)len;
    if (name[0] != '/') return -ZX_EINVAL;
    uint32_t n = 0;
    while (n < len && name[n]) n++;
    return (int)n;
}

static usock_t *find(const char *name, uint32_t len) {
    for (uint32_t i = 0; i < UNIX_MAX; i++) {
        usock_t *s = g_slots[i].s;
        if (!s || !s->linked || s->name_len != len) continue;
        uint32_t k = 0;
        while (k < len && s->name[k] == name[k]) k++;
        if (k == len) return s;
    }
    return NULL;
}

static int lookup(const char *name, uint32_t len, int type, usock_t **out) {
    int n = name_check(name, len);
    if (n < 0) return n;
    *out = find(name, (uint32_t)n);
    if (!*out) return name[0] ? -ZX_ENOENT : -ZX_ECONNREFUSED;
    return (*out)->type == type ? 0 : -ZX_EPROTOTYPE;
}

/* ── Gönderme ───────────────────────────────────────────────────────────── */

static uint64_t iov_total(const unix_msg_t *m) {
    uint64_t n = 0;
    for (uint32_t i = 0; i < m->iovcnt; i++) n += m->iov[i].len;
    return n;
}

/* m'nin tamponlarında at'ten başlayan n bayt ile buf arasında kopyalar */
static void iov_copy(const unix_msg_t *m, uint32_t at, uint8_t *buf, uint32_t n, int to_iov) {
    for (uint32_t i = 0; n; i++) {
        uint32_t len = m->iov[i].len;
        if (at >= len) { at -= len; continue; }
        uint8_t *p = (uint8_t *)m->iov[i].base + at;
        len = len - at < n ? len - at : n;
        if (to_iov) copy(p, buf, len); else copy(buf, p, len);
        buf += len;
        n -= len;
        at = 0;
    }
}

static int over_budget(const usock_t *s, uint32_t add) {
    const char *me = g_slots[s->slot].owner;
    uint32_t sum = add;
    if (!*me || g_bytes + add <= USER_BYTES) return 0;
    for (uint32_t i = 0; i < UNIX_MAX; i++)
        if (g_slots[i].s && !kstrcmp(g_slots[i].owner, me)) sum += g_slots[i].s->used;
    return sum > USER_BYTES;
}

static int target(usock_t *s, const unix_msg_t *m, usock_t **to) {
    if (s->type != SOCK_DGRAM) {
        if (s->state != ST_CONN) return -ZX_ENOTCONN;
        *to = s->peer;
        return s->shut_wr || !s->peer ? -ZX_EPIPE : 0;
    }
    if (s->shut_wr) return -ZX_EPIPE;
    *to = s->peer;
    if (m->name_len) {
        int r = lookup(m->name, m->name_len, SOCK_DGRAM, to);
        if (r < 0) return r;
    }
    if (!*to) {
        int r = s->gone ? -ZX_ECONNREFUSED : -ZX_ENOTCONN;
        s->gone = 0;
        return r;
    }
    if ((*to)->peer && (*to)->peer != s) return -ZX_EPERM;
    return (*to)->shut_rd ? -ZX_EPIPE : 0;
}

/* part baytlık mesajı to'nun kuyruğuna koyar; yer olduğu sınanmıştır */
static int enqueue(usock_t *s, usock_t *to, const unix_msg_t *m, uint32_t at, uint32_t part, uint32_t nfds) {
    uint32_t name_len = s->type == SOCK_DGRAM ? s->name_len : 0;
    uint32_t size = (uint32_t)sizeof(umsg_t) + nfds * 4 + name_len + part;
    for (uint32_t i = 0; i < nfds; i++) if (!vfs_get_node(m->fds[i])) return -ZX_EBADF;
    umsg_t *q = over_budget(to, size) ? NULL : kmalloc(size);
    if (!q) return -ZX_ENOMEM;
    *q = (umsg_t){ .len = part, .nfds = nfds, .name_len = name_len, .charge = size, .from = self() };
    q->fds = (int32_t *)(q + 1);
    q->name = (char *)(q->fds + nfds);
    q->data = (uint8_t *)q->name + name_len;
    copy(q->name, s->name, name_len);
    iov_copy(m, at, q->data, part, 0);
    for (uint32_t i = 0; i < nfds; i++) {
        q->fds[i] = vfs_fd_ref(m->fds[i]);
        inflight(q->fds[i], 1);
    }
    if (to->head) to->tail->next = q; else to->head = q;
    to->tail = q;
    to->used += size;
    g_bytes += size;
    wake_up_all(&to->readers);
    return 0;
}

static int32_t send_nl(usock_t *s, const unix_msg_t *m, uint32_t flags) {
    int stream = s->type == SOCK_STREAM, r;
    uint64_t all = iov_total(m);
    uint32_t nfds = m->nfds, done = 0;
    if (nfds > UNIX_MSG_FDS) return -ZX_EINVAL;
    if (!stream && all > UNIX_MSG_MAX) return -ZX_EMSGSIZE;
    uint32_t total = all > 0x7FFFFFFFu ? 0x7FFFFFFFu : (uint32_t)all;
    for (;;) {
        usock_t *to;
        if ((r = target(s, m, &to)) < 0) break;
        if (stream && !total) return 0;
        uint32_t part = total - done, room = UNIX_BUF - to->used;
        uint32_t extra = (uint32_t)sizeof(umsg_t) + nfds * 4 + (s->type == SOCK_DGRAM ? s->name_len : 0);
        uint32_t need = extra + (stream && part > STREAM_MIN ? STREAM_MIN : part);
        if (room < need) {
            r = -ZX_EAGAIN;
            if (s->node.nonblock || (flags & UNIX_MSG_DONTWAIT) || (r = sleep_on(&to->room)) < 0) break;
            continue;
        }
        if (stream && part > STREAM_PART) part = STREAM_PART;
        if (part > room - extra) part = room - extra;
        if ((r = enqueue(s, to, m, done, part, nfds)) < 0) break;
        done += part;
        nfds = 0;
        if (done == total) return (int32_t)done;
    }
    return done ? (int32_t)done : r;
}

int32_t unix_sendmsg(int32_t fd, const unix_msg_t *m, uint32_t flags) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int32_t r = s ? send_nl(s, m, flags) : not_unix(fd);
    irq_restore(fl);
    return r;
}

/* ── Alma ───────────────────────────────────────────────────────────────── */

static int take_error(usock_t *s) { int e = s->err; s->err = 0; return e; }

static void pop(usock_t *s) {
    umsg_t *q = s->head;
    s->head = q->next;
    s->used -= q->charge;
    g_bytes -= q->charge;
    kfree(q);
    wake_up_all(&s->room);
}

/* q'nun dosyaları m'ye geçer; sığmayanlar kapatılır */
static void take_fds(umsg_t *q, unix_msg_t *m, uint32_t cap, int peek) {
    uint32_t all = q->nfds, n = all < cap ? all : cap;
    if (n < all) m->flags |= UNIX_MSG_CTRUNC;
    m->nfds = n;
    for (uint32_t i = 0; i < n; i++) m->fds[i] = peek ? vfs_fd_ref(q->fds[i]) : q->fds[i];
    if (peek) return;
    q->nfds = 0;
    for (uint32_t i = 0; i < all; i++) inflight(q->fds[i], -1);
    for (uint32_t i = n; i < all; i++) vfs_close(q->fds[i]);
}

/* Kuyrukta mesaj olana dek bekler: 1 | 0: gelmeyecek | -errno */
static int wait_msg(usock_t *s, uint32_t flags) {
    while (!s->head) {
        int r;
        if (s->err) return -take_error(s);
        if (s->type != SOCK_DGRAM && s->state != ST_CONN) return -ZX_ENOTCONN;
        if (s->shut_rd) return 0;
        if (s->node.nonblock || (flags & UNIX_MSG_DONTWAIT)) return -ZX_EAGAIN;
        if ((r = sleep_on(&s->readers)) < 0) return r;
    }
    return 1;
}

static int32_t recv_nl(usock_t *s, unix_msg_t *m, uint32_t flags) {
    uint64_t all = iov_total(m);
    uint32_t want = all > 0x7FFFFFFFu ? 0x7FFFFFFFu : (uint32_t)all, cap = m->nfds, got = 0;
    int peek = (flags & UNIX_MSG_PEEK) != 0, stream = s->type == SOCK_STREAM;
    m->nfds = m->flags = m->name_len = 0;
    if (stream && !want) return 0;
    int r = wait_msg(s, flags);
    if (r <= 0) return r;
    umsg_t *q = s->head;
    m->from = q->from;

    if (!stream) {
        uint32_t len = q->len, n = len < want ? len : want;
        iov_copy(m, 0, q->data, n, 1);
        m->name_len = q->name_len;
        copy(m->name, q->name, q->name_len);
        if (n < len) m->flags |= UNIX_MSG_TRUNC;
        take_fds(q, m, cap, peek);
        if (!peek) pop(s);
        return (int32_t)(flags & UNIX_MSG_TRUNC ? len : n);
    }

    for (;;) {
        uint32_t left = q->len - q->off, n = left < want - got ? left : want - got;
        int had_fds = q->nfds != 0;
        umsg_t *next = q->next;
        iov_copy(m, got, q->data + q->off, n, 1);
        got += n;
        if (had_fds) take_fds(q, m, cap, peek);
        if (!peek) {
            q->off += n;
            if (n == left) pop(s);
        }
        if (had_fds || got == want) break;                   /* dosyalar ait oldukları veriyle birlikte döner */
        if (!next && (flags & UNIX_MSG_WAITALL) && !peek) {
            if ((r = wait_msg(s, flags)) > 0) next = s->head;
            else if (r == -ZX_ECONNRESET) s->err = ZX_ECONNRESET;      /* eldeki veri döner, hatayı sonraki okuma alır */
        }
        if (!next || (next->from.pid != m->from.pid && !(flags & UNIX_MSG_WAITALL))) break;   /* from okunanın hepsini göndermiş olsun */
        q = next;
    }
    return (int32_t)got;
}

int32_t unix_recvmsg(int32_t fd, unix_msg_t *m, uint32_t flags) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int32_t r = s ? recv_nl(s, m, flags) : not_unix(fd);
    irq_restore(fl);
    return r;
}

/* ── VFS ────────────────────────────────────────────────────────────────── */

static int32_t u_read(vfs_node_t *n, uint32_t off, uint32_t size, uint8_t *buf) {
    (void)off;
    if (!size) return 0;
    unix_iov_t iov = { buf, size };
    unix_msg_t m = { .iov = &iov, .iovcnt = 1 };
    uint32_t fl = irq_save();
    int32_t r = recv_nl((usock_t *)n, &m, 0);
    irq_restore(fl);
    return r;
}

static int32_t u_write(vfs_node_t *n, uint32_t off, uint32_t size, const uint8_t *buf) {
    (void)off;
    unix_iov_t iov = { (void *)(uintptr_t)buf, size };
    unix_msg_t m = { .iov = &iov, .iovcnt = 1 };
    uint32_t fl = irq_save();
    int32_t r = send_nl((usock_t *)n, &m, 0);
    irq_restore(fl);
    return r;
}

static int u_poll(vfs_node_t *n, short events) {
    const usock_t *s = (const usock_t *)n;
    int re = 0;
    if (s->head || s->conn || s->shut_rd) re |= POLLIN;
    if (s->shut_rd) re |= ZX_EPOLLRDHUP;
    if (s->err) re |= POLLERR;
    if ((s->shut_rd && s->shut_wr) || (s->type != SOCK_DGRAM && s->state == ST_NEW)) re |= POLLHUP;
    if (s->state != ST_LISTEN && (!s->peer || s->peer->used <= UNIX_BUF / 2)) re |= POLLOUT;
    return re & (events | POLLHUP | POLLERR | ZX_EPOLLRDHUP);
}

static uint32_t u_pulse(vfs_node_t *n, short events) {
    const usock_t *s = (const usock_t *)n;
    return events & POLLIN ? s->readers.seq : s->out_seq + (s->peer ? s->peer->room.seq : 0);
}

static vfs_node_ops_t g_ops = { .read = u_read, .write = u_write, .close = u_close, .poll = u_poll, .pulse = u_pulse };

/* ── Arayüz ─────────────────────────────────────────────────────────────── */

static int type_ok(int type) { return type == SOCK_STREAM || type == SOCK_DGRAM || type == SOCK_SEQPACKET; }

static int32_t give_fd(usock_t *s, uint32_t flags) {
    int32_t fd = vfs_alloc_fd(&s->node, ZX_O_RDWR | (flags & ZX_O_NONBLOCK));
    if (fd < 0) return -ZX_ENFILE;
    s->fd = fd;
    return fd;
}

int32_t unix_socket(int type) {
    uint32_t flags = (uint32_t)type & ZX_O_NONBLOCK;
    type &= ~ZX_O_NONBLOCK;
    if (!type_ok(type)) return -ZX_EINVAL;
    usock_t *s;
    uint32_t fl = irq_save();
    collect();
    int32_t r = sock_new(type, &s);
    if (r == 0 && (r = give_fd(s, flags)) < 0) release(s);
    irq_restore(fl);
    return r;
}

int unix_socketpair(int type, int32_t out[2]) {
    out[0] = unix_socket(type);
    if (out[0] < 0) return out[0];
    out[1] = unix_socket(type);
    if (out[1] < 0) { vfs_close(out[0]); return out[1]; }
    uint32_t fl = irq_save();
    usock_t *a = from_fd(out[0]), *b = from_fd(out[1]);
    link_peers(a, b);
    a->cred = b->cred = self();
    irq_restore(fl);
    return 0;
}

static int bind_nl(usock_t *s, const char *name, uint32_t len) {
    int n = name_check(name, len);
    if (n < 0) return n;
    if (s->name_len) return -ZX_EINVAL;
    if (find(name, (uint32_t)n)) return -ZX_EADDRINUSE;
    copy(s->name, name, (uint32_t)n);
    s->name_len = (uint32_t)n;
    s->linked = 1;
    return 0;
}

int unix_bind(int32_t fd, const char *name, uint32_t len) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int r = s ? bind_nl(s, name, len) : not_unix(fd);
    irq_restore(fl);
    return r;
}

int unix_unlink(const char *path) {
    if (!path || path[0] != '/') return -ZX_ENOENT;
    const char *me = sec_quota_user();
    uint32_t fl = irq_save();
    usock_t *s = find(path, (uint32_t)kstrlen(path));
    int r = !s ? -ZX_ENOENT : *me && kstrcmp(me, g_slots[s->slot].owner) ? -ZX_EPERM : 0;
    if (r == 0) s->linked = 0;
    irq_restore(fl);
    return r;
}

static int listen_nl(usock_t *s, int backlog) {
    if (s->type == SOCK_DGRAM) return -ZX_EOPNOTSUPP;
    if (!s->name_len || s->state == ST_CONN) return -ZX_EINVAL;
    s->backlog = backlog < 0 || backlog > UNIX_BACKLOG ? UNIX_BACKLOG : (uint32_t)backlog;
    s->state = ST_LISTEN;
    s->me = self();
    wake_up_all(&s->room);                                   /* kuyruk büyümüş olabilir */
    return 0;
}

int unix_listen(int32_t fd, int backlog) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int r = s ? listen_nl(s, backlog) : not_unix(fd);
    irq_restore(fl);
    return r;
}

static int32_t accept_nl(usock_t *s, uint32_t flags) {
    usock_t *c;
    for (;;) {
        int r;
        if (s->state != ST_LISTEN || s->shut_rd) return -ZX_EINVAL;
        if ((c = s->conn)) break;
        if (s->node.nonblock) return -ZX_EAGAIN;
        if ((r = sleep_on(&s->readers)) < 0) return r;
    }
    int32_t fd = give_fd(c, flags);
    if (fd < 0) return fd;                                   /* bağlantı kuyrukta kalır */
    s->conn = c->next;
    c->next = NULL;
    s->pending--;
    wake_up_all(&s->room);
    return fd;
}

int32_t unix_accept(int32_t fd, uint32_t flags) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int32_t r = s ? accept_nl(s, flags) : not_unix(fd);
    irq_restore(fl);
    return r;
}

static int connect_dgram(usock_t *s, const char *name, uint32_t len) {
    usock_t *to = NULL;
    if (len) {
        int r = lookup(name, len, SOCK_DGRAM, &to);
        if (r < 0) return r;
        if (to->peer && to->peer != s) return -ZX_EPERM;
    }
    unlink_peer(s);
    s->gone = 0;
    s->peer = to;
    s->cred = (unix_cred_t){ 0 };
    return 0;
}

static int connect_nl(usock_t *s, const char *name, uint32_t len) {
    usock_t *l, *c;
    int r;
    if (s->type == SOCK_DGRAM) return connect_dgram(s, name, len);
    for (;;) {
        if (s->state != ST_NEW) return s->state == ST_CONN ? -ZX_EISCONN : -ZX_EINVAL;
        if ((r = lookup(name, len, s->type, &l)) < 0) return r;
        if (l->state != ST_LISTEN || l->shut_rd) return -ZX_ECONNREFUSED;
        if (l->pending <= l->backlog) break;
        if (s->node.nonblock) return -ZX_EAGAIN;
        if ((r = sleep_on(&l->room)) < 0) return r;
    }
    if ((r = sock_new(s->type, &c)) < 0) return r;
    link_peers(s, c);
    s->cred = l->me;
    c->cred = self();
    c->pass_cred = l->pass_cred;
    c->name_len = l->name_len;
    copy(c->name, l->name, l->name_len);
    usock_t **end = &l->conn;
    while (*end) end = &(*end)->next;
    *end = c;
    l->pending++;
    wake_up_all(&l->readers);
    return 0;
}

int unix_connect(int32_t fd, const char *name, uint32_t len) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int r = s ? connect_nl(s, name, len) : not_unix(fd);
    irq_restore(fl);
    return r;
}

static int shutdown_nl(usock_t *s, int how) {
    usock_t *p = s->peer;
    if (how < 0 || how > 2) return -ZX_EINVAL;
    if (s->type != SOCK_DGRAM && s->state == ST_NEW) return -ZX_ENOTCONN;
    int rd = how != 1, wr = how != 0;
    s->shut_rd |= rd;
    s->shut_wr |= wr;
    if (p && s->type != SOCK_DGRAM) {
        p->shut_rd |= wr;
        p->shut_wr |= rd;
        wake_up_all(&p->readers);
    }
    if (p) wake_up_all(&p->room);
    wake_up_all(&s->readers);
    wake_up_all(&s->room);
    return 0;
}

int unix_shutdown(int32_t fd, int how) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int r = s ? shutdown_nl(s, how) : not_unix(fd);
    irq_restore(fl);
    return r;
}

int unix_name(int32_t fd, int peer, char out[UNIX_NAME_MAX]) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int r = s ? 0 : not_unix(fd);
    if (s && peer && !(s = s->peer)) r = -ZX_ENOTCONN;
    if (s) {
        copy(out, s->name, s->name_len);
        r = (int)s->name_len;
    }
    irq_restore(fl);
    return r;
}

int unix_peer_cred(int32_t fd, unix_cred_t *out) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int r = !s ? not_unix(fd) : s->cred.pid ? 0 : -ZX_ENOTCONN;
    if (r == 0) *out = s->cred;
    irq_restore(fl);
    return r;
}

int unix_pass_cred(int32_t fd, int set) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    if (s && set >= 0) s->pass_cred = set != 0;
    int r = s ? s->pass_cred : not_unix(fd);
    irq_restore(fl);
    return r;
}

int unix_error(int32_t fd) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int r = s ? take_error(s) : not_unix(fd);
    irq_restore(fl);
    return r;
}

int unix_type(int32_t fd) {
    uint32_t fl = irq_save();
    usock_t *s = from_fd(fd);
    int r = s ? s->type : not_unix(fd);
    irq_restore(fl);
    return r;
}
