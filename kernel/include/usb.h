/* =============================================================================
 * ZeruX OS — USB çekirdeği
 * File: kernel/include/usb.h
 * =============================================================================
 *
 *   sınıf sürücüleri   usb_hub.c · usb_hid.c (klavye, fare) · usb_msc.c (bellek)
 *   çekirdek           usb.c: cihaz ağacı, tanıma, takma/çıkarma ("usbd" görevi)
 *   denetleyiciler     ehci.c (USB 2.0) · uhci.c (USB 1.1)
 *
 * Kurallar:
 *   - Tanıma, takma ve çıkarma yalnızca usbd görevinde yapılır.
 *   - Kontrol ve bulk aktarımı görev bağlamında, bekleyerek yapılır; denetleyici başına
 *     bir kilit vardır. Veri denetleyicinin kalıcı DMA tamponundan geçer: donanıma hiçbir
 *     zaman yığın, heap ya da kullanıcı adresi verilmez.
 *   - Interrupt aktarımı zamanlayıcı kesmesinde (10 ms) yoklanır; geri çağrı kesmede çalışır.
 *   - Cihazdan gelen her şey (tanımlayıcılar, uzunluklar) güvenilmez veridir.
 * =============================================================================
 */

#ifndef USB_H
#define USB_H

#include <stdint.h>
#include <stdbool.h>
#include "pci.h"

/* =============================================================================
 * USB Setup Packet (Control Transfer, 8 byte)
 * ============================================================================= */
typedef struct __attribute__((packed)) {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} usb_setup_packet_t;

/* bmRequestType bit alanları */
#define USB_RT_DIR_OUT       0x00
#define USB_RT_DIR_IN        0x80
#define USB_RT_TYPE_STANDARD 0x00
#define USB_RT_TYPE_CLASS    0x20
#define USB_RT_RECIP_DEVICE  0x00
#define USB_RT_RECIP_IFACE   0x01
#define USB_RT_RECIP_EP      0x02
#define USB_RT_RECIP_OTHER   0x03                /* hub portu */

/* Standart bRequest kodları (USB 2.0 Spec Table 9-4) */
#define USB_REQ_GET_STATUS        0x00
#define USB_REQ_CLEAR_FEATURE     0x01
#define USB_REQ_SET_FEATURE       0x03
#define USB_REQ_SET_ADDRESS       0x05
#define USB_REQ_GET_DESCRIPTOR    0x06
#define USB_REQ_SET_CONFIGURATION 0x09
#define USB_REQ_SET_INTERFACE     0x0B

/* HID sınıfı özel istekleri (HID 1.11 Spec §7.2) */
#define HID_REQ_SET_IDLE          0x0A
#define HID_REQ_SET_PROTOCOL      0x0B
#define HID_PROTOCOL_BOOT         0x00

/* Descriptor tipleri */
#define USB_DESC_DEVICE           0x01
#define USB_DESC_CONFIGURATION    0x02
#define USB_DESC_STRING           0x03
#define USB_DESC_INTERFACE        0x04
#define USB_DESC_ENDPOINT         0x05

#define USB_DESC_HUB              0x29

#define USB_CLASS_HID             0x03
#define USB_CLASS_STORAGE         0x08
#define USB_CLASS_HUB             0x09

/* Endpoint bmAttributes alt sınıfları */
#define USB_EP_ATTR_TYPE_MASK     0x03
#define USB_EP_ATTR_BULK          0x02
#define USB_EP_ATTR_INTERRUPT     0x03

/* =============================================================================
 * Standart USB Descriptor Yapıları (USB 2.0 Spec, Chapter 9)
 * ============================================================================= */
typedef struct __attribute__((packed)) {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t bcdUSB;
    uint8_t  bDeviceClass;
    uint8_t  bDeviceSubClass;
    uint8_t  bDeviceProtocol;
    uint8_t  bMaxPacketSize0;
    uint16_t idVendor;
    uint16_t idProduct;
    uint16_t bcdDevice;
    uint8_t  iManufacturer;
    uint8_t  iProduct;
    uint8_t  iSerialNumber;
    uint8_t  bNumConfigurations;
} usb_device_descriptor_t;

typedef struct __attribute__((packed)) {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t wTotalLength;
    uint8_t  bNumInterfaces;
    uint8_t  bConfigurationValue;
    uint8_t  iConfiguration;
    uint8_t  bmAttributes;
    uint8_t  bMaxPower;
} usb_config_descriptor_t;

typedef struct __attribute__((packed)) {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bInterfaceNumber;
    uint8_t  bAlternateSetting;
    uint8_t  bNumEndpoints;
    uint8_t  bInterfaceClass;
    uint8_t  bInterfaceSubClass;
    uint8_t  bInterfaceProtocol;
    uint8_t  iInterface;
} usb_interface_descriptor_t;

