/* =============================================================================
 * ZeruX OS — EHCI (USB 2.0) denetleyici sürücüsü
 * File: kernel/drivers/ehci.c
 * =============================================================================
 * Kaynak: EHCI 1.0 belirtimi (bölüm numaraları oradandır).
 *
 *   zaman uyumsuz liste   head <-> work    kontrol ve bulk: her seferinde bir aktarım
 *   periyodik liste       1024 kare -> anchor -> interrupt QH'leri   her 1 ms'de bir
 *
 * work QH'si aktarımdan sonra listeden çıkarılır ve denetleyicinin onu bıraktığı
 * "async advance" ile doğrulanır (4.8.2); ancak ondan sonra yeniden yazılır.
 *
 * Hızlı hub'ın arkasındaki yavaş cihazlara (klavye, fare) split aktarımla ulaşılır (4.12).
 * QEMU bunu taklit etmez: o yol yalnızca gerçek donanımda çalışır.
 *
 * Kesme kullanılmaz: H55'te EHCI kesme hattını başka aygıtlarla paylaşır.
 */
#include "usb.h"
#include "cpu.h"
#include "klog.h"
#include "pmm.h"
#include "task.h"
#include "timer.h"
#include "vmm.h"

/* İşlem yazmaçları (2.3) */
#define CMD          0x00
#define STS          0x04
#define INTR         0x08
#define SEGMENT      0x10
#define PERIODIC     0x14
#define ASYNC        0x18
#define CONFIGFLAG   0x40
#define PORTSC(p)    (0x44u + ((p) - 1u) * 4u)

#define CMD_RUN      0x00000001u
#define CMD_RESET    0x00000002u
#define CMD_PERIODIC 0x00000010u
#define CMD_ASYNC    0x00000020u
#define CMD_DOORBELL 0x00000040u
#define STS_ERROR    0x00000010u         /* Host System Error: denetleyici durur */
#define STS_ADVANCED 0x00000020u
#define STS_HALTED   0x00001000u
#define STS_ASYNC    0x00008000u         /* zaman uyumsuz liste gerçekten çalışıyor */

#define P_CONNECTED  0x00000001u
#define P_CHANGED    0x00000002u
#define P_ENABLED    0x00000004u
#define P_RESET      0x00000100u
#define P_LINE       0x00000C00u
#define P_LINE_LOW   0x00000400u         /* K durumu: düşük hızlı cihaz */
#define P_POWER      0x00001000u
#define P_OWNER      0x00002000u         /* port eşlikçi denetleyicide */
#define P_W1C        0x0000002Au         /* 1 yazınca silinen bitler: istemeden silinmesin */

#define T_END        1u                  /* bağlantı sonu */
#define T_QH         2u

/* qTD durum/uzunluk (3.5.3) */
#define Q_ACTIVE     0x00000080u
#define Q_HALTED     0x00000040u
#define Q_BUFERR     0x00000020u
#define Q_BABBLE     0x00000010u
#define Q_XACT       0x00000008u
#define Q_CERR3      0x00000C00u
#define Q_OUT        0x00000000u
#define Q_IN         0x00000100u
#define Q_SETUP      0x00000200u
#define Q_TOGGLE     0x80000000u
#define Q_LEFT(t)    (((t) >> 16) & 0x7FFFu)

/* 64 bit yetenekli denetleyici üst adres alanlarını da okur (Ek B): hep sıfır */
typedef volatile struct {
    uint32_t next, alt, token, buf[5], buf_hi[5], pad[3];
} qtd_t;

typedef volatile struct {
    uint32_t link, ep, cap, current;
    uint32_t next, alt, token, buf[5], buf_hi[5];          /* üstüne binen qTD */
    uint32_t pad[15];
} qh_t;

#define SLOTS    10
#define QTDS     6                       /* kontrol: 3, 64 KB bulk: 4 */
#define PER_QTD  16384u
#define BOUNCE   65536u

