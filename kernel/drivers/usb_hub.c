/* =============================================================================
 * ZeruX OS — USB hub sürücüsü
 * File: kernel/drivers/usb_hub.c
 * =============================================================================
 * H55'te her EHCI portunun arkasında anakarta gömülü bir hub vardır (rate matching hub):
 * bu sürücü olmadan o makinede hiçbir USB cihazı görünmez.
 */
#include "usb.h"
#include "klog.h"
#include "task.h"
#include "timer.h"

#define MAX_HUBS 8
#define FULL_SCAN_MS 2000u               /* değişiklik bildirimi kaçarsa diye */

/* Hub port özellikleri ve durum bitleri (USB 2.0 11.24) */
#define PORT_RESET        4
#define PORT_POWER        8
#define C_PORT_CONNECTION 16
#define C_PORT_RESET      20
#define ST_CONNECTED      0x0001u
#define ST_ENABLED        0x0002u
#define ST_LOW            0x0200u
#define ST_HIGH           0x0400u

#define RT_PORT (USB_RT_TYPE_CLASS | USB_RT_RECIP_OTHER)

typedef struct {
    usb_device_t     *dev;               /* NULL: boş yuva */
    uint8_t           ports;
    volatile uint32_t changed;           /* bit n: n. port (kesmede kurulur) */
    uint32_t          failed, scanned_ms;
} hub_t;

static hub_t g_hub[MAX_HUBS];

static void on_change(void *ctx, const uint8_t *data, uint32_t len) {
    hub_t *h = (hub_t *)ctx;
    for (uint32_t i = 0; i < len && i < 2; i++) h->changed |= (uint32_t)data[i] << (i * 8);
}

static int port_feature(usb_device_t *hub, uint8_t req, uint16_t feature, uint8_t port) {
    return usb_control(hub, RT_PORT, req, feature, port, NULL, 0);
}

/* 0 | -1. Alt 16 bit durum, üst 16 bit değişiklikler */
static int port_status(usb_device_t *hub, uint8_t port, uint32_t *st) {
    uint8_t b[4];
    if (usb_control(hub, RT_PORT | USB_RT_DIR_IN, USB_REQ_GET_STATUS, 0, port, b, 4) < 4) return -1;
    *st = b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    return 0;
}

int usb_hub_connected(usb_device_t *hub, uint8_t port, int *changed) {
    uint32_t st;
    *changed = 0;
    if (port_status(hub, port, &st) < 0) return -1;
    for (uint16_t f = C_PORT_CONNECTION; f <= C_PORT_RESET; f++)
        if (st & (1u << f)) port_feature(hub, USB_REQ_CLEAR_FEATURE, f, port);
    *changed = (st >> C_PORT_CONNECTION) & 1;
    return (st & ST_CONNECTED) != 0;
}

int usb_hub_reset(usb_device_t *hub, uint8_t port, usb_speed_t *speed) {
    uint32_t st = 0;
    if (port_feature(hub, USB_REQ_SET_FEATURE, PORT_RESET, port) < 0) return -1;
    for (int i = 0; ; i++) {
        task_sleep_ms(20);
        if (i == 25 || port_status(hub, port, &st) < 0) return -1;
        if (st & (1u << C_PORT_RESET)) break;
    }
    port_feature(hub, USB_REQ_CLEAR_FEATURE, C_PORT_RESET, port);
    task_sleep_ms(20);                   /* sıfırlamadan sonra toparlanma: 10 ms */
    if (!(st & ST_CONNECTED) || !(st & ST_ENABLED)) return -1;
    *speed = st & ST_HIGH ? USB_HIGH : st & ST_LOW ? USB_LOW : USB_FULL;
    return 0;
}

static void *hub_attach(usb_device_t *dev, const usb_iface_t *iface) {
    uint8_t d[16];
    hub_t *h = NULL;
    if (iface->cls != USB_CLASS_HUB) return NULL;
    if (dev->depth >= USB_MAX_DEPTH) { kwarn("usb", "hub chain too deep, ignored"); return NULL; }
    for (int i = 0; i < MAX_HUBS && !h; i++) if (!g_hub[i].dev) h = &g_hub[i];
    if (!h) { kwarn("usb", "too many hubs (%u)", (uint32_t)MAX_HUBS); return NULL; }
    int n = usb_control(dev, USB_RT_TYPE_CLASS | USB_RT_DIR_IN, USB_REQ_GET_DESCRIPTOR, USB_DESC_HUB << 8, 0, d, sizeof(d));
    if (n < 7 || !d[2]) return NULL;

    h->ports   = d[2] > USB_MAX_PORTS ? USB_MAX_PORTS : d[2];
    h->failed  = 0;
    h->changed = 0xFFFF;                 /* ilk turda hepsine bak */
    h->scanned_ms = timer_get_uptime_ms();
    for (uint8_t p = 1; p <= h->ports; p++) port_feature(dev, USB_REQ_SET_FEATURE, PORT_POWER, p);
    task_sleep_ms(d[5] * 2u + 20);       /* gücün oturması: 2 ms birimle bPwrOn2PwrGood */
    h->dev = dev;
    for (int i = 0; i < iface->neps; i++)
        if (iface->ep[i].type == USB_EP_ATTR_INTERRUPT && (iface->ep[i].addr & 0x80)) {
            if (usb_intr_open(dev, &iface->ep[i], on_change, h) < 0) kdbg("usb", "hub: polling only");
            break;
        }
    kinfo("usb", "%s: hub %u with %u ports", dev->hc->name, dev->address, h->ports);
    return h;
}

static void hub_detach(void *state) { ((hub_t *)state)->dev = NULL; }

void usb_hub_service(void) {
    uint32_t now = timer_get_uptime_ms();
    for (int i = 0; i < MAX_HUBS; i++) {
        hub_t *h = &g_hub[i];
        if (!h->dev) continue;
        int all = now - h->scanned_ms >= FULL_SCAN_MS;
        if (all) h->scanned_ms = now;
        /* Kablo takılırken hub'ın kendisi çekilebilir: h->dev her turda yeniden sorulur */
        for (uint8_t p = 1; h->dev && !h->dev->gone && p <= h->ports; p++) {
            uint32_t bit = 1u << p;
            if (!all && !(h->changed & bit)) continue;
            if (usb_port_busy(h->dev->hc, h->dev, p)) { __sync_fetch_and_or(&h->changed, bit); continue; }
            __sync_fetch_and_and(&h->changed, ~bit);
            int changed, on = usb_hub_connected(h->dev, p, &changed);
            if (on >= 0) usb_port_update(h->dev->hc, h->dev, p, on, changed, &h->failed);
        }
    }
}

const usb_driver_t g_usb_hub_driver = { "hub", hub_attach, hub_detach };
