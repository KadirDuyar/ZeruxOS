/* =============================================================================
 * ZeruX OS — USB çekirdeği: cihaz ağacı, tanıma, takma/çıkarma
 * File: kernel/drivers/usb.c
 * =============================================================================
 * Donanım yazmacına dokunmaz. Kurallar için bkz. usb.h.
 */
#include "usb.h"
#include "boot_cfg.h"
#include "cpu.h"
#include "klog.h"
#include "events.h"
#include "ports.h"
#include "scheduler.h"
#include "task.h"
#include "timer.h"

static usb_hc_t     g_hc[USB_MAX_HCS];
static uint32_t     g_hcs;
static usb_device_t g_dev[USB_MAX_DEVICES];

static const usb_driver_t *const g_drivers[] = { &g_usb_hub_driver, &g_usb_hid_driver, &g_usb_msc_driver };

static void zero(void *p, uint32_t n) { for (uint32_t i = 0; i < n; i++) ((uint8_t *)p)[i] = 0; }

const char *usb_speed_name(usb_speed_t s) { return s == USB_HIGH ? "480 Mb/s" : s == USB_FULL ? "12 Mb/s" : "1.5 Mb/s"; }

/* ── Aktarım ────────────────────────────────────────────────────────────── */

static int g_panic;                      /* saat ve zamanlayıcı durdu: beklerken yalnızca say */

uint32_t g_usb_yields;                   /* 1 ms içinde bitmeyip işlemciyi bırakan beklemeler (test_usb_speed) */

int usb_wait(int (*done)(void *), void *ctx, const usb_device_t *dev, uint32_t ms) {
    if (g_panic) {
        for (uint32_t us = 0; us < ms * 1000; us++, inb(0x80)) if (done(ctx)) return 0;
        return USB_TIMEOUT;
    }
    uint32_t fl = irq_save(), start = timer_get_uptime_ms();
    int r = 0;
    /* Sistem çağrıları kesmeler kapalı çalışır; burada kapalı kalsaydı saat ilerlemez, yanıt
     * vermeyen aygıtın süresi hiç dolmazdı. Çağıran için uyumaktan farkı yoktur. */
    cpu_sti();
    for (int spin = 0; !done(ctx); spin++) {
        uint32_t t = timer_get_uptime_ms() - start;
        if (dev && dev->gone) { r = USB_GONE; break; }
        if (t > ms) { r = USB_TIMEOUT; break; }
        /* Aktarımların çoğu 1 ms'den kısa sürer: işlemciyi hemen bırakmak 10 ms'lik bir dilim kaybettirirdi */
        if (spin < 1000) inb(0x80);              /* boş port: yaklaşık 1 us */
        else if (t < 30) { g_usb_yields++; schedule(); }
        else             task_sleep_ms(10);
    }
    irq_restore(fl);
    return r;
}

static void hc_lock(usb_hc_t *hc) {
    for (;;) {
        uint32_t fl = irq_save();
        int free = !hc->owner;
        if (free) hc->owner = task_get_current();
        irq_restore(fl);
        if (free) return;
        task_sleep_ms(10);
    }
}

static void hc_unlock(usb_hc_t *hc) { hc->owner = NULL; }

/* Sıfırlanan cihaz 0 adresini dinler: aynı anda en çok bir tane olabilir */
static task_t       *volatile g_reset_owner;
static usb_device_t *volatile g_reset_dev;      /* tanınmış bir cihaz sıfırlanıyorsa */

static void reset_lock(usb_device_t *dev) {
    for (;;) {
        uint32_t fl = irq_save();
        int free = !g_reset_owner;
        if (free) { g_reset_owner = task_get_current(); g_reset_dev = dev; }
        irq_restore(fl);
        if (free) return;
        task_sleep_ms(10);
    }
}

static void reset_unlock(void) {
    uint32_t fl = irq_save();
    if (g_reset_owner == task_get_current()) { g_reset_dev = NULL; g_reset_owner = NULL; }
    irq_restore(fl);
}