typedef struct {
    qh_t     qh;
    qtd_t    q[2];                       /* sırayla kullanılır: biri işlenirken öteki hazırlanır */
    uint8_t  buf[64];
} slot_mem_t;

/* Denetleyicinin gördüğü bellek: tek sayfa, 32 bayt hizalı */
typedef struct {
    qh_t       head, work;
    qtd_t      qtd[QTDS], stop;
    uint8_t    setup[32];
    slot_mem_t slot[SLOTS];              /* 0: anchor */
} ehci_mem_t;
_Static_assert(sizeof(qtd_t) == 64 && sizeof(qh_t) == 128 && sizeof(ehci_mem_t) <= 4096, "EHCI yapilari tek sayfaya sigmali");

typedef struct {
    pci_device_t       pci;
    volatile uint32_t *op;
    uint32_t           hcs, hcc;
    ehci_mem_t        *mem;
    uint32_t          *frames;
    uint8_t           *bounce;
    uint8_t            late_toggle;      /* bir kez görüldü ve günlüğe yazıldı */
    volatile uint8_t   linked;           /* 1: work listede (yarıda kalmış aktarım olabilir), 2: çıkarıldı, onayı bekleniyor */
    struct {
        const usb_device_t *dev;
        usb_intr_fn         fn;
        void               *ctx;
        uint16_t            len;
        uint8_t             cur, errors, live;
    } slot[SLOTS];
} ehci_t;

static uint32_t rd(const ehci_t *e, uint32_t reg)             { return e->op[reg / 4]; }
static void     wr(const ehci_t *e, uint32_t reg, uint32_t v) { e->op[reg / 4] = v; }
static void     barrier(void)                                 { __asm__ volatile ("" : : : "memory"); }

/* reg'in mask bitleri want olana kadar bekle */
static int wait_reg(const ehci_t *e, uint32_t reg, uint32_t mask, uint32_t want, uint32_t ms) {
    for (uint32_t start = timer_get_uptime_ms(); (rd(e, reg) & mask) != want; task_sleep_ms(10))
        if (timer_get_uptime_ms() - start > ms) return (rd(e, reg) & mask) == want ? 0 : -1;
    return 0;
}

/* ── Zaman uyumsuz liste ────────────────────────────────────────────────── */

static void qtd_fill(qtd_t *q, uint32_t next, uint32_t alt, uint32_t token, uint32_t buf, uint32_t len) {
    q->next = next;
    q->alt  = alt;
    q->buf[0] = buf;
    for (uint32_t i = 1; i < 5; i++) q->buf[i] = buf ? (buf & ~0xFFFu) + i * 4096u : 0;
    barrier();
    q->token = token | len << 16 | Q_CERR3 | Q_ACTIVE;
}

static void qh_fill(qh_t *q, const usb_device_t *dev, uint8_t ep, uint16_t mps, uint32_t flags, uint32_t cap) {
    q->ep  = dev->address | (uint32_t)(ep & 0x0F) << 8 | (uint32_t)dev->speed << 12 | (uint32_t)mps << 16 | flags;
    q->cap = cap | 1u << 30;
    if (dev->speed != USB_HIGH) q->cap |= (uint32_t)dev->tt_hub << 16 | (uint32_t)dev->tt_port << 23;
}

uint64_t g_usb_ack_ns;                   /* onay beklerken geçen toplam süre (test_usb_speed) */

static int advanced(void *ctx) { return (rd((ehci_t *)ctx, STS) & STS_ADVANCED) != 0; }

/* Biten aktarımın ardından hemen çağrılır: onay, bir sonraki aktarıma kadar kendiliğinden gelir */
static void unlink_start(ehci_t *e) {
    e->mem->head.link = dma_addr(&e->mem->head) | T_QH;
    barrier();
    wr(e, STS, STS_ADVANCED);
    wr(e, CMD, rd(e, CMD) | CMD_DOORBELL);
    e->linked = 2;
}

static int async_on(void *ctx)  { return (rd((ehci_t *)ctx, STS) & STS_ASYNC) != 0; }
static int async_off(void *ctx) { return !async_on(ctx); }