typedef struct __attribute__((packed)) {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bEndpointAddress;   /* bit7 = yön (1=IN), bit3:0 = endpoint no */
    uint8_t  bmAttributes;
    uint16_t wMaxPacketSize;
    uint8_t  bInterval;
} usb_endpoint_descriptor_t;

/* ── Cihaz ve uç nokta ──────────────────────────────────────────────────── */

typedef enum { USB_FULL = 0, USB_LOW = 1, USB_HIGH = 2 } usb_speed_t;     /* EHCI EPS alanıyla aynı */

/* Aktarım sonucu: >= 0 bayt, yoksa */
#define USB_ERR      (-1)                /* cihaz yanıt vermiyor ya da veri bozuk */
#define USB_STALL    (-2)                /* cihaz isteği reddetti */
#define USB_TIMEOUT  (-3)
#define USB_GONE     (-4)                /* cihaz çıkarıldı */

#define USB_MAX_DEVICES 24
#define USB_MAX_IFACES  6
#define USB_MAX_EPS     4
#define USB_MAX_PORTS   15
#define USB_MAX_DEPTH   5                /* USB 2.0: kök ile cihaz arasında en çok 5 hub */

typedef struct {
    uint8_t  addr;                       /* bit7: IN, bit3..0: numara */
    uint8_t  type;                       /* USB_EP_ATTR_* */
    uint8_t  toggle;                     /* sıradaki DATA0/DATA1 (yalnızca bulk) */
    uint16_t mps;                        /* en büyük paket */
} usb_ep_t;

typedef struct {
    uint8_t  number, cls, sub, proto, neps;
    usb_ep_t ep[USB_MAX_EPS];
} usb_iface_t;

struct usb_hc;
struct usb_device;

/* Sınıf sürücüsü. attach: arayüzü sahiplenir; NULL = benim değil ya da çalışmadı.
 * detach: cihaz artık yok (dev->gone kurulmuş); dönünce dev bir daha kullanılmaz. */
typedef struct {
    const char *name;
    void     *(*attach)(struct usb_device *dev, const usb_iface_t *iface);
    void      (*detach)(void *state);
} usb_driver_t;

typedef struct usb_device {
    uint8_t            used, address, port, depth;
    volatile uint8_t   gone;
    usb_speed_t        speed;
    uint16_t           mps0;
    uint8_t            tt_hub, tt_port;  /* yavaş cihaz hızlı hub'ın arkasındaysa çeviriyi yapan hub */
    uint16_t           vendor, product;
    uint8_t            cls, proto, config;       /* ilk arayüzün türü; config: seçilen yapılandırma */
    char               name[32];         /* aygıtın kendi bildirdiği ad (yazdırılabilir ASCII) ya da "" */
    struct usb_hc     *hc;
    struct usb_device *parent;           /* NULL: denetleyicinin kendi portu */
    struct { const usb_driver_t *drv; void *state; } bind[USB_MAX_IFACES];
} usb_device_t;

/* ── Denetleyici ────────────────────────────────────────────────────────── */

typedef void (*usb_intr_fn)(void *ctx, const uint8_t *data, uint32_t len);

typedef struct {
    int  (*start)(struct usb_hc *hc);    /* BIOS'tan devral, sıfırla, çalıştır: 0 | -1 */
    int  (*control)(struct usb_hc *hc, usb_device_t *dev, const usb_setup_packet_t *setup, void *data, uint32_t ms);
    int  (*bulk)(struct usb_hc *hc, usb_device_t *dev, usb_ep_t *ep, void *data, uint32_t len, uint32_t ms);
    int  (*intr_open)(struct usb_hc *hc, usb_device_t *dev, const usb_ep_t *ep, usb_intr_fn fn, void *ctx);
    void (*intr_close)(struct usb_hc *hc, const usb_device_t *dev);      /* cihazın bütün uçları */
    void (*poll)(struct usb_hc *hc);     /* zamanlayıcı kesmesi */
    int  (*port_connected)(struct usb_hc *hc, uint8_t port, int *changed);
    int  (*port_reset)(struct usb_hc *hc, uint8_t port, usb_speed_t *speed);
    void (*lose_ack)(struct usb_hc *hc); /* yalnızca test; NULL olabilir */
} usb_hc_ops_t;

typedef struct usb_hc {
    const usb_hc_ops_t *ops;
    void              *priv;
    char               name[8];
    uint8_t            ports;
    volatile uint8_t   running;          /* 0: başlamadı ya da durdu (usbd yeniden başlatır) */
    uint8_t            restarts;
    uint32_t           max_bulk;         /* bir bulk çağrısında en çok bayt */
    uint32_t           failed;           /* tanınamayan cihazın durduğu portlar (bit) */
    uint32_t           addr_used[4];     /* 1..127 */
    struct task * volatile owner;        /* aktarım kilidi */
} usb_hc_t;

#define USB_MAX_HCS 6

/* Sürücüler açılışta denetleyiciyi bulup kaydeder: yalnızca bellek ve MMIO haritası */
usb_hc_t *usb_add_hc(const usb_hc_ops_t *ops, void *priv, const char *kind);
void      ehci_probe(const pci_device_t *pci);
void      uhci_probe(const pci_device_t *pci);

