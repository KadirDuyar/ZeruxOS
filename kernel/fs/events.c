/* =============================================================================
 * ZeruX OS — Olay kanalı ve poll() için ortak bekleme
 * File: kernel/fs/events.c
 * =============================================================================
 * Halka sabit boyutludur ve bellek ayırmaz: olay, bellek bittiğinde ya da bir
 * program çökerken de duyurulabilir. Yavaş dinleyici kimseyi bekletmez; geride
 * kalırsa kaç olay kaçırdığını "event lost N" satırından öğrenir.
 */
#include "filemap.h"
#include "events.h"
#include "cpu.h"
#include "libc.h"
#include "net.h"
#include "pmm.h"
#include "poll.h"
#include "security.h"
#include "task.h"
#include "timer.h"
#include "vfs.h"
#include "wait.h"
#include "window.h"
#include "zerux/abi.h"

typedef struct {
    uint32_t ms;
    char     text[EVENT_LINE - 24];      /* "konu olay ayrıntı"; kalan yer iki sayı içindir */
} event_t;

typedef struct {
    uint32_t   next;                     /* okunacak ilk olayın sırası */
    int        open;
    char       owner[ZX_USER_MAX];       /* açan kullanıcı (sec_quota_take) */
    vfs_node_t node;
} sub_t;

static event_t  g_ring[EVENT_RING];
static uint32_t g_head;                  /* sıradaki olayın numarası; halkadaki yeri % EVENT_RING */
static sub_t    g_subs[EVENT_SUBS];
static wait_queue_head_t g_event_wait, g_poll_wait, g_win_wait[WM_MAX_WINDOWS];

/* ── Metin ──────────────────────────────────────────────────────────────── */

static uint32_t put_str(char *out, uint32_t n, uint32_t cap, const char *s) {
    for (; s && *s && n + 1 < cap; s++) out[n++] = (unsigned char)*s < ' ' || *s == 127 ? '_' : *s;
    out[n] = '\0';
    return n;
}

