/* =============================================================================
 * ZeruX OS — UHCI (USB 1.1) denetleyici sürücüsü
 * File: kernel/drivers/uhci.c
 * =============================================================================
 * Eski Intel yonga setleri ve QEMU içindir (H55'te yoktur). Hub ve yavaş cihaz kodu
 * QEMU'da bu denetleyiciyle sınanır.
 *
 *   1024 kare -> anchor QH -> interrupt QH'leri -> work QH (kontrol ve bulk, birer birer)
 */
#include "usb.h"
#include "cpu.h"
#include "klog.h"
#include "pmm.h"
#include "ports.h"
#include "task.h"

#define CMD        0x00
#define STS        0x02
#define INTR       0x04
#define FRNUM      0x06
#define FRBASE     0x08
#define SOFMOD     0x0C
#define PORTSC(p)  (uint16_t)(0x10 + ((p) - 1) * 2)
#define LEGSUP     0xC0                  /* PCI ayar alanı: BIOS'un PS/2 öykünmesi */

#define CMD_RUN    0x01
#define CMD_RESET  0x02
#define CMD_GRESET 0x04
#define CMD_CF     0x40
#define CMD_MAXP   0x80
#define STS_HALTED 0x20

#define P_CONNECTED 0x0001
#define P_CHANGED   0x0002
#define P_ENABLED   0x0004
#define P_W1C       0x000A
#define P_LOW       0x0100
#define P_RESET     0x0200

#define L_END    1u
#define L_QH     2u
#define L_DEPTH  4u                      /* QH'nin sıradaki TD'sine aynı karede geç */

#define TD_ACTIVE 0x00800000u
#define TD_STALL  0x00400000u
#define TD_BROKEN 0x00360000u            /* bit doldurma, CRC/süre, babble, tampon */
#define TD_LOW    0x04000000u
#define TD_CERR3  0x18000000u
#define TD_SPD    0x20000000u            /* kısa pakette dur */
#define TD_LEN(cs) (((cs) + 1u) & 0x7FFu)

#define PID_SETUP 0x2D
#define PID_IN    0x69
#define PID_OUT   0xE1

typedef volatile struct { uint32_t link, element, pad[2]; } qh_t;
typedef volatile struct { uint32_t link, cs, token, buf; } td_t;

#define TDS     256
#define BOUNCE  8192u
#define SLOTS   12

typedef struct {
    qh_t     anchor, work;
    uint8_t  setup[16];
    struct { qh_t qh; td_t td; uint8_t buf[64]; } slot[SLOTS];
} uhci_mem_t;

typedef struct {
    uint16_t      io;
    pci_device_t  pci;
    uhci_mem_t   *mem;
    td_t         *td;                    /* TDS adet, bir sayfa */
    uint32_t     *frames;
    uint8_t      *bounce;
    struct {
        const usb_device_t *dev;
        usb_intr_fn         fn;
        void               *ctx;
        uint32_t            cs;
        uint8_t             errors, live;
    } slot[SLOTS];
} uhci_t;

static uint32_t phys(volatile const void *p) { return (uint32_t)(uintptr_t)p; }     /* pmm sayfaları birebir haritalıdır */
static void     barrier(void)                { __asm__ volatile ("" : : : "memory"); }

static uint32_t token(uint8_t pid, const usb_device_t *dev, uint8_t ep, int toggle, uint32_t len) {
    return pid | (uint32_t)dev->address << 8 | (uint32_t)(ep & 0x0F) << 15 | (uint32_t)(toggle & 1) << 19 | ((len - 1) & 0x7FF) << 21;
}

/* ── Kontrol ve bulk ────────────────────────────────────────────────────── */

typedef struct { uhci_t *u; uint16_t frame; } frame_t;
static int frame_passed(void *ctx) {
    frame_t *f = (frame_t *)ctx;
    return ((inw(f->u->io + FRNUM) - f->frame) & 0x3FF) >= 2;
}

/* work'ü durdurur; dönünce denetleyici TD'lere bakmıyor */
static void stop_work(uhci_t *u) {
    if (u->mem->work.element == L_END) return;
    u->mem->work.element = L_END;
    frame_t f = { u, inw(u->io + FRNUM) };
    usb_wait(frame_passed, &f, NULL, 50);
}

typedef struct { uhci_t *u; int n, status, r; } run_t;      /* status: kontrol aktarımının durum TD'si, bulk'ta -1 */

