/* =============================================================================
 * ZeruX OS — USB bellek (Mass Storage, Bulk-Only Transport)
 * File: kernel/drivers/usb_msc.c
 * =============================================================================
 * Her komut üç adımdır: CBW (komut) -> veri -> CSW (sonuç). Bellek takılınca ilk FAT32
 * bölümü /disk/usbN olarak bağlanır. Komutları aygıtın kilidi (blk.c) sıraya sokar.
 * Yanıt vermeyen bellek önce sınıf komutuyla, olmazsa portu sıfırlanarak geri getirilir.
 * Kapsam dışı: LUN 0 dışındaki yuvalar, 512 bayt olmayan sektörler, exFAT ve NTFS.
 */
#include "usb.h"
#include "blk.h"
#include "disk.h"
#include "fat32.h"
#include "klog.h"
#include "events.h"
#include "task.h"
#include "timer.h"
#include <zerux/abi.h>

#define MAX_STICKS   4
#define PER_CMD      128u                /* sektör: denetleyicinin 64 KB'lık tamponu */
#define DATA_MS      10000u              /* flash bellek yazarken saniyelerce susabilir */

#define CBW_SIGN 0x43425355u
#define CSW_SIGN 0x53425355u

typedef struct __attribute__((packed)) {
    uint32_t sign, tag, len;
    uint8_t  flags, lun, cdb_len, cdb[16];
} cbw_t;

typedef struct __attribute__((packed)) { uint32_t sign, tag, residue; uint8_t status; } csw_t;

typedef struct {
    usb_device_t *dev;                   /* NULL: boş yuva */
    usb_ep_t      in, out;
    uint8_t       iface, busy, no_sync;  /* busy: önceki komut yarıda kaldı (görev öldürüldü) */
    uint32_t      tag;
    char          name[8], path[16];
    blk_dev_t     blk;
} msc_t;

static msc_t g_msc[MAX_STICKS];

/* Bulk-Only 5.3.4: aygıtı komut bekler duruma getir */
static int recover(msc_t *m) {
    if (usb_control(m->dev, USB_RT_TYPE_CLASS | USB_RT_RECIP_IFACE, 0xFF, 0, m->iface, NULL, 0) < 0) return -1;
    return usb_clear_halt(m->dev, &m->in) < 0 || usb_clear_halt(m->dev, &m->out) < 0 ? -1 : 0;
}

/* 0: tamam (*got: gelen/giden bayt) | 1: aygıt komutu reddetti (REQUEST SENSE sorulur) | -1: iletişim hatası */
static int command(msc_t *m, const uint8_t *cdb, uint8_t cdb_len, void *data, uint32_t len, int in, uint32_t *got) {
    cbw_t cbw = { CBW_SIGN, ++m->tag, len, in ? 0x80 : 0, 0, cdb_len, { 0 } };
    csw_t csw;
    int r = 0;
    for (int i = 0; i < cdb_len; i++) cbw.cdb[i] = cdb[i];
    if (m->busy && recover(m) < 0) return -1;
    m->busy = 1;
    if (usb_bulk(m->dev, &m->out, &cbw, sizeof(cbw), 5000) != (int)sizeof(cbw)) return -1;
    if (len) {
        usb_ep_t *ep = in ? &m->in : &m->out;
        r = usb_bulk(m->dev, ep, data, len, DATA_MS);
        if (r == USB_STALL) r = usb_clear_halt(m->dev, ep) < 0 ? USB_ERR : 0;      /* sonucu CSW söyler */
        if (r < 0) return -1;
    }
    int n = usb_bulk(m->dev, &m->in, &csw, sizeof(csw), DATA_MS);
    if (n == USB_STALL && usb_clear_halt(m->dev, &m->in) >= 0) n = usb_bulk(m->dev, &m->in, &csw, sizeof(csw), DATA_MS);
    if (n != (int)sizeof(csw) || csw.sign != CSW_SIGN || csw.tag != m->tag || csw.status > 1 || csw.residue > len) return -1;
    m->busy = 0;
    if (got) *got = (uint32_t)r < len - csw.residue ? (uint32_t)r : len - csw.residue;
    return csw.status;
}

/* Reddedilen komutun nedeni: anahtar << 8 | ek kod, okunamazsa -1 */
static int sense(msc_t *m) {
    const uint8_t cdb[6] = { 0x03, 0, 0, 0, 18, 0 };
    uint8_t d[18] = { 0 };
    return command(m, cdb, 6, d, sizeof(d), 1, NULL) == 0 ? (d[2] & 0x0F) << 8 | d[12] : -1;
}