int usb_port_busy(const usb_hc_t *hc, const usb_device_t *parent, uint8_t port) {
    const usb_device_t *d = g_reset_dev;
    return d && d->hc == hc && d->parent == parent && d->port == port;
}

/* Yarıda kalan aktarım, bir sonrakinin başında denetleyiciden sökülür */
void usb_release_locks_of(task_t *t) {
    if (t && g_reset_owner == t) { g_reset_dev = NULL; g_reset_owner = NULL; }
    for (uint32_t i = 0; t && i < g_hcs; i++) if (g_hc[i].owner == t) g_hc[i].owner = NULL;
}

int usb_control(usb_device_t *dev, uint8_t type, uint8_t req, uint16_t value, uint16_t index, void *data, uint16_t len) {
    usb_setup_packet_t s = { type, req, value, index, len };
    if (dev->gone) return USB_GONE;
    hc_lock(dev->hc);
    int r = dev->hc->ops->control(dev->hc, dev, &s, data, 1000);
    hc_unlock(dev->hc);
    return r;
}

int usb_control_panic(usb_device_t *dev, uint8_t type, uint8_t req, uint16_t value, uint16_t index, void *data, uint16_t len) {
    usb_setup_packet_t s = { type, req, value, index, len };
    g_panic = 1;
    return dev->gone || !dev->hc->running ? USB_GONE : dev->hc->ops->control(dev->hc, dev, &s, data, 200);
}

int usb_bulk(usb_device_t *dev, usb_ep_t *ep, void *data, uint32_t len, uint32_t ms) {
    if (dev->gone) return USB_GONE;
    if (len > dev->hc->max_bulk) return USB_ERR;
    hc_lock(dev->hc);
    int r = dev->hc->ops->bulk(dev->hc, dev, ep, data, len, ms);
    hc_unlock(dev->hc);
    return r;
}

int usb_clear_halt(usb_device_t *dev, usb_ep_t *ep) {
    int r = usb_control(dev, USB_RT_DIR_OUT | USB_RT_RECIP_EP, USB_REQ_CLEAR_FEATURE, 0, ep->addr, NULL, 0);
    if (r >= 0) ep->toggle = 0;
    return r;
}

int usb_lose_ack(usb_device_t *dev) {
    if (!dev->hc->ops->lose_ack) return -1;
    hc_lock(dev->hc);
    dev->hc->ops->lose_ack(dev->hc);
    hc_unlock(dev->hc);
    return 0;
}

int usb_intr_open(usb_device_t *dev, const usb_ep_t *ep, usb_intr_fn fn, void *ctx) {
    return dev->hc->ops->intr_open(dev->hc, dev, ep, fn, ctx);
}

/* ── Tanımlayıcılar ─────────────────────────────────────────────────────── */

int usb_parse_config(const uint8_t *buf, uint32_t len, usb_iface_t *out, int max) {
    usb_iface_t *cur = NULL;
    int n = 0;
    for (uint32_t at = 0; at + 2 <= len; at += buf[at]) {
        uint32_t l = buf[at];
        if (l < 2 || l > len - at) break;
        if (buf[at + 1] == USB_DESC_INTERFACE) {
            const usb_interface_descriptor_t *d = (const usb_interface_descriptor_t *)(buf + at);
            cur = NULL;                                  /* başka ayarın uçları öncekine eklenmesin */
            if (l < sizeof(*d) || d->bAlternateSetting || n >= max) continue;
            cur = &out[n++];
            zero(cur, sizeof(*cur));
            cur->number = d->bInterfaceNumber;
            cur->cls    = d->bInterfaceClass;
            cur->sub    = d->bInterfaceSubClass;
            cur->proto  = d->bInterfaceProtocol;
        } else if (buf[at + 1] == USB_DESC_ENDPOINT && cur && cur->neps < USB_MAX_EPS) {
            const usb_endpoint_descriptor_t *d = (const usb_endpoint_descriptor_t *)(buf + at);
            uint16_t mps = l < sizeof(*d) ? 0 : d->wMaxPacketSize & 0x7FF;
            if (!mps || mps > 1024 || !(d->bEndpointAddress & 0x0F)) continue;
            usb_ep_t *e = &cur->ep[cur->neps++];
            e->addr = d->bEndpointAddress & 0x8F;
            e->type = d->bmAttributes & USB_EP_ATTR_TYPE_MASK;
            e->mps  = mps;
        }
    }
    return n;
}