/* ── API ────────────────────────────────────────────────────────────────── */

void usb_init(void);                     /* denetleyicileri bul, usbd'yi başlat */
void usb_poll(void);                     /* zamanlayıcı kesmesi */
void usb_release_locks_of(struct task *t);
const char *usb_kind(const usb_device_t *dev);      /* "storage", "keyboard", "mouse", "hub"...; bilinmiyorsa "device" */
int  usb_device_info(uint32_t index, usb_device_t *out);     /* lsusb: 1 | 0 (boş yuva) | -1 (bitti) */
const char *usb_speed_name(usb_speed_t s);

/* Bekleyerek aktarım (usb.c kilidi alır) */
int  usb_control(usb_device_t *dev, uint8_t type, uint8_t req, uint16_t value, uint16_t index, void *data, uint16_t len);
/* Panik sonrası: kesmesiz, kilitsiz, en çok 200 ms. Bir kez çağrılınca USB artık olağan kullanılamaz */
int  usb_control_panic(usb_device_t *dev, uint8_t type, uint8_t req, uint16_t value, uint16_t index, void *data, uint16_t len);
int  usb_bulk(usb_device_t *dev, usb_ep_t *ep, void *data, uint32_t len, uint32_t ms);
int  usb_clear_halt(usb_device_t *dev, usb_ep_t *ep);
/* Yanıt vermeyen cihazın portunu sıfırlar, aynı adres ve ayarla geri getirir: 0 | -1.
 * Uçların sıra bitini (toggle) çağıran sıfırlar. Kesme ucu açık cihazda kullanılmaz. */
int  usb_device_reset(usb_device_t *dev);
int  usb_port_busy(const usb_hc_t *hc, const usb_device_t *parent, uint8_t port);     /* şu an sıfırlanıyor */
int  usb_lose_ack(usb_device_t *dev);    /* yalnızca test: 0 | -1 (denetleyici desteklemiyor) */
int  usb_intr_open(usb_device_t *dev, const usb_ep_t *ep, usb_intr_fn fn, void *ctx);

/* done(ctx) != 0 olana kadar bekler: 0 | USB_TIMEOUT | USB_GONE. Önce sırasını vererek, 30 ms sonra uyuyarak */
int  usb_wait(int (*done)(void *ctx), void *ctx, const usb_device_t *dev, uint32_t ms);

extern uint64_t g_usb_ack_ns;            /* ölçüm sayaçları */
extern uint32_t g_usb_yields;

/* Kök port ve hub portu ortak: bağlantı durumuna göre cihazı tanır ya da kaldırır */
void usb_port_update(usb_hc_t *hc, usb_device_t *parent, uint8_t port, int connected, int changed, uint32_t *failed);

/* Yapılandırma tanımlayıcısını denetleyerek ayrıştırır (yalnızca ayar 0). Arayüz sayısı */
int  usb_parse_config(const uint8_t *buf, uint32_t len, usb_iface_t *out, int max);

/* Sınıf sürücüleri */
extern const usb_driver_t g_usb_hub_driver, g_usb_hid_driver, g_usb_msc_driver;
struct blk_dev;
int  usb_msc_test_reset(const struct blk_dev *b);          /* test: portunu sıfırla */
usb_device_t *usb_msc_device(const struct blk_dev *b);     /* test: bu disk USB bellekse cihazı, değilse NULL */
void usb_hub_service(void);              /* usbd: port değişiklikleri */
int  usb_hub_connected(usb_device_t *hub, uint8_t port, int *changed);
int  usb_hub_reset(usb_device_t *hub, uint8_t port, usb_speed_t *speed);
void usb_hid_service(void);              /* usbd: klavye ışıkları */
void usb_hid_panic_leds(uint8_t leds);   /* panik: bütün USB klavyelerin ışıkları */

/* Farenin rapor biçimi. bit: rapor kimliği baytı dahil başlangıç, size 0: yok */
typedef struct { uint16_t bit; uint8_t size; } usb_field_t;
typedef struct {
    uint8_t     id;                      /* 0: raporda kimlik baytı yok */
    usb_field_t buttons, x, y, wheel;
} usb_mouse_fmt_t;
int     usb_mouse_parse(const uint8_t *desc, uint32_t len, usb_mouse_fmt_t *out);      /* 0 | -1: fare raporu yok */
int32_t usb_field(const uint8_t *report, uint32_t len, usb_field_t f, int is_signed);  /* rapora sığmayan alan 0 */
void usb_hid_tick(void);                 /* kesme: basılı tutulan tuşun yinelenmesi */

/* HID klavye raporu (8 bayt) -> set 1 scancode'ları; öncekiyle fark kadar feed çağrılır */
void usb_kbd_diff(const uint8_t old[8], const uint8_t now[8], void (*feed)(uint8_t sc));

#endif /* USB_H */