static int reset(msc_t *m) {
    if (usb_device_reset(m->dev) < 0) {
        if (!m->dev->gone) kerr("usb", "%s: does not answer after a port reset", m->name);
        return -1;
    }
    m->in.toggle = m->out.toggle = m->busy = 0;
    kwarn("usb", "%s: did not answer, port reset", m->name);
    return 0;
}

/* Yineleyerek çalıştırır: 0 | -1 (*why: aygıtın bildirdiği neden, yoksa -1).
 * Sıfırlanan bellek ilk komutu "sıfırlandım" diye reddeder: o da yinelenir. */
static int retry(msc_t *m, const uint8_t *cdb, void *data, uint32_t len, int in, int *why) {
    *why = -1;
    for (int tries = 0, lost = 0; tries < 5 && !m->dev->gone; tries++) {
        uint32_t got = 0;
        int r = command(m, cdb, 10, data, len, in, &got);
        if (r == 0 && got == len) return 0;
        if (r == 1) *why = sense(m);
        if (*why >= 0 && *why >> 8 == 5) return -1;      /* komutu bilmiyor */
        if (r < 0 && ++lost >= 2 && reset(m) < 0) return -1;
    }
    return -1;
}

static int transfer(msc_t *m, uint32_t lba, uint32_t n, uint8_t *buf, int in) {
    const uint8_t cdb[10] = { in ? 0x28 : 0x2A, 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8), (uint8_t)lba,
                              0, (uint8_t)(n >> 8), (uint8_t)n, 0 };
    int why;
    if (retry(m, cdb, buf, n * 512, in, &why) == 0) return 0;
    if (!m->dev->gone) kerr("usb", "%s: cannot %s LBA %u (sense 0x%x)", m->name, in ? "read" : "write", lba, (uint32_t)why);
    return -1;
}

static int msc_read(blk_dev_t *b, uint32_t lba, uint32_t n, uint8_t *buf) {
    for (uint32_t at = 0; at < n; at += PER_CMD)
        if (transfer((msc_t *)b->priv, lba + at, n - at < PER_CMD ? n - at : PER_CMD, buf + at * 512, 1) < 0) return -1;
    return 0;
}

static int msc_write(blk_dev_t *b, uint32_t lba, uint32_t n, const uint8_t *buf) {
    for (uint32_t at = 0; at < n; at += PER_CMD)
        if (transfer((msc_t *)b->priv, lba + at, n - at < PER_CMD ? n - at : PER_CMD, (uint8_t *)(uintptr_t)buf + at * 512, 0) < 0) return -1;
    return 0;
}

static int msc_flush(blk_dev_t *b) {
    static const uint8_t SYNC[10] = { 0x35 };
    msc_t *m = (msc_t *)b->priv;
    if (m->no_sync) return 0;
    int why;
    if (retry(m, SYNC, NULL, 0, 0, &why) == 0) return 0;
    if (why < 0 || (why >> 8) != 5) return -1;
    m->no_sync = 1;                      /* ucuz bellekler bu komutu bilmez: önbellekleri de yoktur */
    return 0;
}