/* Onay gelmedi: kaybolmuş olabilir (bazı yongalarda olur; onayı silen görev o anda öldürülürse de).
 * Liste bütünüyle durdurulunca denetleyici work'e bakamaz, onaya gerek kalmaz (4.8). */
static int async_restart(ehci_t *e) {
    wr(e, CMD, rd(e, CMD) & ~(CMD_ASYNC | CMD_DOORBELL));
    if (usb_wait(async_off, e, NULL, 100) < 0 || (rd(e, STS) & (STS_HALTED | STS_ERROR))) return -1;
    e->mem->head.link = dma_addr(&e->mem->head) | T_QH;
    barrier();
    wr(e, STS, STS_ADVANCED);
    wr(e, ASYNC, dma_addr(&e->mem->head));
    wr(e, CMD, rd(e, CMD) | CMD_ASYNC);
    return usb_wait(async_on, e, NULL, 100);
}

/* work'ü listeden çıkarır; dönünce denetleyici ona bakmıyor */
static int unlink_work(usb_hc_t *hc) {
    ehci_t *e = (ehci_t *)hc->priv;
    if (!e->linked) return 0;
    if (e->linked == 1) unlink_start(e);
    uint64_t t0 = timer_get_ns();
    int late = usb_wait(advanced, e, NULL, 100) < 0;
    g_usb_ack_ns += timer_get_ns() - t0;
    if (late) {
        uint32_t sts = rd(e, STS);
        if (async_restart(e) < 0) {
            kerr("usb", "%s: controller stopped (status 0x%x)", hc->name, sts);
            hc->running = 0;             /* usbd yeniden başlatır */
            return -1;
        }
        kwarn("usb", "%s: no answer from the controller (status 0x%x), list restarted", hc->name, sts);
    }
    wr(e, STS, STS_ADVANCED);
    e->linked = 0;
    return 0;
}

typedef struct { ehci_t *e; int n, bulk_in, failed; } run_t;

/* Aktarım bitti mi: hepsi işlendi, biri durdu ya da bulk IN kısa paketle erken bitti */
static int run_done(void *ctx) {
    run_t *r = (run_t *)ctx;
    for (int i = 0; i < r->n; i++) {
        uint32_t t = r->e->mem->qtd[i].token;
        if (t & Q_ACTIVE) return 0;
        if (t & Q_HALTED) { r->failed = 1; return 1; }
        if (r->bulk_in && Q_LEFT(t)) return 1;
    }
    return 1;
}

/* qtd[0..n-1] hazır. Dönüş: aktarılan veri baytı (data: verinin olduğu qTD'ler) | USB_* */
static int run(usb_hc_t *hc, usb_device_t *dev, int n, int first, int last, uint32_t len, int bulk_in, uint32_t toggle, uint32_t ms) {
    ehci_t *e = (ehci_t *)hc->priv;
    ehci_mem_t *m = e->mem;
    run_t r = { e, n, bulk_in, 0 };
    m->work.current = 0;
    m->work.next    = dma_addr(&m->qtd[0]);
    m->work.alt     = T_END;
    m->work.token   = toggle;
    m->work.link    = dma_addr(&m->head) | T_QH;
    barrier();
    e->linked = 1;
    m->head.link = dma_addr(&m->work) | T_QH;

    int w = usb_wait(run_done, &r, dev, ms);
    if (w < 0) return unlink_work(hc) < 0 ? USB_ERR : w;
    unlink_start(e);
    if (r.failed) {
        for (int i = 0; i < n; i++) {
            uint32_t t = m->qtd[i].token;
            if (t & Q_HALTED) return t & (Q_XACT | Q_BABBLE | Q_BUFERR) ? USB_ERR : USB_STALL;
        }
    }
    for (int i = first; i <= last; i++) len -= Q_LEFT(m->qtd[i].token);
    return (int)len;
}