static uint32_t put_num(char *out, uint32_t n, uint32_t cap, uint32_t v) {
    char d[12];
    int i = sizeof(d) - 1;
    d[i] = '\0';
    do { d[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    return put_str(out, n, cap, d + i);
}

/* seq numaralı olayın satırı; out en az EVENT_LINE bayt */
static uint32_t format(char *out, uint32_t seq) {
    const event_t *e = &g_ring[seq % EVENT_RING];
    uint32_t n = put_num(out, 0, EVENT_LINE - 1, seq);
    n = put_str(out, n, EVENT_LINE - 1, " ");
    n = put_num(out, n, EVENT_LINE - 1, e->ms);
    n = put_str(out, n, EVENT_LINE - 1, " ");
    n = put_str(out, n, EVENT_LINE - 1, e->text);
    out[n++] = '\n';
    return n;
}

static uint32_t oldest(void) { return g_head > EVENT_RING ? g_head - EVENT_RING : 0; }

/* ── Duyurma ────────────────────────────────────────────────────────────── */

static void post(const char *topic, const char *what, const char *detail, const uint32_t *num) {
    uint32_t fl = irq_save();
    event_t *e = &g_ring[g_head % EVENT_RING];
    e->ms = timer_get_uptime_ms();
    uint32_t n = put_str(e->text, 0, sizeof(e->text), topic);
    n = put_str(e->text, n, sizeof(e->text), " ");
    n = put_str(e->text, n, sizeof(e->text), what);
    if (detail && *detail) {
        n = put_str(e->text, n, sizeof(e->text), " ");
        n = put_str(e->text, n, sizeof(e->text), detail);
    }
    if (num) {
        n = put_str(e->text, n, sizeof(e->text), " ");
        put_num(e->text, n, sizeof(e->text), *num);
    }
    g_head++;
    wake_up_all(&g_event_wait);
    irq_restore(fl);
}

void kevent(const char *topic, const char *what, const char *detail) { post(topic, what, detail, NULL); }
void kevent_num(const char *topic, const char *what, const char *detail, uint32_t num) { post(topic, what, detail, &num); }

void kevent_mount(const char *path, int up) {
    if (path && !kstrncmp(path, "/disk/", 6)) kevent("disk", up ? "mount" : "umount", path);
}

/* ── Dinleyiciler ───────────────────────────────────────────────────────── */

static int32_t sub_read(vfs_node_t *node, uint32_t off, uint32_t size, uint8_t *buf) {
    sub_t *s = (sub_t *)node->device_data;
    (void)off;
    if (size < EVENT_LINE) return -ZX_EINVAL;             /* yarım satır verilmez */
    uint32_t fl = irq_save(), n = 0;
    while (s->next == g_head) {
        if (s->node.nonblock) { irq_restore(fl); return -ZX_EAGAIN; }
        wait_event(&g_event_wait);
    }

    if ((int32_t)(s->next - oldest()) < 0) {
        n = put_str((char *)buf, 0, size, "0 0 event lost ");
        n = put_num((char *)buf, n, size, oldest() - s->next);
        buf[n++] = '\n';
        s->next = oldest();
    }
    while (s->next != g_head && size - n >= EVENT_LINE) n += format((char *)buf + n, s->next++);
    irq_restore(fl);
    return (int32_t)n;
}

/* "service telnetd started" -> "app service telnetd started". Kernel'in konuları taklit edilemez. */
static int32_t sub_write(vfs_node_t *node, uint32_t off, uint32_t size, const uint8_t *buf) {
    (void)node; (void)off;
    if (sec_check(ZX_CAP_CONTROL, "event") < 0) return -ZX_EACCES;
    char line[80];
    uint32_t n = 0;
    while (n < size && n < sizeof(line) - 1 && buf[n] && buf[n] != '\n') { line[n] = (char)buf[n]; n++; }
    line[n] = '\0';
    if (!n) return -ZX_EINVAL;
    kevent("app", line, NULL);
    return (int32_t)size;
}

static int sub_poll(vfs_node_t *node, short events) {
    int re = ((sub_t *)node->device_data)->next != g_head ? POLLIN : 0;
    return (re | POLLOUT) & events;
}

static uint32_t sub_pulse(vfs_node_t *node, short events) { (void)node; return events & POLLIN ? g_head : 0; }

static void sub_release(sub_t *s) {
    s->owner[0] = '\0';
    s->open = 0;
}
static void sub_close(vfs_node_t *node) { sub_release(node->device_data); }

static vfs_node_ops_t g_sub_ops = { .read = sub_read, .write = sub_write, .close = sub_close, .poll = sub_poll, .pulse = sub_pulse };

int32_t event_open(int history) {
    uint32_t fl = irq_save();
    sub_t *s = g_subs;
    while (s < g_subs + EVENT_SUBS && s->open) s++;
    if (s < g_subs + EVENT_SUBS && !sec_quota_take(s->owner, g_subs[0].owner, sizeof(sub_t), EVENT_SUBS, SEC_USER_EVENTS, SEC_ALL_EVENTS))
        s = g_subs + EVENT_SUBS;
    if (s < g_subs + EVENT_SUBS) {
        s->open = 1;
        s->next = history ? oldest() : g_head;
    }
    irq_restore(fl);
    if (s == g_subs + EVENT_SUBS) return -ZX_EBUSY;
    s->node = (vfs_node_t){ .name = "events", .flags = VFS_CHARDEVICE, .ops = &g_sub_ops, .device_data = s };
    int32_t fd = vfs_alloc_fd(&s->node, ZX_O_RDWR);
    if (fd < 0) { sub_release(s); return -ZX_ENFILE; }
    return fd;
}

uint32_t events_dump(char *out, uint32_t max) {
    uint32_t fl = irq_save(), n = 0;
    for (uint32_t i = oldest(); i != g_head && max - n >= EVENT_LINE; i++) n += format(out + n, i);
    irq_restore(fl);
    return n;
}

/* ── Saniyelik izleme ───────────────────────────────────────────────────── */

void events_tick(void) {
    static int      s_link = -1, s_low;
    static uint32_t s_ip;

    int link = net_link_up();
    if (link != s_link) kevent("net", link ? "link-up" : "link-down", net_nic_name());
    s_link = link;

    uint8_t ip[4];
    net_get_ip(ip);
    uint32_t now = ((uint32_t)ip[0] << 24) | ((uint32_t)ip[1] << 16) | ((uint32_t)ip[2] << 8) | ip[3];
    if (now != s_ip) {
        char t[20];
        uint32_t n = 0;
        for (int i = 0; i < 4; i++) { n = put_num(t, n, sizeof(t), ip[i]); if (i < 3) n = put_str(t, n, sizeof(t), "."); }
        kevent("net", "address", t);
        s_ip = now;
    }

    /* Sınırda gidip gelen bellek her saniye olay üretmesin: %5'te uyar, %10'da geçti say */
    uint32_t left = vmm_pages_available() + filemap_pages(), all = pmm_get_total_blocks();
    if (!s_low && left < all / 20)      { s_low = 1; kevent_num("mem", "low", "free-mb", left / 256); }
    else if (s_low && left > all / 10)  { s_low = 0; kevent_num("mem", "ok", "free-mb", left / 256); }
}

/* ── poll() ve pencere olayları ─────────────────────────────────────────── */

static uint32_t g_poll_seq;

void poll_notify(const void *queue) {
    if (queue == &g_poll_wait) return;
    g_poll_seq++;
    if (g_poll_wait.head) wake_up_all(&g_poll_wait);
}

uint32_t poll_seq(void) { return g_poll_seq; }

int poll_wait(uint32_t ms) { return wait_event_signal(&g_poll_wait, ms < POLL_RECHECK_MS ? ms : POLL_RECHECK_MS); }

void win_event_ready(int32_t id) { if (id >= 0 && id < WM_MAX_WINDOWS) wake_up_all(&g_win_wait[id]); }

void win_event_wait(int32_t id, uint32_t ms) {
    if (id < 0 || id >= WM_MAX_WINDOWS) { task_sleep_ms(10); return; }
    wait_event_timeout(&g_win_wait[id], ms < POLL_RECHECK_MS ? ms : POLL_RECHECK_MS);
}