static int run_done(void *ctx) {
    run_t *r = (run_t *)ctx;
    for (int i = 0; i < r->n; i++) {
        uint32_t cs = r->u->td[i].cs, tok = r->u->td[i].token;
        if (cs & TD_ACTIVE) return 0;
        if (cs & TD_STALL) { r->r = cs & TD_BROKEN ? USB_ERR : USB_STALL; return 1; }
        if ((tok & 0xFF) == PID_IN && i != r->status && TD_LEN(cs) < TD_LEN(tok >> 21)) {
            /* Kısa paket: bulk bitti; kontrolde kalan veri TD'leri atlanıp durum evresine geçilir */
            if (r->status < 0) return 1;
            uint32_t st = r->u->td[r->status].cs;
            if (st & TD_ACTIVE) {
                if ((r->u->mem->work.element & ~0xFu) == phys(&r->u->td[i])) r->u->mem->work.element = phys(&r->u->td[r->status]);
                return 0;
            }
            if (st & TD_STALL) r->r = USB_ERR;
            return 1;
        }
    }
    return 1;
}

static int run(uhci_t *u, usb_device_t *dev, int n, int status, uint32_t ms) {
    run_t r = { u, n, status, 0 };
    for (int i = 0; i < n; i++) u->td[i].link = i + 1 < n ? phys(&u->td[i + 1]) | L_DEPTH : L_END;
    barrier();
    u->mem->work.element = phys(&u->td[0]);
    int w = usb_wait(run_done, &r, dev, ms);
    stop_work(u);
    return w < 0 ? w : r.r;
}

/* İşlenen veri TD'lerinin toplam uzunluğu; *packets: başarılı paket sayısı */
static uint32_t moved(const uhci_t *u, int first, int last, uint32_t *packets) {
    uint32_t sum = 0;
    for (int i = first; i <= last; i++) {
        uint32_t cs = u->td[i].cs;
        if (cs & (TD_ACTIVE | TD_STALL)) break;
        sum += TD_LEN(cs);
        if (packets) (*packets)++;
        if (TD_LEN(cs) < TD_LEN(u->td[i].token >> 21)) break;
    }
    return sum;
}

static int uhci_control(usb_hc_t *hc, usb_device_t *dev, const usb_setup_packet_t *setup, void *data, uint32_t ms) {
    uhci_t *u = (uhci_t *)hc->priv;
    uint32_t len = setup->wLength, flags = TD_ACTIVE | TD_CERR3 | (dev->speed == USB_LOW ? TD_LOW : 0);
    int in = (setup->bmRequestType & USB_RT_DIR_IN) != 0, n = 0, toggle = 1;
    if (len > BOUNCE || len / dev->mps0 > TDS - 4) return USB_ERR;
    stop_work(u);
    for (int i = 0; i < 8; i++) u->mem->setup[i] = ((const uint8_t *)setup)[i];
    for (uint32_t i = 0; !in && i < len; i++) u->bounce[i] = ((const uint8_t *)data)[i];

    u->td[n].token = token(PID_SETUP, dev, 0, 0, 8);
    u->td[n].buf   = phys(u->mem->setup);
    u->td[n++].cs  = flags;
    for (uint32_t at = 0; at < len; toggle ^= 1) {
        uint32_t now = len - at > dev->mps0 ? dev->mps0 : len - at;
        u->td[n].token = token(in ? PID_IN : PID_OUT, dev, 0, toggle, now);
        u->td[n].buf   = phys(u->bounce) + at;
        u->td[n++].cs  = flags | (in ? TD_SPD : 0);
        at += now;
    }
    u->td[n].token = token(in && len ? PID_OUT : PID_IN, dev, 0, 1, 0);
    u->td[n].buf   = 0;
    u->td[n++].cs  = flags;

    int r = run(u, dev, n, n - 1, ms);
    if (r < 0) return r;
    r = (int)moved(u, 1, n - 2, NULL);
    for (int i = 0; in && i < r; i++) ((uint8_t *)data)[i] = u->bounce[i];
    return r;
}

