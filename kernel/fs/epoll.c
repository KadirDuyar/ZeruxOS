/* =============================================================================
 * ZeruX OS — epoll ve eventfd
 * File: kernel/fs/epoll.c
 * =============================================================================
 * epoll: izlenen açık dosyaların listesi. Hazır mı diye her uyanışta bakılır (poll() gibi);
 * liste kernel'de durduğundan program her seferinde baştan vermez.
 *
 * Kenar tetikleme (EPOLLET): yalnızca yeni bir şey olduğunda bildirilir. Hazır değilken hazır
 * olmak yetmez: program veriyi bitirip yeniden beklemeden önce yenisi gelirse aradaki boşluk hiç
 * görülmez. Bu yüzden kaynağın hareket sayacına (vfs_node_ops_t.pulse) da bakılır.
 *
 * Kayıt fd numarasına değil açık dosyaya bağlıdır; son kopyası kapanınca kendiliğinden silinir.
 * =============================================================================
 */
#include "epoll.h"
#include "cpu.h"
#include "events.h"
#include "kheap.h"
#include "poll.h"
#include "wait.h"

#define ITEMS_ALL  16384u                /* bütün epoll'lerin toplam kaydı: kernel belleği dolmasın */
#define ALWAYS     (ZX_EPOLLERR | ZX_EPOLLHUP)

typedef struct {
    int32_t  fd, kfd;
    uint32_t events;                     /* 0: EPOLLONESHOT bildirildi, MOD bekliyor */
    uint32_t was;                        /* son bakışta hazır olan ve bildirilenler */
    uint32_t in, out;                    /* bildirildiği andaki hareket sayaçları */
    uint64_t data;
} item_t;

typedef struct epoll {
    vfs_node_t    node;                  /* ilk alan */
    struct epoll *next;
    item_t       *items;
    uint32_t      count, cap, at;        /* at: sıradaki bakış buradan başlar, baştakiler sondakileri aç bırakmaz */
} epoll_t;

static epoll_t *g_list;
static uint32_t g_items;

static uint32_t pulse(vfs_node_t *n, short ev) { return n->ops->pulse ? n->ops->pulse(n, ev) : poll_seq(); }

/* it'in bildirilecek olayları; yoksa 0 */
static uint32_t check(item_t *it) {
    vfs_node_t *n = it->events ? vfs_get_node(it->kfd) : NULL;
    if (!n) return 0;
    uint32_t in = pulse(n, POLLIN), out = pulse(n, POLLOUT);
    uint32_t re = (uint32_t)n->ops->poll(n, (short)(POLLIN | (it->events & (POLLOUT | POLLPRI))));
    if (re & POLLHUP) re |= ZX_EPOLLIN | ZX_EPOLLRDHUP;                /* okuyan beklemeden 0 alır */
    re &= it->events | ALWAYS;
    if (it->events & ZX_EPOLLET) {
        uint32_t fresh = re & ~it->was;
        if (in != it->in)   fresh |= re & ~(uint32_t)ZX_EPOLLOUT;
        if (out != it->out) fresh |= re & ZX_EPOLLOUT;
        it->was &= re;
        if (!fresh) return 0;
    }
    it->was = re;
    it->in = in;
    it->out = out;
    return re;
}

int epoll_collect(vfs_node_t *node, struct zx_epoll_event *out, uint32_t max) {
    epoll_t *ep = (epoll_t *)node;
    uint32_t n = 0, i = 0;
    for (; i < ep->count && n < max; i++) {
        item_t *it = &ep->items[(ep->at + i) % ep->count];
        uint32_t re = check(it);
        if (!re) continue;
        out[n].events = re;
        out[n++].data = it->data;
        if (it->events & ZX_EPOLLONESHOT) it->events = 0;
    }
    if (ep->count) ep->at = (ep->at + i) % ep->count;
    return (int)n;
}

/* Bir epoll'ün kendisi de poll() ile beklenebilir; bakmak kaydı değiştirmez */
static int ep_poll(vfs_node_t *node, short events) {
    epoll_t *ep = (epoll_t *)node;
    for (uint32_t i = 0; i < ep->count; i++) {
        item_t copy = ep->items[i];
        if (check(&copy)) return POLLIN & events;
    }
    return 0;
}

static void remove_at(epoll_t *ep, uint32_t i) {
    ep->items[i] = ep->items[--ep->count];
    g_items--;
}

void epoll_forget(int32_t kfd) {
    uint32_t fl = irq_save();
    for (epoll_t *ep = g_list; ep; ep = ep->next)
        for (uint32_t i = ep->count; i-- > 0; ) if (ep->items[i].kfd == kfd) remove_at(ep, i);
    irq_restore(fl);
}

static void ep_close(vfs_node_t *node) {
    epoll_t *ep = (epoll_t *)node, **p = &g_list;
    uint32_t fl = irq_save();
    while (*p != ep) p = &(*p)->next;
    *p = ep->next;
    g_items -= ep->count;
    irq_restore(fl);
    if (ep->items) kfree(ep->items);
    kfree(ep);                                           /* vfs_close() bundan sonra node'a dokunmaz */
}

static vfs_node_ops_t g_ep_ops = { .poll = ep_poll, .close = ep_close };

int epoll_is(const vfs_node_t *n) { return n && n->ops == &g_ep_ops; }