static int get_descriptor(usb_device_t *dev, uint8_t type, void *buf, uint16_t len) {
    return usb_control(dev, USB_RT_DIR_IN, USB_REQ_GET_DESCRIPTOR, (uint16_t)(type << 8), 0, buf, len);
}

/* ── Cihaz ağacı ────────────────────────────────────────────────────────── */

static usb_device_t *child_of(const usb_hc_t *hc, const usb_device_t *parent, uint8_t port) {
    for (int i = 0; i < USB_MAX_DEVICES; i++)
        if (g_dev[i].used && g_dev[i].hc == hc && g_dev[i].parent == parent && g_dev[i].port == port) return &g_dev[i];
    return NULL;
}

static int port_connected(usb_hc_t *hc, usb_device_t *parent, uint8_t port, int *changed) {
    return parent ? usb_hub_connected(parent, port, changed) : hc->ops->port_connected(hc, port, changed);
}

static void mark_gone(usb_device_t *dev) {
    dev->gone = 1;                                       /* bekleyen aktarımlar hemen bırakır */
    for (int i = 0; i < USB_MAX_DEVICES; i++) if (g_dev[i].used && g_dev[i].parent == dev) mark_gone(&g_dev[i]);
}

const char *usb_kind(const usb_device_t *dev) {
    static const struct { uint8_t cls; const char *name; } KIND[] = {
        { USB_CLASS_STORAGE, "storage" }, { USB_CLASS_HUB, "hub" }, { 0x01, "sound" }, { 0x02, "modem" }, { 0x06, "camera" },
        { 0x07, "printer" }, { 0x0E, "camera" }, { 0xE0, "wireless" },
    };
    if (dev->cls == USB_CLASS_HID) return dev->proto == 1 ? "keyboard" : dev->proto == 2 ? "mouse" : "input";
    for (uint32_t i = 0; i < sizeof(KIND) / sizeof(KIND[0]); i++) if (KIND[i].cls == dev->cls) return KIND[i].name;
    return "device";
}

/* "tür ad" */
static void announce(const usb_device_t *dev, const char *what) {
    char text[48];
    uint32_t n = 0;
    for (const char *p = usb_kind(dev); *p; p++) text[n++] = *p;
    if (dev->name[0]) text[n++] = ' ';
    for (const char *p = dev->name; *p; p++) text[n++] = *p;
    text[n] = '\0';
    kevent("usb", what, text);
}

/* Aygıtın adı isteğe bağlıdır: vermeyen ya da bozuk veren aygıt adsız çalışır */
static void read_name(usb_device_t *dev, uint8_t index) {
    static uint8_t s[255];                               /* yalnızca usbd kullanır */
    uint32_t n = 0;
    int got = index ? usb_control(dev, USB_RT_DIR_IN, USB_REQ_GET_DESCRIPTOR, (uint16_t)(USB_DESC_STRING << 8 | index), 0x0409, s, sizeof(s)) : 0;
    if (got < 4 || s[1] != USB_DESC_STRING) return;
    if (got > s[0]) got = s[0];
    for (int i = 2; i + 1 < got && n < sizeof(dev->name) - 1; i += 2) {
        char c = s[i + 1] || s[i] <= ' ' || s[i] > '~' ? ' ' : (char)s[i];
        if (c != ' ' || (n && dev->name[n - 1] != ' ')) dev->name[n++] = c;
    }
    while (n && dev->name[n - 1] == ' ') n--;
    dev->name[n] = '\0';
}