static int uhci_bulk(usb_hc_t *hc, usb_device_t *dev, usb_ep_t *ep, void *data, uint32_t len, uint32_t ms) {
    uhci_t *u = (uhci_t *)hc->priv;
    int in = (ep->addr & 0x80) != 0;
    uint8_t *p = (uint8_t *)data;
    uint32_t total = 0;
    if (ep->mps > 64) return USB_ERR;
    do {
        uint32_t part = len - total, n = 0, packets = 0, most = ep->mps * (TDS - 2u);
        if (part > BOUNCE) part = BOUNCE;
        if (part > most) part = most;
        stop_work(u);
        for (uint32_t i = 0; !in && i < part; i++) u->bounce[i] = p[total + i];
        for (uint32_t at = 0; !n || at < part; n++) {
            uint32_t now = part - at > ep->mps ? ep->mps : part - at;
            u->td[n].token = token(in ? PID_IN : PID_OUT, dev, ep->addr, ep->toggle ^ (n & 1), now);
            u->td[n].buf   = phys(u->bounce) + at;
            u->td[n].cs    = TD_ACTIVE | TD_CERR3 | (in ? TD_SPD : 0);
            at += now;
        }
        int r = run(u, dev, (int)n, -1, ms);
        uint32_t got = moved(u, 0, (int)n - 1, &packets);
        ep->toggle ^= packets & 1;
        if (r < 0) return r;
        for (uint32_t i = 0; in && i < got; i++) p[total + i] = u->bounce[i];
        total += got;
        if (got < part) break;
    } while (total < len);
    return (int)total;
}

/* ── Interrupt ──────────────────────────────────────────────────────────── */

static int uhci_intr_open(usb_hc_t *hc, usb_device_t *dev, const usb_ep_t *ep, usb_intr_fn fn, void *ctx) {
    uhci_t *u = (uhci_t *)hc->priv;
    int s = 0;
    while (s < SLOTS && u->slot[s].dev) s++;
    if (s == SLOTS || !(ep->addr & 0x80) || ep->mps > 64) return -1;
    u->slot[s].dev = dev;
    u->slot[s].fn  = fn;
    u->slot[s].ctx = ctx;
    u->slot[s].cs  = TD_ACTIVE | TD_CERR3 | TD_SPD | (dev->speed == USB_LOW ? TD_LOW : 0);
    u->slot[s].errors = 0;
    td_t *td  = &u->mem->slot[s].td;
    qh_t *qh  = &u->mem->slot[s].qh;
    td->link  = L_END;
    td->token = token(PID_IN, dev, ep->addr, 0, ep->mps);
    td->buf   = phys(u->mem->slot[s].buf);
    td->cs    = u->slot[s].cs;
    qh->element = phys(td);
    qh->link    = u->mem->anchor.link;
    barrier();
    u->mem->anchor.link = phys(qh) | L_QH;
    u->slot[s].live = 1;
    return 0;
}

static void uhci_intr_close(usb_hc_t *hc, const usb_device_t *dev) {
    uhci_t *u = (uhci_t *)hc->priv;
    for (int s = 0; s < SLOTS; s++) {
        if (u->slot[s].dev != dev) continue;
        qh_t *qh = &u->mem->slot[s].qh;
        uint32_t fl = irq_save(), me = phys(qh) | L_QH;
        u->slot[s].live = 0;
        if (u->mem->anchor.link == me) u->mem->anchor.link = qh->link;
        for (int i = 0; i < SLOTS; i++) if (u->mem->slot[i].qh.link == me) u->mem->slot[i].qh.link = qh->link;
        irq_restore(fl);
        task_sleep_ms(10);               /* denetleyici en geç bir karede (1 ms) ondan çıkar */
        qh->link = 0;
        u->slot[s].dev = NULL;
    }
}

static void uhci_poll(usb_hc_t *hc) {
    uhci_t *u = (uhci_t *)hc->priv;
    for (int s = 0; s < SLOTS; s++) {
        if (!u->slot[s].live) continue;
        td_t *td = &u->mem->slot[s].td;
        uint32_t cs = td->cs;
        if (cs & TD_ACTIVE) continue;
        if (!(cs & TD_STALL)) {
            u->slot[s].errors = 0;
            u->slot[s].fn(u->slot[s].ctx, u->mem->slot[s].buf, TD_LEN(cs));
            td->token ^= 1u << 19;       /* yalnızca başarılı pakette */
        } else if (++u->slot[s].errors > 50) {
            u->slot[s].live = 0;         /* yanıt vermiyor; çekildiyse usbd birazdan kaldırır */
            continue;
        }
        td->cs = u->slot[s].cs;
        barrier();
        u->mem->slot[s].qh.element = phys(td);
    }
}

/* ── Portlar ve açılış ──────────────────────────────────────────────────── */