static int ctl_nl(epoll_t *ep, int op, int32_t fd, int32_t kfd, uint32_t events, uint64_t data) {
    vfs_node_t *n = vfs_get_node(kfd);
    if (!n) return -ZX_EBADF;
    if (n == &ep->node || epoll_is(n)) return -ZX_EINVAL;     /* iç içe epoll yok: döngü olamaz */
    if (!n->ops || !n->ops->poll) return -ZX_EPERM;           /* dosyalar her zaman hazırdır */
    uint32_t i = 0;
    while (i < ep->count && (ep->items[i].fd != fd || ep->items[i].kfd != kfd)) i++;
    int found = i < ep->count;
    if (op == ZX_EPOLL_CTL_ADD ? found : !found) return found ? -ZX_EEXIST : -ZX_ENOENT;
    if (op == ZX_EPOLL_CTL_DEL) { remove_at(ep, i); return 0; }

    if (!found) {
        if (g_items >= ITEMS_ALL) return -ZX_ENOSPC;
        if (ep->count == ep->cap) {
            uint32_t cap = ep->cap ? ep->cap * 2 : 8;
            item_t *items = kmalloc(cap * sizeof(*items));
            if (!items) return -ZX_ENOMEM;
            for (uint32_t k = 0; k < ep->count; k++) items[k] = ep->items[k];
            if (ep->items) kfree(ep->items);
            ep->items = items;
            ep->cap = cap;
        }
        ep->count++;
        g_items++;
        vfs_watch(kfd);
    }
    ep->items[i] = (item_t){ .fd = fd, .kfd = kfd, .events = events | ALWAYS, .data = data };
    poll_notify(NULL);                                        /* bekleyen thread yeni kayda da baksın */
    return 0;
}

int epoll_ctl(vfs_node_t *ep, int op, int32_t fd, int32_t kfd, uint32_t events, uint64_t data) {
    uint32_t fl = irq_save();
    int r = ctl_nl((epoll_t *)ep, op, fd, kfd, events, data);
    irq_restore(fl);
    return r;
}

int32_t epoll_open(void) {
    epoll_t *ep = kzalloc(sizeof(*ep));
    if (!ep) return -ZX_ENOMEM;
    ep->node = (vfs_node_t){ .name = "epoll", .flags = VFS_CHARDEVICE, .ops = &g_ep_ops };
    int32_t fd = vfs_alloc_fd(&ep->node, ZX_O_RDWR);
    if (fd < 0) { kfree(ep); return -ZX_ENFILE; }
    uint32_t fl = irq_save();
    ep->next = g_list;
    g_list = ep;
    irq_restore(fl);
    return fd;
}

/* ── eventfd: 64 bitlik sayaç ───────────────────────────────────────────── */

typedef struct {
    vfs_node_t        node;              /* ilk alan */
    uint64_t          count;
    uint32_t          flags;
    wait_queue_head_t readers, writers;
} evfd_t;

#define COUNT_MAX 0xFFFFFFFFFFFFFFFEull

static int32_t ev_read(vfs_node_t *n, uint32_t off, uint32_t size, uint8_t *buf) {
    evfd_t *e = (evfd_t *)n;
    (void)off;
    if (size < 8) return -ZX_EINVAL;
    uint32_t fl = irq_save();
    while (!e->count) {
        if (n->nonblock) { irq_restore(fl); return -ZX_EAGAIN; }
        if (wait_event_signal(&e->readers, WAIT_FOREVER) < 0) { irq_restore(fl); return -ZX_EINTR; }
    }
    uint64_t v = e->flags & ZX_EFD_SEMAPHORE ? 1 : e->count;
    e->count -= v;
    wake_up_all(&e->writers);
    for (int i = 0; i < 8; i++) buf[i] = (uint8_t)(v >> (8 * i));
    irq_restore(fl);
    return 8;
}

static int32_t ev_write(vfs_node_t *n, uint32_t off, uint32_t size, const uint8_t *buf) {
    evfd_t *e = (evfd_t *)n;
    (void)off;
    if (size < 8) return -ZX_EINVAL;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)buf[i] << (8 * i);
    if (v > COUNT_MAX) return -ZX_EINVAL;
    uint32_t fl = irq_save();
    while (v > COUNT_MAX - e->count) {
        if (n->nonblock) { irq_restore(fl); return -ZX_EAGAIN; }
        if (wait_event_signal(&e->writers, WAIT_FOREVER) < 0) { irq_restore(fl); return -ZX_EINTR; }
    }
    e->count += v;
    if (v) wake_up_all(&e->readers);
    irq_restore(fl);
    return 8;
}

static int ev_poll(vfs_node_t *n, short events) {
    evfd_t *e = (evfd_t *)n;
    return ((e->count ? POLLIN : 0) | (e->count < COUNT_MAX ? POLLOUT : 0)) & events;
}

static uint32_t ev_pulse(vfs_node_t *n, short events) { return events & POLLIN ? ((evfd_t *)n)->readers.seq : ((evfd_t *)n)->writers.seq; }
static void ev_close(vfs_node_t *n) { kfree(n); }

static vfs_node_ops_t g_ev_ops = { .read = ev_read, .write = ev_write, .poll = ev_poll, .pulse = ev_pulse, .close = ev_close };

int32_t eventfd_open(uint64_t count, uint32_t flags) {
    if (flags & ~(uint32_t)(ZX_EFD_SEMAPHORE | ZX_EFD_NONBLOCK)) return -ZX_EINVAL;
    evfd_t *e = kzalloc(sizeof(*e));
    if (!e) return -ZX_ENOMEM;
    e->node = (vfs_node_t){ .name = "eventfd", .flags = VFS_CHARDEVICE, .ops = &g_ev_ops };
    e->count = count;
    e->flags = flags;
    int32_t fd = vfs_alloc_fd(&e->node, ZX_O_RDWR | (flags & ZX_EFD_NONBLOCK));
    if (fd < 0) kfree(e);
    return fd < 0 ? -ZX_ENFILE : fd;
}