/* Derinlik en çok USB_MAX_DEPTH */
static void remove_device(usb_device_t *dev) {
    for (int i = 0; i < USB_MAX_DEVICES; i++) if (g_dev[i].used && g_dev[i].parent == dev) remove_device(&g_dev[i]);
    dev->hc->ops->intr_close(dev->hc, dev);              /* önce geri çağrılar dursun */
    for (int i = 0; i < USB_MAX_IFACES; i++) if (dev->bind[i].drv) dev->bind[i].drv->detach(dev->bind[i].state);
    if (dev->address) {
        dev->hc->addr_used[dev->address / 32] &= ~(1u << (dev->address % 32));
        kinfo("usb", "%s: device %u removed", dev->hc->name, dev->address);
        if (dev->config) announce(dev, "detach");
    }
    dev->used = 0;
}

int usb_device_reset(usb_device_t *dev) {
    int r = -1, changed;
    if (g_panic) return -1;
    reset_lock(dev);
    for (int tries = 0; tries < 3 && r < 0 && !dev->gone && dev->hc->running; tries++) {
        usb_speed_t speed;
        if ((dev->parent ? usb_hub_reset(dev->parent, dev->port, &speed) : dev->hc->ops->port_reset(dev->hc, dev->port, &speed)) < 0 ||
            speed != dev->speed) continue;
        /* 0 adresiyle konuşan bir kopya: görev burada öldürülürse dev'in adresi bozulmaz */
        usb_device_t zero_addr = *dev;
        zero_addr.address = 0;
        if (usb_control(&zero_addr, USB_RT_DIR_OUT, USB_REQ_SET_ADDRESS, dev->address, 0, NULL, 0) < 0) continue;
        task_sleep_ms(10);
        r = usb_control(dev, USB_RT_DIR_OUT, USB_REQ_SET_CONFIGURATION, dev->config, 0, NULL, 0) < 0 ? -1 : 0;
    }
    /* Sıfırlama portta "değişti" bitini kurmuş olabilir: usbd bunu çıkarılma sanmasın */
    if (r == 0) port_connected(dev->hc, dev->parent, dev->port, &changed);
    reset_unlock();
    return r;
}

static int assign_address(usb_device_t *dev) {
    uint8_t a = 1;
    while (a < 128 && (dev->hc->addr_used[a / 32] & (1u << (a % 32)))) a++;
    if (a == 128) return -1;
    if (usb_control(dev, USB_RT_DIR_OUT, USB_REQ_SET_ADDRESS, a, 0, NULL, 0) < 0) return -1;
    task_sleep_ms(10);                                   /* USB 2.0 9.2.6.3: adresi alması için 2 ms */
    dev->address = a;
    dev->hc->addr_used[a / 32] |= 1u << (a % 32);
    return 0;
}