static int ehci_control(usb_hc_t *hc, usb_device_t *dev, const usb_setup_packet_t *setup, void *data, uint32_t ms) {
    ehci_t *e = (ehci_t *)hc->priv;
    ehci_mem_t *m = e->mem;
    uint32_t len = setup->wLength;
    int in = (setup->bmRequestType & USB_RT_DIR_IN) != 0, n = 0;
    if (!hc->running && dev->address) return USB_GONE;
    if (len > PER_QTD || unlink_work(hc) < 0) return USB_ERR;
    for (int i = 0; i < 8; i++) m->setup[i] = ((const uint8_t *)setup)[i];
    for (uint32_t i = 0; !in && i < len; i++) e->bounce[i] = ((const uint8_t *)data)[i];

    qtd_fill(&m->qtd[n++], dma_addr(&m->qtd[1]), T_END, Q_SETUP, dma_addr(m->setup), 8);
    if (len) { qtd_fill(&m->qtd[1], dma_addr(&m->qtd[2]), T_END, Q_TOGGLE | (in ? Q_IN : Q_OUT), dma_addr(e->bounce), len); n++; }
    qtd_fill(&m->qtd[n++], T_END, T_END, Q_TOGGLE | (in && len ? Q_OUT : Q_IN), 0, 0);

    /* DTC: sıra biti qTD'den alınır. C: yavaş cihazın kontrol ucu (3.6) */
    qh_fill(&m->work, dev, 0, dev->mps0, 1u << 14 | (dev->speed == USB_HIGH ? 4u << 28 : 1u << 27), 0);
    int r = run(hc, dev, n, 1, len ? 1 : 0, len, 0, 0, ms);
    for (int i = 0; in && i < r; i++) ((uint8_t *)data)[i] = e->bounce[i];
    return r;
}

static int ehci_bulk(usb_hc_t *hc, usb_device_t *dev, usb_ep_t *ep, void *data, uint32_t len, uint32_t ms) {
    ehci_t *e = (ehci_t *)hc->priv;
    ehci_mem_t *m = e->mem;
    int in = (ep->addr & 0x80) != 0, n = 0;
    if (!hc->running) return USB_GONE;
    if (len > BOUNCE || unlink_work(hc) < 0) return USB_ERR;
    for (uint32_t i = 0; !in && i < len; i++) e->bounce[i] = ((const uint8_t *)data)[i];
    for (uint32_t at = 0; !n || at < len; n++) {
        uint32_t now = len - at > PER_QTD ? PER_QTD : len - at;
        at += now;
        qtd_fill(&m->qtd[n], at < len ? dma_addr(&m->qtd[n + 1]) : T_END, dma_addr(&m->stop), in ? Q_IN : Q_OUT, dma_addr(e->bounce) + at - now, now);
    }
    qh_fill(&m->work, dev, ep->addr, ep->mps, dev->speed == USB_HIGH ? 4u << 28 : 0, 0);
    int r = run(hc, dev, n, 0, n - 1, len, in, ep->toggle ? Q_TOGGLE : 0, ms);
    /* Sıra biti ancak denetleyici QH'yi bıraktığını onaylayınca kesindir (4.8.2). Erken okunan eski değerle
     * gönderilen paketi aygıt "yineleme" sanıp atar: yazma başarılı görünür ama diske eski tamponu iner. */
    uint32_t early = m->work.token;
    if (unlink_work(hc) < 0) return USB_ERR;
    if (((early ^ m->work.token) & Q_TOGGLE) && !e->late_toggle) {
        e->late_toggle = 1;
        kinfo("usb", "%s: the data toggle is written back late on this controller (handled)", hc->name);
    }
    ep->toggle = (m->work.token & Q_TOGGLE) != 0;
    for (int i = 0; in && i < r; i++) ((uint8_t *)data)[i] = e->bounce[i];
    return r;
}

/* ── Periyodik liste ────────────────────────────────────────────────────── */