static int uhci_port_connected(usb_hc_t *hc, uint8_t port, int *changed) {
    uhci_t *u = (uhci_t *)hc->priv;
    uint16_t v = inw(u->io + PORTSC(port));
    *changed = (v & P_CHANGED) != 0;
    if (*changed) outw(u->io + PORTSC(port), (uint16_t)((v & ~P_W1C) | P_CHANGED));
    return (v & P_CONNECTED) != 0;
}

static int uhci_port_reset(usb_hc_t *hc, uint8_t port, usb_speed_t *speed) {
    uhci_t *u = (uhci_t *)hc->priv;
    uint16_t at = u->io + PORTSC(port);
    outw(at, P_RESET);
    task_sleep_ms(60);
    outw(at, 0);
    task_sleep_ms(10);
    outw(at, P_ENABLED | P_W1C);
    task_sleep_ms(20);
    uint16_t v = inw(at);
    if (!(v & P_CONNECTED) || !(v & P_ENABLED)) return -1;
    *speed = v & P_LOW ? USB_LOW : USB_FULL;
    return 0;
}

static int uhci_start(usb_hc_t *hc) {
    uhci_t *u = (uhci_t *)hc->priv;
    const pci_device_t *p = &u->pci;
    pci_config_write32(p->bus, p->device, p->function, LEGSUP, 0x8F00);      /* BIOS öykünmesi kapalı */
    outw(u->io + CMD, CMD_GRESET);
    task_sleep_ms(20);
    outw(u->io + CMD, 0);
    task_sleep_ms(10);
    outw(u->io + CMD, CMD_RESET);
    for (int i = 0; inw(u->io + CMD) & CMD_RESET; i++) { if (i == 10) return -1; task_sleep_ms(10); }

    u->mem->work.link      = L_END;
    u->mem->work.element   = L_END;
    u->mem->anchor.link    = phys(&u->mem->work) | L_QH;
    u->mem->anchor.element = L_END;
    for (int i = 0; i < 1024; i++) u->frames[i] = phys(&u->mem->anchor) | L_QH;
    outw(u->io + INTR, 0);
    outw(u->io + FRNUM, 0);
    outl(u->io + FRBASE, phys(u->frames));
    outb(u->io + SOFMOD, 0x40);
    outw(u->io + CMD, CMD_RUN | CMD_CF | CMD_MAXP);
    task_sleep_ms(100);
    return inw(u->io + STS) & STS_HALTED ? -1 : 0;
}

static const usb_hc_ops_t g_uhci_ops = {
    .start = uhci_start, .control = uhci_control, .bulk = uhci_bulk, .intr_open = uhci_intr_open, .intr_close = uhci_intr_close,
    .poll = uhci_poll, .port_connected = uhci_port_connected, .port_reset = uhci_port_reset,
};

void uhci_probe(const pci_device_t *pci) {
    static uhci_t s_uhci[USB_MAX_HCS];
    static uint32_t s_count;
    if (s_count == USB_MAX_HCS || !(pci->bar4 & 1)) return;
    uhci_t *u = &s_uhci[s_count];
    u->io     = (uint16_t)(pci->bar4 & 0xFFFCu);
    u->pci    = *pci;
    u->mem    = (uhci_mem_t *)pmm_alloc_block();
    u->td     = (td_t *)pmm_alloc_block();
    u->frames = (uint32_t *)pmm_alloc_block();
    u->bounce = (uint8_t *)pmm_alloc_blocks(BOUNCE / 4096);
    _Static_assert(sizeof(uhci_mem_t) <= 4096 && sizeof(td_t) * TDS == 4096, "UHCI yapilari birer sayfaya sigmali");
    if (!u->mem || !u->td || !u->frames || !u->bounce) { kerr("usb", "uhci: out of memory"); return; }
    for (int i = 0; i < 1024; i++) ((uint32_t *)u->mem)[i] = 0;
    pci_config_write32(pci->bus, pci->device, pci->function, 0x04,
                       (pci_config_read32(pci->bus, pci->device, pci->function, 0x04) & 0xFFFFu) | 0x0405u);   /* I/O + DMA, INTx kapalı */
    usb_hc_t *hc = usb_add_hc(&g_uhci_ops, u, "uhci");
    if (!hc) return;
    s_count++;
    hc->ports    = 2;
    hc->max_bulk = 65536;
    kdbg("usb", "%s: %u:%u.%u io 0x%x", hc->name, pci->bus, pci->device, pci->function, u->io);
}
