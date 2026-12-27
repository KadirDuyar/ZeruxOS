/* =============================================================================
 * ZeruX OS — USB klavye ve fare (HID boot protokolü)
 * File: kernel/drivers/usb_hid.c
 * =============================================================================
 * Klavye raporu set 1 scancode'larına çevrilip PS/2 klavyenin girdiği yere verilir
 * (keyboard_feed): düzen, değiştiriciler ve kısayollar iki klavyede de aynıdır.
 */
#include <stddef.h>
#include "usb.h"
#include "cpu.h"
#include "keyboard.h"
#include "klog.h"
#include "mouse.h"

#define MAX_HID     8
#define REPEAT_WAIT 50                   /* kesme sayısı (10 ms): önce 500 ms, sonra 40 ms'de bir */
#define REPEAT_NEXT 4

#define PROTO_KEYBOARD 1
#define PROTO_MOUSE    2
#define X 0x80                           /* E0 önekli tuş */

/* HID kullanım kodu 0x04.. -> set 1 */
static const uint8_t KEY[] = {
    0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,                /* 04 a..m */
    0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,                /* 11 n..z */
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,                                  /* 1E 1..0 */
    0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28, 0x29,          /* 28 Enter..` */
    0x33, 0x34, 0x35, 0x3A,                                                                      /* 36 , . / Caps */
    0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,                      /* 3A F1..F12 */
    X | 0x37, 0x46, 0, X | 0x52, X | 0x47, X | 0x49, X | 0x53, X | 0x4F, X | 0x51,               /* 46 PrtSc..PgDn */
    X | 0x4D, X | 0x4B, X | 0x50, X | 0x48,                                                      /* 4F oklar */
    0x45, X | 0x35, 0x37, 0x4A, 0x4E, X | 0x1C,                                                  /* 53 Num / * - + Enter */
    0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53, 0x56,                      /* 59 1..9 0 . < */
};
static const uint8_t MOD[8] = { 0x1D, 0x2A, 0x38, X | 0x5B, X | 0x1D, 0x36, X | 0x38, X | 0x5C };

typedef struct {
    usb_device_t *dev;                   /* NULL: boş yuva */
    uint8_t       proto, iface;
    uint8_t       last[8];               /* klavyenin önceki raporu */
    uint8_t       repeat, leds;          /* yinelenen tuş (set 1), gönderilmiş ışıklar */
    int32_t       wait;
} hid_t;

static hid_t g_hid[MAX_HID];

static uint8_t set1(uint8_t usage) { return usage >= 4 && usage < 4 + sizeof(KEY) ? KEY[usage - 4] : 0; }

static void send(uint8_t sc, int down, void (*feed)(uint8_t)) {
    if (!sc) return;
    if (sc & X) feed(0xE0);
    feed((uint8_t)((sc & 0x7F) | (down ? 0 : 0x80)));
}

static int has(const uint8_t r[8], uint8_t usage) {
    for (int i = 2; i < 8; i++) if (r[i] == usage) return 1;
    return 0;
}

void usb_kbd_diff(const uint8_t old[8], const uint8_t now[8], void (*feed)(uint8_t sc)) {
    for (int i = 2; i < 8; i++) if (!has(now, old[i])) send(set1(old[i]), 0, feed);
    for (int i = 0; i < 8; i++) if (((old[0] ^ now[0]) >> i) & 1) send(MOD[i], (now[0] >> i) & 1, feed);
    for (int i = 2; i < 8; i++) if (!has(old, now[i])) send(set1(now[i]), 1, feed);
}

static void on_keyboard(void *ctx, const uint8_t *d, uint32_t len) {
    hid_t *h = (hid_t *)ctx;
    if (len < 8 || d[2] == 1) return;                    /* 1: aynı anda çok fazla tuş */
    for (int i = 2; i < 8; i++) {
        uint8_t sc = set1(d[i]);
        if (!sc || has(h->last, d[i])) continue;
        h->repeat = sc == 0x3A || sc == 0x45 ? 0 : sc;   /* Caps ve Num Lock yinelenmez */
        h->wait = REPEAT_WAIT;
    }
    usb_kbd_diff(h->last, d, keyboard_feed);
    int held = 0;
    for (int i = 0; i < 8; i++) { h->last[i] = d[i]; if (i > 1) held |= h->repeat && set1(d[i]) == h->repeat; }
    if (!held) h->repeat = 0;
}

static void on_mouse(void *ctx, const uint8_t *d, uint32_t len) {
    (void)ctx;
    if (len >= 3) mouse_apply((int8_t)d[1], (int8_t)d[2], d[0], len > 3 ? (int8_t)d[3] : 0);
}

void usb_hid_tick(void) {
    for (int i = 0; i < MAX_HID; i++) {
        hid_t *h = &g_hid[i];
        if (!h->dev || !h->repeat || --h->wait > 0) continue;
        h->wait = REPEAT_NEXT;
        send(h->repeat, 1, keyboard_feed);
    }
}

void usb_hid_service(void) {
    for (int i = 0; i < MAX_HID; i++) {
        hid_t *h = &g_hid[i];
        uint8_t leds = keyboard_leds();
        if (!h->dev || h->proto != PROTO_KEYBOARD || h->leds == leds) continue;
        h->leds = leds;                                  /* ışığı olmayan klavye reddeder: bir kez denenir */
        usb_control(h->dev, USB_RT_TYPE_CLASS | USB_RT_RECIP_IFACE, 0x09, 0x0200, h->iface, &leds, 1);
    }
}

static void *hid_attach(usb_device_t *dev, const usb_iface_t *iface) {
    const uint8_t rt = USB_RT_TYPE_CLASS | USB_RT_RECIP_IFACE;
    hid_t *h = NULL;
    if (iface->cls != USB_CLASS_HID || iface->sub != 1 || (iface->proto != PROTO_KEYBOARD && iface->proto != PROTO_MOUSE)) return NULL;
    for (int i = 0; i < MAX_HID && !h; i++) if (!g_hid[i].dev) h = &g_hid[i];
    if (!h) { kwarn("usb", "too many keyboards and mice (%u)", (uint32_t)MAX_HID); return NULL; }
    usb_control(dev, rt, 0x0B, 0, iface->number, NULL, 0);           /* SET_PROTOCOL: boot */
    usb_control(dev, rt, 0x0A, 0, iface->number, NULL, 0);           /* SET_IDLE: yalnızca değişince bildir */
    *h = (hid_t){ .proto = iface->proto, .iface = iface->number, .leds = 0xFF };
    int kbd = iface->proto == PROTO_KEYBOARD;
    for (int i = 0; i < iface->neps; i++) {
        if (iface->ep[i].type != USB_EP_ATTR_INTERRUPT || !(iface->ep[i].addr & 0x80)) continue;
        h->dev = dev;
        if (usb_intr_open(dev, &iface->ep[i], kbd ? on_keyboard : on_mouse, h) < 0) break;
        kinfo("usb", "%s ready", kbd ? "keyboard" : "mouse");
        return h;
    }
    h->dev = NULL;
    kwarn("usb", "%s: no usable interrupt endpoint", kbd ? "keyboard" : "mouse");
    return NULL;
}

static void hid_detach(void *state) {
    static const uint8_t NONE[8];
    hid_t *h = (hid_t *)state;
    uint32_t fl = irq_save();
    if (h->proto == PROTO_KEYBOARD) usb_kbd_diff(h->last, NONE, keyboard_feed);      /* basılı tuş takılı kalmasın */
    h->dev = NULL;
    irq_restore(fl);
}

const usb_driver_t g_usb_hid_driver = { "hid", hid_attach, hid_detach };