/* Sıfırlanmış porttaki cihazı tanır ve sürücülerine verir: 0 | -1 */
static int identify(usb_device_t *dev) {
    static uint8_t cfg[1024];                            /* yalnızca usbd kullanır */
    static usb_iface_t iface[USB_MAX_IFACES];
    usb_device_descriptor_t dd;
    usb_config_descriptor_t *head = (usb_config_descriptor_t *)cfg;

    if (get_descriptor(dev, USB_DESC_DEVICE, &dd, 8) < 8) return -1;     /* paket boyutunu öğrenmek için */
    uint8_t m = dd.bMaxPacketSize0;
    if (m != 8 && m != 16 && m != 32 && m != 64) return -1;
    dev->mps0 = m;
    if (assign_address(dev) < 0) return -1;
    reset_unlock();                                      /* 0 adresi boşaldı; sürücüler sıfırlama isteyebilir */
    if (get_descriptor(dev, USB_DESC_DEVICE, &dd, sizeof(dd)) < (int)sizeof(dd)) return -1;
    dev->vendor  = dd.idVendor;
    dev->product = dd.idProduct;
    dev->cls     = dd.bDeviceClass;

    if (get_descriptor(dev, USB_DESC_CONFIGURATION, cfg, sizeof(*head)) < (int)sizeof(*head)) return -1;
    uint16_t total = head->wTotalLength > sizeof(cfg) ? sizeof(cfg) : head->wTotalLength;
    if (total < sizeof(*head)) return -1;
    int got = get_descriptor(dev, USB_DESC_CONFIGURATION, cfg, total);
    if (got < (int)sizeof(*head)) return -1;
    int n = usb_parse_config(cfg, (uint32_t)got, iface, USB_MAX_IFACES);
    if (usb_control(dev, USB_RT_DIR_OUT, USB_REQ_SET_CONFIGURATION, head->bConfigurationValue, 0, NULL, 0) < 0) return -1;
    dev->config = head->bConfigurationValue;
    if (n && !dev->cls) { dev->cls = iface[0].cls; dev->proto = iface[0].proto; }
    read_name(dev, dd.iProduct);

    char where[8] = "port";
    if (dev->parent) { where[0] = 'h'; where[1] = 'u'; where[2] = 'b'; where[3] = '\0'; }
    kinfo("usb", "%s: device %u on %s %u: %x:%x class %x, %s", dev->hc->name, dev->address, where, dev->port,
          dev->vendor, dev->product, dev->cls, usb_speed_name(dev->speed));

    int bound = 0;
    for (int i = 0; i < n && !dev->gone; i++) {
        for (uint32_t k = 0; k < sizeof(g_drivers) / sizeof(g_drivers[0]) && !dev->bind[i].drv; k++) {
            dev->bind[i].state = g_drivers[k]->attach(dev, &iface[i]);
            if (dev->bind[i].state) { dev->bind[i].drv = g_drivers[k]; bound++; }
        }
    }
    if (!bound) kdbg("usb", "%s: no driver for device %u", dev->hc->name, dev->address);
    if (!dev->gone) announce(dev, bound ? "attach" : "no-driver");
    return 0;
}

static usb_device_t *new_device(usb_hc_t *hc, usb_device_t *parent, uint8_t port, usb_speed_t speed) {
    usb_device_t *dev = NULL;
    for (int i = 0; i < USB_MAX_DEVICES && !dev; i++) if (!g_dev[i].used) dev = &g_dev[i];
    if (!dev) { kwarn("usb", "too many devices (%u)", (uint32_t)USB_MAX_DEVICES); return NULL; }
    zero(dev, sizeof(*dev));
    dev->hc     = hc;
    dev->parent = parent;
    dev->port   = port;
    dev->speed  = speed;
    dev->mps0   = speed == USB_HIGH ? 64 : 8;
    dev->depth  = parent ? parent->depth + 1 : 0;
    if (parent && speed != USB_HIGH) {
        int direct   = parent->speed == USB_HIGH;
        dev->tt_hub  = direct ? parent->address : parent->tt_hub;
        dev->tt_port = direct ? port : parent->tt_port;
    }
    dev->used = 1;
    return dev;
}

void usb_port_update(usb_hc_t *hc, usb_device_t *parent, uint8_t port, int connected, int changed, uint32_t *failed) {
    usb_device_t *dev = child_of(hc, parent, port);
    if (dev && (!connected || changed)) {                /* çekildi ya da hızla değiştirildi */
        mark_gone(dev);
        remove_device(dev);
        dev = NULL;
    }
    if (!connected || changed) *failed &= ~(1u << port);
    if (!connected || dev || (*failed & (1u << port))) return;

    for (int tries = 0; tries < 3; tries++) {
        usb_speed_t speed;
        int again;
        task_sleep_ms(100);                              /* temas otursun (USB 2.0 7.1.7.3) */
        if (port_connected(hc, parent, port, &again) != 1) return;
        reset_lock(NULL);
        if ((parent ? usb_hub_reset(parent, port, &speed) : hc->ops->port_reset(hc, port, &speed)) < 0) { reset_unlock(); continue; }
        if (!(dev = new_device(hc, parent, port, speed))) { reset_unlock(); break; }
        int r = identify(dev);
        reset_unlock();
        if (r == 0) return;
        mark_gone(dev);
        remove_device(dev);
    }
    if (port_connected(hc, parent, port, &changed) != 1) return;         /* başka denetleyiciye devredildi ya da çekildi */
    *failed |= 1u << port;                               /* takılıp çıkarılana kadar yeniden deneme */
    kwarn("usb", "%s: device on %s %u does not respond", hc->name, parent ? "hub port" : "port", port);
    kevent("usb", "failed", NULL);
}