static int ehci_intr_open(usb_hc_t *hc, usb_device_t *dev, const usb_ep_t *ep, usb_intr_fn fn, void *ctx) {
    ehci_t *e = (ehci_t *)hc->priv;
    ehci_mem_t *m = e->mem;
    int s = 1;
    while (s < SLOTS && e->slot[s].dev) s++;
    if (s == SLOTS || !(ep->addr & 0x80)) return -1;
    slot_mem_t *sm = &m->slot[s];
    uint16_t len = ep->mps > sizeof(sm->buf) ? sizeof(sm->buf) : ep->mps;

    /* Hızlı cihaz: karenin s%8 mikrokaresinde. Yavaş cihaz: başlangıç split'i 0-3'te, yanıtı 2-4 sonra */
    uint32_t cap = dev->speed == USB_HIGH ? 1u << (s % 8) : 1u << (s % 4) | 0x1C00u << (s % 4);
    qh_fill(&sm->qh, dev, ep->addr, ep->mps, 0, cap);
    sm->qh.current = 0;
    sm->qh.next    = dma_addr(&sm->q[0]);
    sm->qh.alt     = T_END;
    sm->qh.token   = 0;
    qtd_fill(&sm->q[0], dma_addr(&sm->q[1]), T_END, Q_IN, dma_addr(sm->buf), len);
    sm->q[1].next  = dma_addr(&sm->q[0]);
    sm->q[1].alt   = T_END;
    sm->q[1].token = 0;

    e->slot[s].dev = dev;
    e->slot[s].fn  = fn;
    e->slot[s].ctx = ctx;
    e->slot[s].len = len;
    e->slot[s].cur = e->slot[s].errors = 0;
    sm->qh.link = m->slot[0].qh.link;
    barrier();
    m->slot[0].qh.link = dma_addr(&sm->qh) | T_QH;
    e->slot[s].live = 1;
    return 0;
}

static void ehci_intr_close(usb_hc_t *hc, const usb_device_t *dev) {
    ehci_t *e = (ehci_t *)hc->priv;
    ehci_mem_t *m = e->mem;
    for (int s = 1; s < SLOTS; s++) {
        if (e->slot[s].dev != dev) continue;
        uint32_t fl = irq_save(), me = dma_addr(&m->slot[s].qh) | T_QH;
        e->slot[s].live = 0;
        for (int i = 0; i < SLOTS; i++) if (m->slot[i].qh.link == me) m->slot[i].qh.link = m->slot[s].qh.link;
        irq_restore(fl);
        task_sleep_ms(10);               /* denetleyici en geç bir karede (1 ms) ondan çıkar */
        m->slot[s].qh.link = T_END;
        e->slot[s].dev = NULL;
    }
}

static void ehci_poll(usb_hc_t *hc) {
    ehci_t *e = (ehci_t *)hc->priv;
    for (int s = 1; s < SLOTS; s++) {
        if (!e->slot[s].live) continue;
        slot_mem_t *sm = &e->mem->slot[s];
        uint32_t t = sm->q[e->slot[s].cur].token;
        if (t & Q_ACTIVE) continue;
        uint8_t other = e->slot[s].cur ^ 1;
        if (!(t & Q_HALTED)) {
            e->slot[s].errors = 0;
            e->slot[s].fn(e->slot[s].ctx, sm->buf, e->slot[s].len - Q_LEFT(t));
        } else if (++e->slot[s].errors > 50) {
            e->slot[s].live = 0;         /* yanıt vermiyor; çekildiyse usbd birazdan kaldırır */
            continue;
        }
        qtd_fill(&sm->q[other], dma_addr(&sm->q[other ^ 1]), T_END, Q_IN, dma_addr(sm->buf), e->slot[s].len);
        if (t & Q_HALTED) {              /* duran QH'ye denetleyici dokunmaz: sıra biti korunarak açılır */
            sm->qh.next  = dma_addr(&sm->q[other]);
            barrier();
            sm->qh.token = sm->qh.token & Q_TOGGLE;
        }
        e->slot[s].cur = other;
    }
}

/* ── Portlar ────────────────────────────────────────────────────────────── */