/* Aygıt hazır olana kadar (en çok 5 sn) bekler: 0 | -1 */
static int wait_ready(msc_t *m) {
    static const uint8_t READY[6] = { 0 };
    uint32_t start = timer_get_uptime_ms();
    int why = 0;
    while (!m->dev->gone && timer_get_uptime_ms() - start < 5000) {
        int r = command(m, READY, 6, NULL, 0, 0, NULL);
        if (r == 0) return 0;
        if (r == 1 && (why = sense(m)) >= 0 && (why & 0xFF) == 0x3A) { kinfo("usb", "%s: no card inserted", m->name); return -1; }
        task_sleep_ms(200);
    }
    if (!m->dev->gone) kwarn("usb", "%s: not ready (sense 0x%x)", m->name, (uint32_t)why);
    return -1;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* Kapasiteyi okuyup bağlar: 0 | -1 */
static int bring_up(msc_t *m) {
    static const uint8_t INQUIRY[6] = { 0x12, 0, 0, 0, 36, 0 }, CAPACITY[10] = { 0x25 };
    uint8_t d[36] = { 0 }, cap[8];
    uint32_t got = 0;
    char model[25];
    int n = 0;
    if (command(m, INQUIRY, 6, d, sizeof(d), 1, NULL) != 0 || (d[0] & 0x1F)) return -1;       /* yalnızca disk türü */
    for (int i = 8; i < 32; i++) if (d[i] > ' ' ? d[i] < 127 : (n && model[n - 1] != ' ')) model[n++] = d[i] > ' ' ? (char)d[i] : ' ';
    model[n] = '\0';
    if (wait_ready(m) < 0 || command(m, CAPACITY, 10, cap, sizeof(cap), 1, &got) != 0 || got < 8) return -1;
    if (be32(cap + 4) != BLK_SECTOR) { kwarn("usb", "%s: %u byte sectors are not supported", m->name, be32(cap + 4)); return -1; }
    m->blk.sectors = be32(cap) == 0xFFFFFFFFu ? 0xFFFFFFFFu : be32(cap) + 1;
    kinfo("usb", "%s: %s, %u MB", m->name, model, m->blk.sectors / 2048);
    if (disk_mount_usb(&m->blk)) return 0;
    int r = fat32_mount(m->path, &m->blk);
    if (r < 0) kevent("disk", "unreadable", m->name);
    if (r == -ZX_EINVAL) kwarn("usb", "%s: no FAT32 volume (exFAT and NTFS are not supported)", m->name);
    else if (r < 0)      kwarn("usb", "%s: cannot mount (errno %d)", m->name, -r);
    return 0;
}

static void *msc_attach(usb_device_t *dev, const usb_iface_t *iface) {
    msc_t *m = NULL;
    int s = 0;
    if (iface->cls != USB_CLASS_STORAGE || iface->proto != 0x50) return NULL;
    for (; s < MAX_STICKS && !m; s++) if (!g_msc[s].dev) m = &g_msc[s];
    if (!m) { kwarn("usb", "too many storage devices (%u)", (uint32_t)MAX_STICKS); return NULL; }
    *m = (msc_t){ .iface = iface->number };
    for (int i = 0; i < iface->neps; i++) {
        if (iface->ep[i].type != USB_EP_ATTR_BULK) continue;
        if (iface->ep[i].addr & 0x80) m->in = iface->ep[i];
        else                          m->out = iface->ep[i];
    }
    if (!m->in.mps || !m->out.mps) return NULL;
    static const char PATH[] = "/disk/usb0";
    for (uint32_t i = 0; i < sizeof(PATH); i++) m->path[i] = PATH[i];
    m->path[9] = (char)('0' + s - 1);
    for (int i = 0; i < 5; i++) m->name[i] = m->path[6 + i];
    m->blk = (blk_dev_t){ .name = m->name, .read = msc_read, .write = msc_write, .flush = msc_flush, .priv = m };
    m->dev = dev;
    if (bring_up(m) == 0) {
        /* Sistem belleği geri takıldıysa eski yuvası boşa çıktı */
        for (int i = 0; i < MAX_STICKS; i++) if (g_msc[i].dev && g_msc[i].blk.gone && &g_msc[i].blk != disk_system()) g_msc[i].dev = NULL;
        return m;
    }
    m->dev = NULL;
    return NULL;
}

static void msc_detach(void *state) {
    msc_t *m = (msc_t *)state;
    m->blk.gone = 1;
    fat32_unmount_dev(&m->blk);          /* süren komut bırakana kadar bekler */
    if (&m->blk == disk_system()) {      /* geri takılana kadar yuvası başka belleğe verilmez */
        kerr("usb", "the system disk was removed: plug it back in");
        return;
    }
    blk_lock(&m->blk);                             /* diski doğrudan okuyan görev çıksın */
    m->dev = NULL;
    blk_unlock(&m->blk);
}

int usb_msc_test_reset(const blk_dev_t *b) {
    if (!usb_msc_device(b)) return -1;
    msc_t *m = (msc_t *)b->priv;
    blk_lock(&m->blk);
    int r = b->gone ? -1 : reset(m);
    blk_unlock(&m->blk);
    return r;
}

usb_device_t *usb_msc_device(const blk_dev_t *b) {
    for (int i = 0; i < MAX_STICKS; i++) if (&g_msc[i].blk == b && !b->gone) return g_msc[i].dev;
    return NULL;
}

const usb_driver_t g_usb_msc_driver = { "storage", msc_attach, msc_detach };