int usb_device_info(uint32_t index, usb_device_t *out) {
    if (index >= USB_MAX_DEVICES) return -1;
    uint32_t fl = irq_save();
    *out = g_dev[index];
    irq_restore(fl);
    return out->used && out->address ? 1 : 0;
}

/* ── usbd ───────────────────────────────────────────────────────────────── */

#define MAX_RESTARTS 5

/* Donanım hatasıyla duran denetleyici: arkasındaki her şey kaldırılır, baştan başlatılınca yeniden tanınır */
static void restart_hc(usb_hc_t *hc) {
    for (int i = 0; i < USB_MAX_DEVICES; i++)
        if (g_dev[i].used && g_dev[i].hc == hc && !g_dev[i].parent) { mark_gone(&g_dev[i]); remove_device(&g_dev[i]); }
    hc->failed = 0;
    if (hc->ops->start(hc) < 0) { kerr("usb", "%s: controller did not restart", hc->name); return; }
    hc->running = 1;
    kwarn("usb", "%s: controller restarted", hc->name);
}

static void usbd_thread(void) {
    for (uint32_t i = 0; i < g_hcs; i++) {
        if (g_hc[i].ops->start(&g_hc[i]) < 0) { kerr("usb", "%s: controller did not start", g_hc[i].name); g_hc[i].restarts = MAX_RESTARTS; continue; }
        g_hc[i].running = 1;
        kinfo("usb", "%s: %u ports", g_hc[i].name, g_hc[i].ports);
    }
    for (;;) {
        for (uint32_t i = 0; i < g_hcs; i++) {
            if (!g_hc[i].running && g_hc[i].restarts < MAX_RESTARTS) { g_hc[i].restarts++; restart_hc(&g_hc[i]); }
            for (uint8_t p = 1; g_hc[i].running && p <= g_hc[i].ports; p++) {
                if (usb_port_busy(&g_hc[i], NULL, p)) continue;
                int changed = 0, on = g_hc[i].ops->port_connected(&g_hc[i], p, &changed);
                usb_port_update(&g_hc[i], NULL, p, on, changed, &g_hc[i].failed);
            }
        }
        usb_hub_service();
        usb_hid_service();
        task_sleep_ms(100);
    }
}

usb_hc_t *usb_add_hc(const usb_hc_ops_t *ops, void *priv, const char *kind) {
    if (g_hcs >= USB_MAX_HCS) return NULL;
    usb_hc_t *hc = &g_hc[g_hcs];
    hc->ops  = ops;
    hc->priv = priv;
    int o = 0;
    for (; kind[o] && o < 6; o++) hc->name[o] = kind[o];
    hc->name[o] = (char)('0' + g_hcs++);
    return hc;
}

void usb_init(void) {
    static int s_started;
    if (s_started++) return;             /* USB bellekten açılışta disk için erkenden çağrıldı */
    if (!boot_cfg_int("usb", 1)) { kinfo("usb", "disabled in boot.cfg"); return; }
    /* Önce USB 2.0: portlar ona bağlanır, yavaş cihazları eşlikçi UHCI'ye kendisi devreder */
    const pci_device_t *p;
    for (uint32_t i = 0; (p = pci_get(i)) != NULL; i++) if (p->class_id == 0x0C && p->subclass_id == 0x03 && p->prog_if == 0x20) ehci_probe(p);
    for (uint32_t i = 0; (p = pci_get(i)) != NULL; i++) if (p->class_id == 0x0C && p->subclass_id == 0x03 && p->prog_if == 0x00) uhci_probe(p);
    if (!g_hcs) { kinfo("usb", "no supported controller"); return; }
    if (!kthread_create(usbd_thread, "usbd")) kerr("usb", "cannot start usbd");
}

void usb_poll(void) {
    for (uint32_t i = 0; i < g_hcs; i++) if (g_hc[i].running) g_hc[i].ops->poll(&g_hc[i]);
    usb_hid_tick();
}