static int ehci_port_connected(usb_hc_t *hc, uint8_t port, int *changed) {
    ehci_t *e = (ehci_t *)hc->priv;
    uint32_t v = rd(e, PORTSC(port));
    *changed = (v & P_CHANGED) != 0;
    if (*changed) wr(e, PORTSC(port), (v & ~P_W1C) | P_CHANGED);
    return (v & P_CONNECTED) && !(v & P_OWNER);
}

static int ehci_port_reset(usb_hc_t *hc, uint8_t port, usb_speed_t *speed) {
    ehci_t *e = (ehci_t *)hc->priv;
    uint32_t v = rd(e, PORTSC(port)) & ~P_W1C;
    int low = !(v & P_ENABLED) && (v & P_LINE) == P_LINE_LOW;
    if (!low) {
        wr(e, PORTSC(port), (v & ~P_ENABLED) | P_RESET);
        task_sleep_ms(60);               /* USB 2.0 7.1.7.5: en az 50 ms */
        wr(e, PORTSC(port), rd(e, PORTSC(port)) & ~(P_W1C | P_RESET));
        if (wait_reg(e, PORTSC(port), P_RESET, 0, 50) < 0) return -1;
        task_sleep_ms(20);
        v = rd(e, PORTSC(port)) & ~P_W1C;
        if (!(v & P_CONNECTED)) return -1;
        if (v & P_ENABLED) { *speed = USB_HIGH; return 0; }
    }
    /* Hızlı değil: varsa eşlikçi UHCI'ye bırak (4.2.2) */
    if (!((e->hcs >> 12) & 0xF)) kwarn("usb", "%s: port %u: slow device needs a USB 2.0 hub", hc->name, port);
    wr(e, PORTSC(port), v | P_OWNER);
    return -1;
}

/* ── Açılış ─────────────────────────────────────────────────────────────── */

/* BIOS, USB klavyeyi PS/2 gibi göstermek için denetleyiciyi SMM'den yönetiyor olabilir (5.1).
 * Devralınınca o öykünme biter; klavyeyi bundan sonra usb_hid.c sürer. */
static void take_from_bios(usb_hc_t *hc) {
    ehci_t *e = (ehci_t *)hc->priv;
    const pci_device_t *p = &e->pci;
    uint8_t at = (uint8_t)(e->hcc >> 8);
    for (int i = 0; at >= 0x40 && i < 16; i++) {
        uint32_t cap = pci_config_read32(p->bus, p->device, p->function, at);
        if ((cap & 0xFF) == 1) {
            if (cap & (1u << 16)) {
                pci_config_write32(p->bus, p->device, p->function, at, cap | 1u << 24);
                int left = 100;
                while ((cap = pci_config_read32(p->bus, p->device, p->function, at)) & (1u << 16) && left--) task_sleep_ms(10);
                kinfo("usb", "%s: %s", hc->name, cap & (1u << 16) ? "BIOS did not release it, taking over" : "taken over from BIOS");
            }
            pci_config_write32(p->bus, p->device, p->function, at, (cap | 1u << 24) & ~(1u << 16));
            pci_config_write32(p->bus, p->device, p->function, at + 4, 0xE0000000u);     /* SMI'ler kapalı */
        }
        at = (uint8_t)(cap >> 8);
    }
}

static int ehci_start(usb_hc_t *hc) {
    ehci_t *e = (ehci_t *)hc->priv;
    ehci_mem_t *m = e->mem;
    take_from_bios(hc);
    e->linked = 0;
    wr(e, CMD, rd(e, CMD) & ~(CMD_RUN | CMD_PERIODIC | CMD_ASYNC));
    if (wait_reg(e, STS, STS_HALTED, STS_HALTED, 100) < 0) return -1;
    wr(e, CMD, CMD_RESET);
    if (wait_reg(e, CMD, CMD_RESET, 0, 500) < 0) return -1;

    m->head.link  = dma_addr(&m->head) | T_QH;
    m->head.ep    = 1u << 15 | USB_HIGH << 12;             /* H: listenin başı */
    m->head.cap   = 1u << 30;
    m->head.next  = m->head.alt = T_END;
    m->head.token = Q_HALTED;
    m->stop.next  = m->stop.alt = T_END;                   /* kısa pakette gidilen yer: hiç etkin değil */
    m->stop.token = 0;
    m->slot[0].qh.link  = T_END;
    m->slot[0].qh.ep    = USB_HIGH << 12;
    m->slot[0].qh.cap   = 1u << 30 | 1;
    m->slot[0].qh.next  = m->slot[0].qh.alt = T_END;
    m->slot[0].qh.token = Q_HALTED;
    for (int i = 0; i < 1024; i++) e->frames[i] = dma_addr(&m->slot[0].qh) | T_QH;

    if (e->hcc & 1) wr(e, SEGMENT, 0);
    wr(e, INTR, 0);
    wr(e, PERIODIC, dma_addr(e->frames));
    wr(e, ASYNC, dma_addr(&m->head));
    wr(e, CMD, 8u << 16 | CMD_ASYNC | CMD_PERIODIC | CMD_RUN);
    wr(e, CONFIGFLAG, 1);                                  /* bütün portlar bize */
    if (wait_reg(e, STS, STS_HALTED, 0, 100) < 0) return -1;
    if (e->hcs & (1u << 4))
        for (uint8_t p = 1; p <= hc->ports; p++) wr(e, PORTSC(p), (rd(e, PORTSC(p)) & ~P_W1C) | P_POWER);
    task_sleep_ms(100);
    return 0;
}

/* Test: onay kaybolmuş gibi. Çağıran denetleyici kilidini tutar */
static void ehci_lose_ack(usb_hc_t *hc) {
    ehci_t *e = (ehci_t *)hc->priv;
    if (unlink_work(hc) == 0) e->linked = 2;
}

static const usb_hc_ops_t g_ehci_ops = {
    .start = ehci_start, .control = ehci_control, .bulk = ehci_bulk, .intr_open = ehci_intr_open, .intr_close = ehci_intr_close,
    .poll = ehci_poll, .port_connected = ehci_port_connected, .port_reset = ehci_port_reset,
    .lose_ack = ehci_lose_ack,
};

void ehci_probe(const pci_device_t *pci) {
    static ehci_t s_ehci[USB_MAX_HCS];
    static uint32_t s_count;
    if (s_count == USB_MAX_HCS || (pci->bar0 & 1) || !(pci->bar0 & ~0xFu)) return;
    ehci_t *e = &s_ehci[s_count];
    volatile uint8_t *cap = (volatile uint8_t *)vmm_map_mmio(pci->bar0 & ~0xFu, 0x100);
    e->mem    = (ehci_mem_t *)pmm_alloc_dma(1);
    e->frames = (uint32_t *)pmm_alloc_dma(1);
    e->bounce = (uint8_t *)pmm_alloc_dma(BOUNCE / 4096);
    if (!cap || !e->mem || !e->frames || !e->bounce) { kerr("usb", "ehci: out of memory"); return; }
    for (int i = 0; i < 1024; i++) ((uint32_t *)e->mem)[i] = 0;
    pci_config_write32(pci->bus, pci->device, pci->function, 0x04,
                       (pci_config_read32(pci->bus, pci->device, pci->function, 0x04) & 0xFFFFu) | 0x0406u);   /* bellek + DMA, INTx kapalı */
    e->pci = *pci;
    e->hcs = *(volatile uint32_t *)(cap + 4);
    e->hcc = *(volatile uint32_t *)(cap + 8);
    e->op  = (volatile uint32_t *)(cap + cap[0]);
    usb_hc_t *hc = usb_add_hc(&g_ehci_ops, e, "ehci");
    if (!hc) return;
    s_count++;
    hc->ports    = e->hcs & 0xF;
    hc->max_bulk = BOUNCE;
    kdbg("usb", "%s: %u:%u.%u mmio 0x%x, %u ports", hc->name, pci->bus, pci->device, pci->function, pci->bar0, hc->ports);
}
